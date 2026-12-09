#include "audio_out.h"

#include "fpga_audio.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "AudioOut";

enum {
    kDefaultVolume = 12,
    // Game audio for Bluetooth: start using it once this much is buffered,
    // and stop (refill) if it runs this low. Absorbs the small clock
    // difference between the FPGA and the Bluetooth stack.
    kGameStartFrames = 1024,        // 23 ms
    kGameLowFrames = 64,
    kGameSilencePeak = 96,          // below this the game counts as silent
    kGameActiveHold_ms = 10000,
};

// Ring buffers hold one 32-bit word per stereo frame (left in the low half,
// right in the high half) and are only ever touched with whole 32-bit reads
// and writes. That lets them live in the ESP32's spare instruction RAM
// (IRAM), which allows nothing else, leaving normal RAM to Bluetooth.
#define IRAM_ONLY_LOW  0x40080000u
#define IRAM_ONLY_HIGH 0x400A0000u

typedef struct {
    volatile uint32_t *volatile p;
    uint32_t Mask;                  // capacity - 1 (power of two)
    volatile uint32_t Head;         // next frame to write
    volatile uint32_t Tail;         // next frame to read
    portMUX_TYPE Lock;
} Ring_t;

static Ring_t Music = { .Lock = portMUX_INITIALIZER_UNLOCKED };
static Ring_t Game = { .Lock = portMUX_INITIALIZER_UNLOCKED };

static const char *const kNvsNamespace = "cm_audio";
static const char *const kNvsKeyVolume = "volume";

// Volume steps mapped to a roughly perceptual curve (Q15 gain).
static const uint16_t kGainQ15[kAudioOut_MaxVolume + 1] = {
    0, 128, 256, 512, 819, 1229, 1720, 2294, 3277,
    4588, 6144, 8192, 11469, 15073, 19661, 25559, 32767,
};

static volatile AudioSink_t Sink = kAudioSink_None;
static volatile bool Active;
static volatile uint8_t Volume = kDefaultVolume;     // music level (menu)
static volatile uint8_t Master = kAudioOut_MaxVolume; // wheel, for headphones without remote volume
static volatile bool SoftwareMaster;                 // apply Master here
static volatile uint32_t Underruns;
static volatile bool Verbose;
static volatile bool GamePrimed;
static volatile bool GameMuted;
static volatile int64_t GameLoudAt;                  // last time game audio wasn't silent

void AudioOut_SetVerbose(bool On) { Verbose = On; }
bool AudioOut_IsVerbose(void)     { return Verbose; }

// ---------------------------------------------------------------------------
// Rings
// ---------------------------------------------------------------------------
static esp_err_t RingCreate(Ring_t *pR, uint32_t IramFrames, uint32_t DramFrames, const char *pName)
{
    if (pR->p != NULL) return ESP_OK;
    uint32_t Frames = IramFrames;
    uint32_t *pNew = heap_caps_malloc(Frames * 4u, MALLOC_CAP_EXEC | MALLOC_CAP_32BIT);
    if (pNew != NULL && ((uintptr_t)pNew < IRAM_ONLY_LOW || (uintptr_t)pNew + Frames * 4u > IRAM_ONLY_HIGH))
    {
        free(pNew);     // came from RAM shared with data: no gain
        pNew = NULL;
    }
    const bool InIram = pNew != NULL;
    if (pNew == NULL)
    {
        Frames = DramFrames;
        pNew = heap_caps_malloc(Frames * 4u, MALLOC_CAP_8BIT);
    }
    if (pNew == NULL)
    {
        ESP_LOGE(TAG, "no memory for %s buffer", pName);
        return ESP_ERR_NO_MEM;
    }
    if (Verbose)
        printf("AUDIO %s buffer: %lu ms in %s\n", pName, (unsigned long)(Frames * 1000u / 44100u),
               InIram ? "IRAM" : "RAM");
    portENTER_CRITICAL(&pR->Lock);
    pR->Mask = Frames - 1;
    pR->Head = pR->Tail = 0;
    pR->p = pNew;
    portEXIT_CRITICAL(&pR->Lock);
    return ESP_OK;
}

static uint32_t RingFill(Ring_t *pR)
{
    portENTER_CRITICAL(&pR->Lock);
    const uint32_t n = pR->Head - pR->Tail;
    portEXIT_CRITICAL(&pR->Lock);
    return n;
}

// Writes up to Frames; returns frames written (no waiting).
static uint32_t RingPut(Ring_t *pR, const int16_t *pSamples, uint32_t Frames)
{
    volatile uint32_t *const p = pR->p;
    if (p == NULL) return 0;
    portENTER_CRITICAL(&pR->Lock);
    const uint32_t H = pR->Head, T = pR->Tail;
    portEXIT_CRITICAL(&pR->Lock);
    uint32_t Space = pR->Mask + 1 - (H - T);
    if (Space > Frames) Space = Frames;
    for (uint32_t i = 0; i < Space; ++i)
    {
        p[(H + i) & pR->Mask] = (uint32_t)(uint16_t)pSamples[2 * i] | ((uint32_t)(uint16_t)pSamples[2 * i + 1] << 16);
    }
    portENTER_CRITICAL(&pR->Lock);
    pR->Head = H + Space;
    portEXIT_CRITICAL(&pR->Lock);
    return Space;
}

// Reads up to Frames into pOut; returns frames read.
static uint32_t RingGet(Ring_t *pR, int16_t *pOut, uint32_t Frames)
{
    volatile uint32_t *const p = pR->p;
    if (p == NULL) return 0;
    portENTER_CRITICAL(&pR->Lock);
    const uint32_t H = pR->Head, T = pR->Tail;
    portEXIT_CRITICAL(&pR->Lock);
    uint32_t n = H - T;
    if (n > Frames) n = Frames;
    for (uint32_t i = 0; i < n; ++i)
    {
        const uint32_t W = p[(T + i) & pR->Mask];
        pOut[2 * i] = (int16_t)(uint16_t)(W & 0xFFFFu);
        pOut[2 * i + 1] = (int16_t)(uint16_t)(W >> 16);
    }
    portENTER_CRITICAL(&pR->Lock);
    if (pR->Tail == T) pR->Tail = T + n;    // unless flushed meanwhile
    portEXIT_CRITICAL(&pR->Lock);
    return n;
}

static void RingFlush(Ring_t *pR)
{
    portENTER_CRITICAL(&pR->Lock);
    pR->Tail = pR->Head;
    portEXIT_CRITICAL(&pR->Lock);
}

esp_err_t AudioOut_EnsureBuffer(void)
{
    // Allocated the first time something plays, not at boot. Kept afterwards:
    // the Bluetooth task may read it at any moment.
    return RingCreate(&Music, 2048, 1024, "music");     // 46 ms / 23 ms
}

esp_err_t AudioOut_Init(void)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) == ESP_OK)
    {
        uint8_t Saved;
        if (nvs_get_u8(Handle, kNvsKeyVolume, &Saved) == ESP_OK && Saved <= kAudioOut_MaxVolume)
        {
            Volume = Saved;
        }
        nvs_close(Handle);
    }
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Where music goes
// ---------------------------------------------------------------------------
void AudioOut_SetSink(AudioSink_t NewSink)
{
    if (NewSink == Sink) return;
    Sink = NewSink;
    RingFlush(&Music);
}

AudioSink_t AudioOut_GetSink(void) { return Sink; }

uint32_t AudioOut_GetRate(void)
{
    return Sink == kAudioSink_Fpga ? FPGA_AUDIO_RATE : kAudioOut_SampleRate;
}

static inline int16_t Scale(int32_t Sample, uint32_t GainQ15)
{
    return (int16_t)((Sample * (int32_t)GainQ15) >> 15);
}

size_t AudioOut_Write(const int16_t *pSamples, size_t Bytes, uint32_t Timeout_ms)
{
    if (pSamples == NULL || Bytes < 4) return 0;
    const uint32_t Frames = (uint32_t)(Bytes / 4);
    const uint32_t Gain = kGainQ15[Volume <= kAudioOut_MaxVolume ? Volume : kAudioOut_MaxVolume];

    if (Sink == kAudioSink_Fpga)
    {
        if (!FpgaAudio_TxRunning() && FpgaAudio_StartTx() != ESP_OK) return 0;
        // Music level applied here; the wheel sets the codec's volume.
        int16_t Chunk[2 * 64];
        uint32_t Done = 0;
        while (Done < Frames)
        {
            uint32_t n = Frames - Done;
            if (n > 64) n = 64;
            for (uint32_t i = 0; i < 2 * n; ++i) Chunk[i] = Scale(pSamples[2 * Done + i], Gain);
            const size_t Wrote = FpgaAudio_Write(Chunk, n * 4, Timeout_ms) / 4;
            Done += (uint32_t)Wrote;
            if (Wrote < n) break;
        }
        return (size_t)Done * 4;
    }

    if (Music.p == NULL) return 0;
    uint32_t Done = 0;
    const TickType_t Deadline = xTaskGetTickCount() + pdMS_TO_TICKS(Timeout_ms);
    while (Done < Frames)
    {
        const uint32_t n = RingPut(&Music, pSamples + 2 * Done, Frames - Done);
        Done += n;
        if (Done >= Frames) break;
        if (Sink != kAudioSink_Bluetooth) break;    // nobody is reading
        if ((int32_t)(Deadline - xTaskGetTickCount()) <= 0) break;
        vTaskDelay(1);
    }
    return (size_t)Done * 4;
}

bool AudioOut_IsReady(void)
{
    return Sink == kAudioSink_Fpga ? FpgaAudio_TxRunning() : Music.p != NULL;
}

void AudioOut_Flush(void)
{
    RingFlush(&Music);
}

// ---------------------------------------------------------------------------
// Game audio (from the FPGA, for Bluetooth)
// ---------------------------------------------------------------------------
esp_err_t AudioOut_StartGame(void)
{
    GamePrimed = false;
    return RingCreate(&Game, 2048, 1024, "game");
}

void AudioOut_StopGame(void)
{
    RingFlush(&Game);
    GamePrimed = false;
}

void AudioOut_WriteGame(const int16_t *pSamples, size_t Frames)
{
    int Peak = 0;
    for (size_t k = 0; k < 2 * Frames; ++k)
    {
        const int V = pSamples[k] < 0 ? -pSamples[k] : pSamples[k];
        if (V > Peak) Peak = V;
    }
    if (Peak > kGameSilencePeak) GameLoudAt = esp_timer_get_time();
    // When the buffer is full the newest frames are dropped (the FPGA runs a
    // hair faster than Bluetooth); a lost frame here and there is inaudible.
    (void)RingPut(&Game, pSamples, (uint32_t)Frames);
}

void AudioOut_SetGameMuted(bool Muted)
{
    GameMuted = Muted;
}

bool AudioOut_GameActive(void)
{
    if (Game.p == NULL || GameLoudAt == 0) return false;
    return esp_timer_get_time() - GameLoudAt < (int64_t)kGameActiveHold_ms * 1000;
}

// ---------------------------------------------------------------------------
// Bluetooth side: music + game, at 44.1 kHz
// ---------------------------------------------------------------------------
void AudioOut_Read(int16_t *pSamples, size_t Bytes)
{
    static bool Announced;
    if (!Announced)
    {
        Announced = true;
        if (Verbose) printf("AUDIO first pull from Bluetooth: %u bytes\n", (unsigned)Bytes);
    }
    const uint32_t Frames = (uint32_t)(Bytes / 4);

    // Music (scaled by the music level).
    uint32_t Got = (Sink == kAudioSink_Bluetooth) ? RingGet(&Music, pSamples, Frames) : 0;
    if (Got < Frames && Active && Got == 0 && Sink == kAudioSink_Bluetooth) ++Underruns;
    memset(pSamples + 2 * Got, 0, (Bytes - (size_t)Got * 4));
    const uint32_t MusicGain = kGainQ15[Volume <= kAudioOut_MaxVolume ? Volume : kAudioOut_MaxVolume];
    for (uint32_t i = 0; i < 2 * Got; ++i) pSamples[i] = Scale(pSamples[i], MusicGain);

    // Game audio mixed in, once enough is buffered.
    if (Game.p != NULL)
    {
        const uint32_t Fill = RingFill(&Game);
        if (!GamePrimed && Fill >= kGameStartFrames) GamePrimed = true;
        if (GamePrimed && Fill < kGameLowFrames) GamePrimed = false;
        if (GamePrimed)
        {
            int16_t Chunk[2 * 64];
            for (uint32_t Done = 0; Done < Frames;)
            {
                uint32_t n = Frames - Done;
                if (n > 64) n = 64;
                n = RingGet(&Game, Chunk, n);
                if (n == 0) break;
                for (uint32_t i = 0; i < 2 * n && !GameMuted; ++i)
                {
                    int32_t v = (int32_t)pSamples[2 * Done + i] + Chunk[i];
                    if (v > 32767) v = 32767;
                    if (v < -32768) v = -32768;
                    pSamples[2 * Done + i] = (int16_t)v;
                }
                Done += n;
            }
        }
    }

    // Headphones that can't set their own volume: the wheel's level here.
    if (SoftwareMaster)
    {
        const uint32_t G = kGainQ15[Master <= kAudioOut_MaxVolume ? Master : kAudioOut_MaxVolume];
        if (G < 32767)
            for (uint32_t i = 0; i < 2 * Frames; ++i) pSamples[i] = Scale(pSamples[i], G);
    }

    // Measurements for the log ("music debug on").
    static int Peak;
    static uint32_t PulledBytes, GotBytes;
    static int64_t WindowStart;
    if (WindowStart == 0) WindowStart = esp_timer_get_time();
    for (uint32_t k = 0; k < 2 * Frames; ++k)
    {
        const int V = pSamples[k] < 0 ? -pSamples[k] : pSamples[k];
        if (V > Peak) Peak = V;
    }
    PulledBytes += (uint32_t)Bytes;
    GotBytes += Got * 4;
    if (PulledBytes >= 3u * 44100u * 4u)
    {
        const int64_t Now = esp_timer_get_time();
        if (Verbose)
            printf("AUDIO level: peak=%d, music=%lu%%, game=%s, underruns=%lu, 3000 ms sent in %lu ms, "
                   "free=%u largest=%u\n", Peak, (unsigned long)((uint64_t)GotBytes * 100u / PulledBytes),
                   GamePrimed ? "on" : "off", (unsigned long)Underruns,
                   (unsigned long)((Now - WindowStart) / 1000),
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        WindowStart = Now;
        Peak = 0;
        PulledBytes = GotBytes = 0;
    }
}

// ---------------------------------------------------------------------------
void AudioOut_SetActive(bool IsActive) { Active = IsActive; }
bool AudioOut_IsActive(void)           { return Active; }
uint8_t AudioOut_GetVolume(void)       { return Volume; }
uint32_t AudioOut_GetUnderruns(void)   { return Underruns; }

void AudioOut_SetSoftwareVolume(bool Enabled) { SoftwareMaster = Enabled; }

void AudioOut_SetMasterLevel(uint8_t Level)
{
    Master = Level > kAudioOut_MaxVolume ? kAudioOut_MaxVolume : Level;
}

void AudioOut_SetVolume(uint8_t NewVolume)
{
    if (NewVolume > kAudioOut_MaxVolume) NewVolume = kAudioOut_MaxVolume;
    Volume = NewVolume;
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) == ESP_OK)
    {
        (void)nvs_set_u8(Handle, kNvsKeyVolume, NewVolume);
        (void)nvs_commit(Handle);
        nvs_close(Handle);
    }
}
