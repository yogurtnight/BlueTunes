#include "audio_out.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "nvs.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "AudioOut";

enum {
    // ~46 ms at 44.1 kHz stereo. Small because RAM is very tight with
    // Bluetooth on; raise it if music stutters and FREE RAM allows.
    kBufferBytes = 6 * 1024,           // ~35 ms at 44.1 kHz stereo
    kDefaultVolume = 10,
};

static const char *const kNvsNamespace = "cm_audio";
static const char *const kNvsKeyVolume = "volume";

// Volume steps mapped to a roughly perceptual curve (Q15 gain).
static const uint16_t kGainQ15[kAudioOut_MaxVolume + 1] = {
    0, 128, 256, 512, 819, 1229, 1720, 2294, 3277,
    4588, 6144, 8192, 11469, 15073, 19661, 25559, 32767,
};

static RingbufHandle_t volatile Ring;
static volatile bool Active;
static volatile uint8_t Volume = kDefaultVolume;
static volatile uint32_t Underruns;
static volatile bool SoftwareVolume = true;

esp_err_t AudioOut_EnsureBuffer(void)
{
    // Allocated the first time something plays, not at boot, so people who
    // never use the audio features keep the RAM. Kept afterwards: the
    // Bluetooth task may read it at any moment, so freeing it isn't safe.
    if (Ring != NULL) return ESP_OK;
    RingbufHandle_t New = xRingbufferCreate(kBufferBytes, RINGBUF_TYPE_BYTEBUF);
    if (New == NULL)
    {
        ESP_LOGE(TAG, "no memory for %u byte buffer", (unsigned)kBufferBytes);
        return ESP_ERR_NO_MEM;
    }
    Ring = New;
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
    if (Ring == NULL || pSamples == NULL || Bytes == 0) return 0;
    // Byte buffers accept partial writes only as whole items, so send in
    // modest chunks to make progress even when the buffer is nearly full.
    const uint8_t *pBytes = (const uint8_t *)pSamples;
    size_t Sent = 0;
    const TickType_t Deadline = xTaskGetTickCount() + pdMS_TO_TICKS(Timeout_ms);
    while (Sent < Bytes)
    {
        size_t Chunk = Bytes - Sent;
        if (Chunk > 1024) Chunk = 1024;
        const TickType_t Now = xTaskGetTickCount();
        const TickType_t Wait = (int32_t)(Deadline - Now) > 0 ? Deadline - Now : 0;
        if (xRingbufferSend(Ring, pBytes + Sent, Chunk, Wait) != pdTRUE) break;
        Sent += Chunk;
    }
    return Sent;
}

bool AudioOut_IsReady(void)
{
    return Ring != NULL;
}

void AudioOut_Flush(void)
{
    if (Ring == NULL) return;
    for (;;)
    {
        size_t Got = 0;
        void *pItem = xRingbufferReceiveUpTo(Ring, &Got, 0, kBufferBytes);
        if (pItem == NULL) break;
        vRingbufferReturnItem(Ring, pItem);
    }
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
        printf("AUDIO first pull from Bluetooth: %u bytes\n", (unsigned)Bytes);
    }
    uint8_t *pOut = (uint8_t *)pSamples;
    size_t Filled = 0;

    // A byte ring buffer can hand back data in two pieces when it wraps.
    for (int Pass = 0; Ring != NULL && Pass < 2 && Filled < Bytes; ++Pass)
    {
        size_t Got = 0;
        void *pItem = xRingbufferReceiveUpTo(Ring, &Got, 0, Bytes - Filled);
        if (pItem == NULL) break;
        memcpy(pOut + Filled, pItem, Got);
        vRingbufferReturnItem(Ring, pItem);
        Filled += Got;
    }

    // Every write and read is a whole number of 4-byte stereo frames and the
    // buffer size is a multiple of 4, so Filled always lands on a frame edge.
    if (Filled < Bytes)
    {
        if (Active && Filled == 0) ++Underruns;
        memset(pOut + Filled, 0, Bytes - Filled);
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
        printf("AUDIO level: peak=%d of 32767, volume=%u%s, filled=%lu%%, short=%lu, underruns=%lu, "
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
