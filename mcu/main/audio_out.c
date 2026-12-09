#include "audio_out.h"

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
    kDefaultVolume = 10,
};

// The buffer between the music player and Bluetooth holds one 32-bit word
// per stereo frame (left in the low half, right in the high half) and is only
// ever touched with whole 32-bit reads and writes. That lets it live in the
// ESP32's spare instruction RAM (IRAM), which allows nothing else, and leaves
// normal RAM to the Bluetooth stack. Falls back to normal RAM if needed.
// Capacities in frames (powers of two), tried in order.
static const uint32_t kIramFrames[] = { 4096, 2048 };   // 93 ms / 46 ms
static const uint32_t kDramFrames = 1024;                // 23 ms
// Plain instruction RAM (not the area shared with data RAM).
#define IRAM_ONLY_LOW  0x40080000u
#define IRAM_ONLY_HIGH 0x400A0000u

static const char *const kNvsNamespace = "cm_audio";
static const char *const kNvsKeyVolume = "volume";

// Volume steps mapped to a roughly perceptual curve (Q15 gain).
static const uint16_t kGainQ15[kAudioOut_MaxVolume + 1] = {
    0, 128, 256, 512, 819, 1229, 1720, 2294, 3277,
    4588, 6144, 8192, 11469, 15073, 19661, 25559, 32767,
};

static volatile uint32_t *volatile Ring;
static uint32_t RingMask;               // capacity - 1
static volatile uint32_t Head;          // next frame to write (player)
static volatile uint32_t Tail;          // next frame to read (Bluetooth)
static portMUX_TYPE RingLock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool Active;
static volatile uint8_t Volume = kDefaultVolume;
static volatile uint32_t Underruns;
static volatile bool SoftwareVolume = true;
static volatile bool Verbose;

void AudioOut_SetVerbose(bool On) { Verbose = On; }
bool AudioOut_IsVerbose(void)     { return Verbose; }

esp_err_t AudioOut_EnsureBuffer(void)
{
    // Allocated the first time something plays, not at boot. Kept afterwards:
    // the Bluetooth task may read it at any moment.
    if (Ring != NULL) return ESP_OK;
    uint32_t *pNew = NULL;
    uint32_t Frames = 0;
    for (size_t k = 0; k < sizeof(kIramFrames) / sizeof(kIramFrames[0]) && pNew == NULL; ++k)
    {
        pNew = heap_caps_malloc(kIramFrames[k] * 4u, MALLOC_CAP_EXEC | MALLOC_CAP_32BIT);
        if (pNew != NULL && ((uintptr_t)pNew < IRAM_ONLY_LOW || (uintptr_t)pNew + kIramFrames[k] * 4u > IRAM_ONLY_HIGH))
        {
            free(pNew);     // came from RAM shared with data: no gain
            pNew = NULL;
        }
        if (pNew != NULL) Frames = kIramFrames[k];
    }
    const bool InIram = pNew != NULL;
    if (pNew == NULL)
    {
        Frames = kDramFrames;
        pNew = heap_caps_malloc(Frames * 4u, MALLOC_CAP_8BIT);
    }
    if (pNew == NULL)
    {
        ESP_LOGE(TAG, "no memory for audio buffer");
        return ESP_ERR_NO_MEM;
    }
    if (Verbose) printf("AUDIO buffer: %lu ms in %s\n", (unsigned long)(Frames * 1000u / kAudioOut_SampleRate),
           InIram ? "IRAM" : "RAM");
    portENTER_CRITICAL(&RingLock);
    RingMask = Frames - 1;
    Head = Tail = 0;
    Ring = pNew;
    portEXIT_CRITICAL(&RingLock);
    return ESP_OK;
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

size_t AudioOut_Write(const int16_t *pSamples, size_t Bytes, uint32_t Timeout_ms)
{
    volatile uint32_t *const pRing = Ring;
    if (pRing == NULL || pSamples == NULL || Bytes < 4) return 0;
    const uint32_t Frames = (uint32_t)(Bytes / 4);
    uint32_t Done = 0;
    const TickType_t Deadline = xTaskGetTickCount() + pdMS_TO_TICKS(Timeout_ms);
    while (Done < Frames)
    {
        portENTER_CRITICAL(&RingLock);
        const uint32_t H = Head, T = Tail;
        portEXIT_CRITICAL(&RingLock);
        uint32_t Space = RingMask + 1 - (H - T);
        if (Space == 0)
        {
            if ((int32_t)(Deadline - xTaskGetTickCount()) <= 0) break;
            vTaskDelay(1);
            continue;
        }
        if (Space > Frames - Done) Space = Frames - Done;
        for (uint32_t i = 0; i < Space; ++i)
        {
            const int16_t *p = pSamples + 2 * (Done + i);
            pRing[(H + i) & RingMask] = (uint32_t)(uint16_t)p[0] | ((uint32_t)(uint16_t)p[1] << 16);
        }
        portENTER_CRITICAL(&RingLock);
        Head = H + Space;
        portEXIT_CRITICAL(&RingLock);
        Done += Space;
    }
    return (size_t)Done * 4;
}

bool AudioOut_IsReady(void)
{
    return Ring != NULL;
}

void AudioOut_Flush(void)
{
    portENTER_CRITICAL(&RingLock);
    Tail = Head;
    portEXIT_CRITICAL(&RingLock);
}

static void ApplyVolume(int16_t *pSamples, size_t Count)
{
    if (!SoftwareVolume) return;
    const uint32_t Gain = kGainQ15[Volume <= kAudioOut_MaxVolume ? Volume : kAudioOut_MaxVolume];
    if (Gain >= 32767) return;
    for (size_t k = 0; k < Count; ++k)
    {
        pSamples[k] = (int16_t)(((int32_t)pSamples[k] * (int32_t)Gain) >> 15);
    }
}

void AudioOut_Read(int16_t *pSamples, size_t Bytes)
{
    static bool Announced;
    if (!Announced)
    {
        // First request from the Bluetooth stack: proves the stream is running.
        Announced = true;
        if (Verbose) printf("AUDIO first pull from Bluetooth: %u bytes\n", (unsigned)Bytes);
    }
    size_t Filled = 0;
    volatile uint32_t *const pRing = Ring;
    if (pRing != NULL)
    {
        portENTER_CRITICAL(&RingLock);
        const uint32_t H = Head, T = Tail;
        portEXIT_CRITICAL(&RingLock);
        uint32_t Frames = H - T;
        if (Frames > Bytes / 4) Frames = (uint32_t)(Bytes / 4);
        for (uint32_t i = 0; i < Frames; ++i)
        {
            const uint32_t W = pRing[(T + i) & RingMask];
            pSamples[2 * i] = (int16_t)(uint16_t)(W & 0xFFFFu);
            pSamples[2 * i + 1] = (int16_t)(uint16_t)(W >> 16);
        }
        portENTER_CRITICAL(&RingLock);
        if (Tail == T) Tail = T + Frames;   // unless flushed meanwhile
        portEXIT_CRITICAL(&RingLock);
        Filled = (size_t)Frames * 4;
    }
    if (Filled < Bytes)
    {
        if (Active && Filled == 0) ++Underruns;
        memset((uint8_t *)pSamples + Filled, 0, Bytes - Filled);
    }
    // Sound level check for the log: loudest sample over ~3 s, before volume.
    static int Peak;
    static uint32_t PulledBytes;
    static uint32_t GotBytes;       // how much of what was asked for was real audio
    static uint32_t ShortPulls;     // requests only partly filled
    static int64_t WindowStart;     // to check the stream runs at real-time speed
    if (WindowStart == 0) WindowStart = esp_timer_get_time();
    for (size_t k = 0; k < Filled / sizeof(int16_t); ++k)
    {
        const int V = pSamples[k] < 0 ? -pSamples[k] : pSamples[k];
        if (V > Peak) Peak = V;
    }
    PulledBytes += (uint32_t)Bytes;
    GotBytes += (uint32_t)Filled;
    if (Filled < Bytes && Active) ++ShortPulls;
    if (PulledBytes >= 3u * 44100u * 4u)
    {
        const int64_t Now = esp_timer_get_time();
        if (Verbose) printf("AUDIO level: peak=%d of 32767, volume=%u%s, filled=%lu%%, short=%lu, underruns=%lu, "
               "3000 ms of audio sent in %lu ms, free=%u largest=%u\n", Peak,
               (unsigned)Volume, SoftwareVolume ? "" : " (set on headphones)",
               (unsigned long)((uint64_t)GotBytes * 100u / PulledBytes), (unsigned long)ShortPulls,
               (unsigned long)Underruns, (unsigned long)((Now - WindowStart) / 1000),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        WindowStart = Now;
        Peak = 0;
        PulledBytes = 0;
        GotBytes = 0;
        ShortPulls = 0;
    }

    ApplyVolume(pSamples, Filled / sizeof(int16_t));
}

void AudioOut_SetActive(bool IsActive) { Active = IsActive; }
bool AudioOut_IsActive(void)           { return Active; }
uint8_t AudioOut_GetVolume(void)       { return Volume; }
uint32_t AudioOut_GetUnderruns(void)   { return Underruns; }

void AudioOut_SetSoftwareVolume(bool Enabled) { SoftwareVolume = Enabled; }

void AudioOut_SetVolumeUnsaved(uint8_t NewVolume)
{
    Volume = NewVolume > kAudioOut_MaxVolume ? kAudioOut_MaxVolume : NewVolume;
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
