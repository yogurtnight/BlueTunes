#include "audio_out.h"

#include <math.h>

#include "fpga_audio.h"
#include "alarm_sound.h"
#include "sound_fx.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include <stdint.h>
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

    // Music to the speaker link: a feeder task moves it from the music ring
    // to the I2S DMA, so decoder and SD card hiccups are absorbed by the
    // ring (the DMA alone holds only ~22 ms). It starts once this much is
    // buffered, and again after running dry.
    kSpkStartFrames = 1024,         // 23 ms
    kSpkChunkFrames = 128,
    kSpkTaskStack = 2560,
    kSpkTaskPriority = 6,           // above the decoder (5), like the game RX task
    kSpkTaskCore = 1,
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
    bool InIram;
} Ring_t;

static Ring_t Music = { .Lock = portMUX_INITIALIZER_UNLOCKED };
static Ring_t Game = { .Lock = portMUX_INITIALIZER_UNLOCKED };
static volatile bool GameBufferHeld;    // until AudioOut_FreeGame has really freed it

// There is room in IRAM for one big ring only. Once music has played, its
// ring keeps it, and game sound for Bluetooth (started later) got a 23 ms
// ring in normal RAM: too small for Bluetooth's bursty reads, the game sound
// warped. So while music isn't playing, the music ring's IRAM is lent to the
// game; music takes it back when it plays again (the game then gets a RAM
// ring), or when the game sound stops.
static volatile bool MusicLent;
static uint32_t *LentBuffer;
static uint32_t LentMask;
static StaticSemaphore_t LendLockBuffer;
static SemaphoreHandle_t LendLock;

static const char *const kNvsNamespace = "cm_audio";
static const char *const kNvsKeyVolume = "volume";
static const char *const kNvsKeySpkHeadroom = "spk_hr2";     // ("spk_hr": before 0.3, default 18)

// Speaker/wired headphones: the codec's volume wheel goes up to +18 dB of
// digital gain (enough for the quiet Game Boy sound), so full-scale music
// clipped hard near the top of the wheel. Music to the FPGA is lowered by
// this much ("audio headroom <dB>" changes it). 18 dB can't clip whatever the
// wheel does, but the wheel measured on the console stops at +8.5 dB, so
// 12 dB is enough; SoundFx_SpeakerGainQ15 watches the top. (Sound check makes speaker music a little
// louder instead, under the limiter: see kSoundFx_SpeakerBoostCentiDb.)
enum { kSpkHeadroomDefault = 12, kSpkHeadroomMax = 36 };
static uint8_t SpkHeadroomDb = kSpkHeadroomDefault;
static volatile uint16_t SpkHeadroomQ15 = 4125;    // now; 18 dB until the wheel is known
static volatile uint8_t WheelRaw;                  // 0 (+18 dB): not known yet
static volatile bool SpkLoud;
static volatile uint16_t SpkGamePeak = kSoundFx_GamePeak;

static void UpdateSpeakerGain(void)
{
    const uint8_t Db = !SpkLoud && SpkHeadroomDb < kSoundFx_SafeHeadroomDb ? kSoundFx_SafeHeadroomDb : SpkHeadroomDb;
    SpkHeadroomQ15 = SoundFx_SpeakerGainQ15(Db, WheelRaw, SpkGamePeak);
}

void AudioOut_SetWheelRaw(uint8_t Raw)
{
    if (Raw == WheelRaw) return;
    WheelRaw = Raw;
    UpdateSpeakerGain();
}

void AudioOut_SetSpeakerMix(bool Loud, uint16_t GamePeak)
{
    if (Loud == SpkLoud && GamePeak == SpkGamePeak) return;
    SpkLoud = Loud;
    SpkGamePeak = GamePeak;
    UpdateSpeakerGain();
}

// Volume steps mapped to a roughly perceptual curve (Q15 gain).
static const uint16_t kGainQ15[kAudioOut_MaxVolume + 1] = {
    0, 128, 256, 512, 819, 1229, 1720, 2294, 3277,
    4588, 6144, 8192, 11469, 15073, 19661, 25559, 32767,
};

static volatile AudioSink_t Sink = kAudioSink_None;
static volatile bool JackIn;

void AudioOut_SetHeadphoneJack(bool In)
{
    if (In != JackIn) printf("AUDIO headphone jack: %s\n", In ? "headphones in" : "out (speaker)");
    JackIn = In;
}

bool AudioOut_HeadphoneJack(void) { return JackIn; }
bool AudioOut_IsOnSpeaker(void) { return Sink == kAudioSink_Fpga && !JackIn; }

static volatile bool SpkAlarm;
void AudioOut_SetSpeakerAlarm(bool On) { SpkAlarm = On; }
static volatile bool Active;
static volatile uint8_t Volume = kDefaultVolume;     // music level (menu)
static volatile uint8_t Master = kAudioOut_MaxVolume; // wheel, for headphones without remote volume
static volatile bool SoftwareMaster;                 // apply Master here
static volatile uint32_t Underruns;
static volatile bool Verbose;
static volatile bool GamePrimed;
static volatile bool GameMuted;
static volatile int64_t GameLoudAt;                  // last time game audio wasn't silent

// Measurements for "music debug on"
static volatile uint32_t GameFramesIn, GameFramesDropped, GameFramesMixed, GameRefills;
static volatile uint32_t GameMinFill = UINT32_MAX;
static volatile uint32_t SpkFramesOut, SpkUnderruns;

static TaskHandle_t SpkTask;
static volatile bool SpkPrimed;

void AudioOut_SetVerbose(bool On) { Verbose = On; }
bool AudioOut_IsVerbose(void)     { return Verbose; }

// ---------------------------------------------------------------------------
// Rings
// ---------------------------------------------------------------------------
// A buffer in the IRAM-only region, or NULL.
static uint32_t *IramAlloc(uint32_t Frames)
{
    uint32_t *pNew = heap_caps_malloc(Frames * 4u, MALLOC_CAP_EXEC | MALLOC_CAP_32BIT);
    if (pNew != NULL && ((uintptr_t)pNew < IRAM_ONLY_LOW || (uintptr_t)pNew + Frames * 4u > IRAM_ONLY_HIGH))
    {
        free(pNew);     // came from RAM shared with data: no gain
        pNew = NULL;
    }
    return pNew;
}

// Tries a big buffer in IRAM, then a smaller one, then normal RAM.
static esp_err_t RingCreate(Ring_t *pR, uint32_t BigIramFrames, uint32_t IramFrames, uint32_t DramFrames,
                            const char *pName)
{
    if (pR->p != NULL) return ESP_OK;
    uint32_t Frames = BigIramFrames;
    uint32_t *pNew = IramAlloc(Frames);
    if (pNew == NULL)
    {
        Frames = IramFrames;
        pNew = IramAlloc(Frames);
    }
    const bool InIram = pNew != NULL;
    // Normal RAM: twice the asked size when there's plenty to spare (the
    // IRAM may be taken by the other ring for good), else the asked size.
    if (pNew == NULL && heap_caps_get_free_size(MALLOC_CAP_8BIT) > 48 * 1024)
    {
        Frames = DramFrames * 2;
        pNew = heap_caps_malloc(Frames * 4u, MALLOC_CAP_8BIT);
    }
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
    printf("AUDIO %s buffer: %lu ms in %s\n", pName, (unsigned long)(Frames * 1000u / 44100u),
           InIram ? "IRAM" : "RAM");
    portENTER_CRITICAL(&pR->Lock);
    pR->Mask = Frames - 1;
    pR->Head = pR->Tail = 0;
    pR->p = pNew;
    pR->InIram = InIram;
    portEXIT_CRITICAL(&pR->Lock);
    return ESP_OK;
}

// Takes a ring's buffer away (readers and writers see NULL); one that took
// the pointer just before gets 50 ms to finish with it.
static uint32_t *RingDetach(Ring_t *pR)
{
    portENTER_CRITICAL(&pR->Lock);
    uint32_t *pOld = (uint32_t *)pR->p;
    pR->p = NULL;
    pR->Head = pR->Tail = 0;
    portEXIT_CRITICAL(&pR->Lock);
    if (pOld != NULL) vTaskDelay(pdMS_TO_TICKS(50));
    return pOld;
}

static void RingAttach(Ring_t *pR, uint32_t *pBuffer, uint32_t Mask, bool InIram)
{
    portENTER_CRITICAL(&pR->Lock);
    pR->Mask = Mask;
    pR->Head = pR->Tail = 0;
    pR->InIram = InIram;
    pR->p = pBuffer;
    portEXIT_CRITICAL(&pR->Lock);
}

static void TakeLendLock(void)
{
    static portMUX_TYPE InitLock = portMUX_INITIALIZER_UNLOCKED;
    if (LendLock == NULL)
    {
        portENTER_CRITICAL(&InitLock);
        if (LendLock == NULL) LendLock = xSemaphoreCreateMutexStatic(&LendLockBuffer);
        portEXIT_CRITICAL(&InitLock);
    }
    xSemaphoreTake(LendLock, portMAX_DELAY);
}

// Music wants its buffer back (it is about to play): the game moves to a
// ring in normal RAM, or goes without one if there's no memory.
static void MusicReclaim(void)
{
    TakeLendLock();
    if (MusicLent)
    {
        // Only if game sound is running; else StartGame makes one later.
        uint32_t Frames = 2048;
        uint32_t *pSmall = FpgaAudio_RxRunning() ? heap_caps_malloc(Frames * 4u, MALLOC_CAP_8BIT) : NULL;
        if (pSmall == NULL && FpgaAudio_RxRunning())
        {
            Frames = 1024;
            pSmall = heap_caps_malloc(Frames * 4u, MALLOC_CAP_8BIT);
        }
        (void)RingDetach(&Game);
        GamePrimed = false;
        if (pSmall != NULL)
        {
            RingAttach(&Game, pSmall, Frames - 1, false);
            printf("AUDIO game buffer: %lu ms in RAM (music took its buffer back)\n",
                   (unsigned long)(Frames * 1000u / 44100u));
        }
        else
        {
            GameBufferHeld = false;
            if (FpgaAudio_RxRunning()) printf("AUDIO game sound off while music plays (no memory)\n");
        }
        RingAttach(&Music, LentBuffer, LentMask, true);
        LentBuffer = NULL;
        MusicLent = false;
    }
    xSemaphoreGive(LendLock);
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
    // Allocated the first time something plays, not at boot. Kept afterwards
    // (or lent to the game, see MusicLent).
    if (MusicLent) MusicReclaim();
    return RingCreate(&Music, 4096, 2048, 1024, "music");     // 93 / 46 / 23 ms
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
        if (nvs_get_u8(Handle, kNvsKeySpkHeadroom, &Saved) == ESP_OK && Saved <= kSpkHeadroomMax)
            SpkHeadroomDb = Saved;
        nvs_close(Handle);
    }
    UpdateSpeakerGain();
    return ESP_OK;
}

uint8_t AudioOut_GetSpeakerHeadroom(void) { return SpkHeadroomDb; }

void AudioOut_SetSpeakerHeadroom(uint8_t Db)
{
    if (Db > kSpkHeadroomMax) Db = kSpkHeadroomMax;
    SpkHeadroomDb = Db;
    UpdateSpeakerGain();
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) != ESP_OK) return;
    (void)nvs_set_u8(Handle, kNvsKeySpkHeadroom, Db);
    (void)nvs_commit(Handle);
    nvs_close(Handle);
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

// Speaker link: music ring -> I2S. Runs from the first music written to the
// speaker until reboot (it sleeps while the speaker isn't the output).
// When music stops coming (pause, stop, between songs, an underrun), the
// FPGA keeps playing the last sample it got (it ignores the I2S's silent
// frames): a constant offset added to the game, which then distorts
// (the FPGA mixer no longer saturates). So music ends with a short fade to
// 1, which the FPGA then holds: silence.
enum { kSpkFadeFrames = 64 };
static int16_t SpkLastL = 1, SpkLastR = 1;

static void SpkFadeOut(int16_t *pChunk)
{
    if (SpkLastL >= -1 && SpkLastL <= 1 && SpkLastR >= -1 && SpkLastR <= 1) return;
    for (int i = 0; i < kSpkFadeFrames; ++i)
    {
        const int32_t Left = kSpkFadeFrames - 1 - i;      // 63 .. 0
        int16_t l = (int16_t)((int32_t)SpkLastL * Left / kSpkFadeFrames);
        int16_t r = (int16_t)((int32_t)SpkLastR * Left / kSpkFadeFrames);
        pChunk[2 * i] = l != 0 ? l : 1;
        pChunk[2 * i + 1] = r != 0 ? r : 1;
    }
    size_t Sent = 0;
    while (Sent < kSpkFadeFrames * 4u)
    {
        const size_t w = FpgaAudio_Write((const int16_t *)((const uint8_t *)pChunk + Sent),
                                         kSpkFadeFrames * 4u - Sent, 50);
        if (w == 0) break;
        Sent += w;
    }
    SpkLastL = SpkLastR = 1;
}

static void SpkFeeder(void *pArg)
{
    (void)pArg;
    int16_t Chunk[2 * kSpkChunkFrames];
    _Static_assert((int)kSpkChunkFrames >= (int)kSpkFadeFrames, "the fade is built in Chunk");
    for (;;)
    {
        if (Sink != kAudioSink_Fpga || !FpgaAudio_TxRunning() || Music.p == NULL)
        {
            SpkPrimed = false;
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (!SpkPrimed)
        {
            // Wait for a cushion, but let the last bit of a song through.
            const uint32_t Fill = RingFill(&Music);
            if (Fill >= kSpkStartFrames || (Fill > 0 && !Active)) SpkPrimed = true;
            else
            {
                // At least one tick: with CONFIG_FREERTOS_HZ=100,
                // pdMS_TO_TICKS(2) is 0, and vTaskDelay(0) never lets the
                // decoder (priority 5, same core) run, so the ring could never
                // fill.
                vTaskDelay(1);
                continue;
            }
        }
        const uint32_t n = RingGet(&Music, Chunk, kSpkChunkFrames);
        if (n == 0)
        {
            // Ran dry: fade to silence (see SpkFadeOut); the DMA then plays
            // silence until the ring has a cushion again.
            SpkPrimed = false;
            if (Active) ++SpkUnderruns;
            SpkFadeOut(Chunk);
            continue;
        }
        const uint32_t Gain = ((uint32_t)kGainQ15[Volume <= kAudioOut_MaxVolume ? Volume : kAudioOut_MaxVolume]
                               * SpkHeadroomQ15) >> 15;
        // Changes (the wheel near its top) glide over the chunk: no clicks.
        static uint32_t WasGain;
        if (WasGain == 0) WasGain = Gain;
        const int32_t Change = (int32_t)Gain - (int32_t)WasGain;
        for (uint32_t i = 0; i < n; ++i)
        {
            const uint32_t g = (uint32_t)((int32_t)WasGain + Change * (int32_t)(i + 1) / (int32_t)n);
            Chunk[2 * i] = Scale(Chunk[2 * i], g);
            Chunk[2 * i + 1] = Scale(Chunk[2 * i + 1], g);
        }
        WasGain = Gain;
        static AlarmTone_t Alarm;
        if (SpkAlarm && !JackIn) AlarmSound_Add(&Alarm, Chunk, n, AudioOut_GetRate(), SoundFx_AlarmPeak(WheelRaw, SpkGamePeak), true);
        else Alarm = (AlarmTone_t){0};
        // The ESP32's I2S sometimes sends a frame of all zeros in place of a
        // sample. The audio FPGA ignores frames whose first sample is exactly
        // 0 (it keeps playing the previous one), so music never sends a 0.
        // The FPGA also negates every sample on the way to the codec, and
        // -(-32768) wraps to -32768: a full-scale click wherever a loud
        // (clipped) song touches the bottom. Keep music at -32767 or above.
        for (uint32_t i = 0; i < 2 * n; ++i)
        {
            if (Chunk[i] == 0) Chunk[i] = 1;
            else if (Chunk[i] == INT16_MIN) Chunk[i] = INT16_MIN + 1;
        }
        SpkLastL = Chunk[2 * n - 2];
        SpkLastR = Chunk[2 * n - 1];
        // Blocks while the DMA is full: this is what paces the feeder.
        size_t Sent = 0;
        while (Sent < n * 4u)
        {
            const size_t w = FpgaAudio_Write((const int16_t *)((const uint8_t *)Chunk + Sent), n * 4u - Sent, 50);
            if (w == 0) break;      // link closed meanwhile
            Sent += w;
        }
        SpkFramesOut += (uint32_t)(Sent / 4);

        static int64_t WindowStart;
        const int64_t Now = esp_timer_get_time();
        if (WindowStart == 0) WindowStart = Now;
        if (Now - WindowStart >= 3000000)
        {
            if (Verbose)
                printf("AUDIO speaker: sent=%lu in %lu ms (43.69k: 131072 per 3 s) dry=%lu fill=%lu/%lu\n",
                       (unsigned long)SpkFramesOut, (unsigned long)((Now - WindowStart) / 1000),
                       (unsigned long)SpkUnderruns, (unsigned long)RingFill(&Music),
                       (unsigned long)(Music.Mask + 1));
            SpkFramesOut = 0;
            WindowStart = Now;
        }
    }
}

size_t AudioOut_Write(const int16_t *pSamples, size_t Bytes, uint32_t Timeout_ms)
{
    if (pSamples == NULL || Bytes < 4) return 0;
    if (MusicLent) MusicReclaim();
    const uint32_t Frames = (uint32_t)(Bytes / 4);
    const uint32_t Gain = kGainQ15[Volume <= kAudioOut_MaxVolume ? Volume : kAudioOut_MaxVolume];

    (void)Gain;     // applied where the ring is read (Bluetooth: AudioOut_Read, speaker: SpkFeeder)
    if (Sink == kAudioSink_Fpga)
    {
        if (!FpgaAudio_TxRunning() && FpgaAudio_StartTx() != ESP_OK) return 0;
        if (SpkTask == NULL &&
            xTaskCreatePinnedToCore(SpkFeeder, "spk_tx", kSpkTaskStack, NULL, kSpkTaskPriority, &SpkTask,
                                    kSpkTaskCore) != pdPASS)
        {
            SpkTask = NULL;
            return 0;
        }
    }

    if (Music.p == NULL) return 0;
    uint32_t Done = 0;
    const TickType_t Deadline = xTaskGetTickCount() + pdMS_TO_TICKS(Timeout_ms);
    while (Done < Frames)
    {
        const uint32_t n = RingPut(&Music, pSamples + 2 * Done, Frames - Done);
        Done += n;
        if (Done >= Frames) break;
        if (Sink == kAudioSink_None) break;         // nobody is reading
        if ((int32_t)(Deadline - xTaskGetTickCount()) <= 0) break;
        vTaskDelay(1);
    }
    return (size_t)Done * 4;
}

bool AudioOut_IsReady(void)
{
    return Sink == kAudioSink_Fpga ? FpgaAudio_TxRunning() : (Music.p != NULL || MusicLent);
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
    TakeLendLock();
    // (Called with the game link stopped.) A small RAM ring left from before
    // makes way for the IRAM one.
    // Only when IRAM has no room of its own for a full-size game ring.
    if ((Game.p == NULL || !Game.InIram) && !MusicLent && Music.p != NULL && Music.InIram && !Active &&
        heap_caps_get_largest_free_block(MALLOC_CAP_EXEC | MALLOC_CAP_32BIT) < 4096u * 4u)
    {
        uint32_t *pSmall = RingDetach(&Game);
        if (pSmall != NULL) free(pSmall);
        const uint32_t Mask = Music.Mask;
        uint32_t *pBuffer = RingDetach(&Music);
        if (pBuffer != NULL)
        {
            LentBuffer = pBuffer;
            LentMask = Mask;
            MusicLent = true;
            RingAttach(&Game, pBuffer, Mask, true);
            printf("AUDIO game buffer: %lu ms in IRAM (lent by the music player)\n",
                   (unsigned long)((Mask + 1) * 1000u / 44100u));
        }
    }
    xSemaphoreGive(LendLock);
    const esp_err_t Err = RingCreate(&Game, 4096, 2048, 1024, "game");
    if (Err == ESP_OK) GameBufferHeld = true;
    return Err;
}

bool AudioOut_UpgradeGame(void)
{
    if (Game.p == NULL || Game.InIram || MusicLent || Music.p == NULL || !Music.InIram || Active) return false;
    // IRAM has room of its own: give the game a fresh full-size ring there.
    if (heap_caps_get_largest_free_block(MALLOC_CAP_EXEC | MALLOC_CAP_32BIT) >= 4096u * 4u)
    {
        uint32_t *pNew = heap_caps_malloc(4096u * 4u, MALLOC_CAP_EXEC | MALLOC_CAP_32BIT);
        if (pNew == NULL) return false;
        TakeLendLock();
        uint32_t *pSmall = RingDetach(&Game);
        GamePrimed = false;
        RingAttach(&Game, pNew, 4095, true);
        xSemaphoreGive(LendLock);
        if (pSmall != NULL) free(pSmall);
        printf("AUDIO game buffer: %lu ms in IRAM\n", (unsigned long)(4096u * 1000u / 44100u));
        return true;
    }
    bool Done = false;
    TakeLendLock();
    if (Game.p != NULL && !Game.InIram && !MusicLent && Music.p != NULL && Music.InIram && !Active)
    {
        const uint32_t Mask = Music.Mask;
        uint32_t *pSmall = RingDetach(&Game);
        GamePrimed = false;
        if (pSmall != NULL) free(pSmall);
        uint32_t *pBuffer = RingDetach(&Music);
        if (pBuffer != NULL)
        {
            LentBuffer = pBuffer;
            LentMask = Mask;
            MusicLent = true;
            RingAttach(&Game, pBuffer, Mask, true);
            printf("AUDIO game buffer: %lu ms in IRAM (lent by the music player)\n",
                   (unsigned long)((Mask + 1) * 1000u / 44100u));
            Done = true;
        }
    }
    xSemaphoreGive(LendLock);
    return Done;
}

void AudioOut_StopGame(void)
{
    RingFlush(&Game);
    GamePrimed = false;
}

// Gives the game buffer's memory back (the music player needs it to start
// while Bluetooth is on). Call with the game link stopped. A reader that took
// the pointer just before it is cleared gets 50 ms to finish with it.
void AudioOut_FreeGame(void)
{
    TakeLendLock();
    uint32_t *pOld = RingDetach(&Game);
    GamePrimed = false;
    if (pOld != NULL && MusicLent && pOld == LentBuffer)
    {
        // Borrowed from music: give it back instead.
        RingAttach(&Music, LentBuffer, LentMask, true);
        LentBuffer = NULL;
        MusicLent = false;
    }
    else if (pOld != NULL) free(pOld);
    GameBufferHeld = false;
    xSemaphoreGive(LendLock);
}

bool AudioOut_GameBufferHeld(void) { return GameBufferHeld; }

void AudioOut_DescribeBuffers(char *pOut, size_t Size)
{
    const uint32_t MusicFrames = Music.p != NULL ? Music.Mask + 1 : 0;
    const uint32_t GameFrames = Game.p != NULL ? Game.Mask + 1 : 0;
    snprintf(pOut, Size, "music=%lums%s%s game=%lums%s",
             (unsigned long)(MusicFrames * 1000u / 44100u), Music.InIram ? " IRAM" : "",
             MusicLent ? " (lent to game)" : "",
             (unsigned long)(GameFrames * 1000u / 44100u), Game.InIram ? " IRAM" : "");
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
    const uint32_t Put = RingPut(&Game, pSamples, (uint32_t)Frames);
    GameFramesIn += (uint32_t)Frames;
    GameFramesDropped += (uint32_t)Frames - Put;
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
    bool GameHeard = false;
    if (Game.p != NULL)
    {
        const uint32_t Fill = RingFill(&Game);
        if (GamePrimed && Fill < GameMinFill) GameMinFill = Fill;
        // Start at half full at most: waiting for a full ring (a 23 ms one)
        // drops whatever arrives meanwhile and keeps refilling (garbled sound).
        const uint32_t StartAt = (Game.Mask + 1) / 2 < kGameStartFrames ? (Game.Mask + 1) / 2 : kGameStartFrames;
        if (!GamePrimed && Fill >= StartAt) GamePrimed = true;
        if (GamePrimed && Fill < kGameLowFrames)
        {
            GamePrimed = false;
            ++GameRefills;
        }
        if (GamePrimed && !GameMuted) GameHeard = true;
        if (GamePrimed)
        {
            int16_t Chunk[2 * 64];
            for (uint32_t Done = 0; Done < Frames;)
            {
                uint32_t n = Frames - Done;
                if (n > 64) n = 64;
                n = RingGet(&Game, Chunk, n);
                if (n == 0) break;
                GameFramesMixed += n;
                // SOUND CHECK (MUSIC+GAME): the game at the music's loudness.
                if (!GameMuted && SoundFx_GetGameSoundCheck()) SoundFx_ProcessGame(Chunk, n, kAudioOut_SampleRate);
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

    // MONO also covers game sound over Bluetooth (music is already mono).
    if (SoundFx_GetMono()) SoundFx_Mono(pSamples, Frames);

    // Headphones that can't set their own volume: the wheel's level here.
    if (SoftwareMaster)
    {
        const uint32_t G = kGainQ15[Master <= kAudioOut_MaxVolume ? Master : kAudioOut_MaxVolume];
        if (G < 32767)
            for (uint32_t i = 0; i < 2 * Frames; ++i) pSamples[i] = Scale(pSamples[i], G);
    }

    // A sound starting or stopping (the game cut off as music starts, music
    // running dry or starting) joins smoothly instead of clicking.
    static int16_t LastL, LastR;
    static bool HadMusic, HadGame;
    const bool HasMusic = Got > 0;
    if (Got > 0 && Got < Frames)        // music ran out partway through this block
        SoundFx_SmoothJoin(pSamples + 2 * Got, Frames - Got, pSamples[2 * Got - 2], pSamples[2 * Got - 1]);
    if (HasMusic != HadMusic || GameHeard != HadGame) SoundFx_SmoothJoin(pSamples, Frames, LastL, LastR);
    HadMusic = HasMusic;
    HadGame = GameHeard;
    if (Frames > 0)
    {
        LastL = pSamples[2 * (Frames - 1)];
        LastR = pSamples[2 * (Frames - 1) + 1];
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
        {
            printf("AUDIO level: peak=%d, music=%lu%%, game=%s, underruns=%lu, 3000 ms sent in %lu ms, "
                   "free=%u largest=%u\n", Peak, (unsigned long)((uint64_t)GotBytes * 100u / PulledBytes),
                   GamePrimed ? "on" : "off", (unsigned long)Underruns,
                   (unsigned long)((Now - WindowStart) / 1000),
                   (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
            if (Game.p != NULL)
                printf("AUDIO game: in=%lu dropped=%lu mixed=%lu (3 s at 44.1k = 132300) refills=%lu "
                       "lowest=%lu fill=%lu/%lu muted=%d level=%+ld cB\n",
                       (unsigned long)GameFramesIn, (unsigned long)GameFramesDropped,
                       (unsigned long)GameFramesMixed, (unsigned long)GameRefills,
                       (unsigned long)(GameMinFill == UINT32_MAX ? 0 : GameMinFill),
                       (unsigned long)RingFill(&Game), (unsigned long)(Game.Mask + 1), GameMuted ? 1 : 0,
                       (long)SoundFx_GameGainCentiDb());
        }
        GameFramesIn = GameFramesDropped = GameFramesMixed = GameRefills = 0;
        GameMinFill = UINT32_MAX;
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
