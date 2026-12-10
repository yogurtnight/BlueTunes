#include "fpga_audio.h"

#include "board.h"
#include "fpga_tx.h"
#include "pwrmgr.h"
#include "resampler.h"

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "hal/i2s_ll.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include <stdio.h>
#include <string.h>

static const char *TAG __attribute__((unused)) = "FpgaAudio";

// TX (music out) and RX (game audio in) use separate I2S controllers so each
// can have its own settings; both follow the FPGA's BCLK and WS.
#define TX_PORT I2S_NUM_0
#define RX_PORT I2S_NUM_1

enum {
    kMinMajor = 18,
    kMinMinor = 39,

    // Format bits (saved by the link test): which ESP32 I2S options make the
    // data line up with the FPGA, and whether left/right come out swapped.
    kFmt_BitShift = 1 << 0,     // Philips (1-bit delay) vs MSB-aligned
    kFmt_MsbRight = 1 << 1,     // ESP32 16-bit stereo word order option
    kFmt_Swap     = 1 << 2,     // swap left/right in software
    kFmt_Default  = kFmt_BitShift | kFmt_MsbRight,   // ESP-IDF's Philips default

    kTxDescs = 4,
    kTxFramesPerDesc = 240,     // 4 x 5.5 ms
    kRxDescs = 3,
    kRxFramesPerDesc = 128,     // 3 x 2.9 ms
    kRxChunkFrames = 128,
    kRxOutFrames = 136,         // >= 128 * 44100 / 43691 + 2
    kRxTaskStack = 2560,
    kRxTaskPriority = 6,
    kRxTaskCore = 1,
};

static const char *const kNvsNamespace = "cm_audio";
static const char *const kNvsKeyFormat = "link_fmt";    // low nibble RX, high nibble TX
static const char *const kNvsKeyClock = "link_clk3";     // index into kClocks

// The ESP32's I2S block follows the FPGA's BCLK, but it still runs its own
// internal clock, derived from the "sample rate" given to ESP-IDF (8 x BCLK in
// slave mode). At the real rate that clock comes from a fractional divider of
// 160 MHz, and the link test found a whole frame of zeros reaching the FPGA
// about every 56 frames. These are the alternatives the link test tries; the
// rate here only sets that internal clock, the real rate is the FPGA's.
// TxInv: the music output reads the FPGA's BCLK inverted, so the ESP32 sees
// WS change half a bit away from its own sampling edge (the FPGA changes WS
// on BCLK's falling edge; if the ESP32 looks at WS on that same edge, which
// edge wins depends on wiring delays, and a lost frame boundary would explain
// a whole frame going missing). TxFmt: format for that case (-1: the one
// found by the link test).
// BckDiv: ESP-IDF fixes a slave's internal clock at 8 x BCLK, the bare
// minimum; with BckDiv the internal clock is Rate/43691 times faster and the
// divider is set to match, so the ESP32 samples BCLK and WS more finely.
typedef struct { uint32_t Rate; i2s_clock_src_t Source; bool TxInv; int8_t TxFmt; uint8_t BckDiv; const char *pName; } LinkClock_t;
static const LinkClock_t kClocks[] = {
    { FPGA_AUDIO_RATE,     I2S_CLK_SRC_DEFAULT, false, -1, 0,  "160 MHz / 14.3 (original)" },
    { FPGA_AUDIO_RATE,     I2S_CLK_SRC_APLL,    false, -1, 0,  "APLL" },
    { 2 * FPGA_AUDIO_RATE, I2S_CLK_SRC_APLL,    false, -1, 16, "APLL x2, 16 x BCLK" },
    { 4 * FPGA_AUDIO_RATE, I2S_CLK_SRC_APLL,    false, -1, 32, "APLL x4, 32 x BCLK" },
    { FPGA_AUDIO_RATE,     I2S_CLK_SRC_APLL,    true,  kFmt_BitShift | kFmt_MsbRight, 0, "APLL, other edge, philips" },
    { FPGA_AUDIO_RATE,     I2S_CLK_SRC_APLL,    true,  kFmt_MsbRight, 0, "APLL, other edge, msb" },
    { 4 * FPGA_AUDIO_RATE, I2S_CLK_SRC_APLL,    true,  kFmt_BitShift | kFmt_MsbRight, 32, "APLL x4, other edge, philips" },
    { 4 * FPGA_AUDIO_RATE, I2S_CLK_SRC_APLL,    true,  kFmt_MsbRight, 32, "APLL x4, other edge, msb" },
};
enum { kClockCount = sizeof(kClocks) / sizeof(kClocks[0]) };
static uint8_t ClockIndex;

static volatile bool Available;
static uint8_t RxFormat = kFmt_Default;
static uint8_t TxFormat = kFmt_Default;
static bool FormatLoaded;

static i2s_chan_handle_t TxChan;

// The speaker feeder task (audio_out.c) writes to TxChan while the routing
// timer may close or reopen it: TxLock keeps those apart.
static StaticSemaphore_t TxLockBuffer;
static SemaphoreHandle_t TxLock;
static portMUX_TYPE TxLockInit = portMUX_INITIALIZER_UNLOCKED;

static void LockTx(void)
{
    if (TxLock == NULL)
    {
        portENTER_CRITICAL(&TxLockInit);
        if (TxLock == NULL) TxLock = xSemaphoreCreateMutexStatic(&TxLockBuffer);
        portEXIT_CRITICAL(&TxLockInit);
    }
    xSemaphoreTake(TxLock, portMAX_DELAY);
}

static void UnlockTx(void)
{
    xSemaphoreGive(TxLock);
}
static i2s_chan_handle_t RxChan;
static volatile bool TxOn;
static volatile bool TestMode;
static bool SleepInhibited;

static TaskHandle_t RxTask;
static volatile bool RxStop;
static FpgaGameSink_t GameSink;

// ---------------------------------------------------------------------------
static void LoadFormat(void)
{
    if (FormatLoaded) return;
    FormatLoaded = true;
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) != ESP_OK) return;
    uint8_t Saved;
    if (nvs_get_u8(Handle, kNvsKeyFormat, &Saved) == ESP_OK)
    {
        RxFormat = Saved & 0x0F;
        TxFormat = Saved >> 4;
    }
    if (nvs_get_u8(Handle, kNvsKeyClock, &Saved) == ESP_OK && Saved < kClockCount) ClockIndex = Saved;
    nvs_close(Handle);
}

static void SaveFormat(void)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) != ESP_OK) return;
    (void)nvs_set_u8(Handle, kNvsKeyFormat, (uint8_t)((TxFormat << 4) | (RxFormat & 0x0F)));
    (void)nvs_set_u8(Handle, kNvsKeyClock, ClockIndex);
    (void)nvs_commit(Handle);
    nvs_close(Handle);
}

static void SysCtlChanged(void)
{
    FPGA_Tx_SendSysCtl();
}

uint16_t FpgaAudio_SysCtlBits(void)
{
    return (uint16_t)((TxOn ? (1u << 15) : 0u) | (TestMode ? (1u << 8) : 0u));
}

void FpgaAudio_SetFpgaVersion(uint8_t Major, uint8_t Minor)
{
    const bool Now = Major > kMinMajor || (Major == kMinMajor && Minor >= kMinMinor);
    if (Now == Available) return;
    printf("AUDIO FPGA %u.%u: speaker link %s\n", Major, Minor, Now ? "available" : "not available");
    Available = Now;
    // A freshly loaded FPGA starts with its control word cleared: send it again.
    SysCtlChanged();
}

bool FpgaAudio_IsAvailable(void) { return Available; }
bool FpgaAudio_TxRunning(void)   { return TxChan != NULL; }
bool FpgaAudio_RxRunning(void)   { return RxChan != NULL; }

static void SwapHalves(int16_t *p, size_t Frames)
{
    for (size_t k = 0; k < Frames; ++k)
    {
        const int16_t t = p[2 * k];
        p[2 * k] = p[2 * k + 1];
        p[2 * k + 1] = t;
    }
}

static esp_err_t OpenChannel(i2s_port_t Port, bool Tx, uint8_t Format, int Descs, int FramesPerDesc,
                             i2s_chan_handle_t *pChan)
{
    i2s_chan_config_t ChanCfg = I2S_CHANNEL_DEFAULT_CONFIG(Port, I2S_ROLE_SLAVE);
    ChanCfg.dma_desc_num = Descs;
    ChanCfg.dma_frame_num = FramesPerDesc;
    ChanCfg.auto_clear = true;      // TX sends silence if we fall behind

    esp_err_t Err = i2s_new_channel(&ChanCfg, Tx ? pChan : NULL, Tx ? NULL : pChan);
    if (Err != ESP_OK) return Err;

    i2s_std_config_t Std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kClocks[ClockIndex].Rate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = PIN_NUM_I2S_BCLK,
            .ws = PIN_NUM_I2S_WS,
            .dout = Tx ? PIN_NUM_I2S_DOUT : I2S_GPIO_UNUSED,
            .din = Tx ? I2S_GPIO_UNUSED : PIN_NUM_I2S_DIN,
            .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
        },
    };
    // A slave's internal clock must be well above BCLK (1.4 MHz).
    Std.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_512;
    Std.clk_cfg.clk_src = kClocks[ClockIndex].Source;
    if (Tx && kClocks[ClockIndex].TxInv)
    {
        Std.gpio_cfg.invert_flags.bclk_inv = true;
        if (kClocks[ClockIndex].TxFmt >= 0) Format = (uint8_t)kClocks[ClockIndex].TxFmt | (Format & kFmt_Swap);
    }
    Std.slot_cfg.bit_shift = (Format & kFmt_BitShift) != 0;
    Std.slot_cfg.msb_right = (Format & kFmt_MsbRight) != 0;

    Err = i2s_channel_init_std_mode(*pChan, &Std);
    if (Err == ESP_OK && kClocks[ClockIndex].BckDiv != 0)
    {
        i2s_dev_t *pHw = I2S_LL_GET_HW(Port);
        if (Tx) i2s_ll_tx_set_bck_div_num(pHw, kClocks[ClockIndex].BckDiv);
        else    i2s_ll_rx_set_bck_div_num(pHw, kClocks[ClockIndex].BckDiv);
    }
    if (Err == ESP_OK) Err = i2s_channel_enable(*pChan);
    if (Err != ESP_OK)
    {
        (void)i2s_del_channel(*pChan);
        *pChan = NULL;
    }
    return Err;
}

static void CloseChannel(i2s_chan_handle_t *pChan)
{
    if (*pChan == NULL) return;
    (void)i2s_channel_disable(*pChan);
    (void)i2s_del_channel(*pChan);
    *pChan = NULL;
}

// ---------------------------------------------------------------------------
// TX: music to the FPGA
// ---------------------------------------------------------------------------
esp_err_t FpgaAudio_StartTx(void)
{
    if (!Available) return ESP_ERR_NOT_SUPPORTED;
    if (TxChan != NULL) return ESP_OK;
    LoadFormat();
    LockTx();
    const esp_err_t Err = TxChan != NULL ? ESP_OK :
                          OpenChannel(TX_PORT, true, TxFormat, kTxDescs, kTxFramesPerDesc, &TxChan);
    UnlockTx();
    if (Err != ESP_OK)
    {
        printf("AUDIO speaker link start failed: %s\n", esp_err_to_name(Err));
        return Err;
    }
    // Music plays with the menu closed; light sleep would stop the link.
    if (!SleepInhibited)
    {
        PwrMgr_InhibitSleep();
        SleepInhibited = true;
    }
    TxOn = true;
    SysCtlChanged();
    return ESP_OK;
}

static void ReopenRxIfRunning(void);

void FpgaAudio_StopTx(void)
{
    if (TxChan == NULL) return;
    TxOn = false;
    SysCtlChanged();
    LockTx();
    CloseChannel(&TxChan);
    UnlockTx();
    if (SleepInhibited)
    {
        PwrMgr_AllowSleep();
        SleepInhibited = false;
    }
    // Both channels listen to the same clock pins. In case removing one
    // channel resets those pins, set the other one up again.
    ReopenRxIfRunning();
}

size_t FpgaAudio_Write(const int16_t *pSamples, size_t Bytes, uint32_t Timeout_ms)
{
    if (TxChan == NULL || pSamples == NULL) return 0;
    Bytes &= ~(size_t)3;
    LockTx();
    size_t Done = 0;
    if (TxChan == NULL)
    {
        // closed meanwhile
    }
    else if (!(TxFormat & kFmt_Swap))
    {
        (void)i2s_channel_write(TxChan, pSamples, Bytes, &Done, Timeout_ms);
    }
    else
    {
        // Swap left/right through a small buffer.
        int16_t Chunk[2 * 64];
        while (Done < Bytes)
        {
            size_t n = Bytes - Done;
            if (n > sizeof(Chunk)) n = sizeof(Chunk);
            memcpy(Chunk, (const uint8_t *)pSamples + Done, n);
            SwapHalves(Chunk, n / 4);
            size_t Written = 0;
            (void)i2s_channel_write(TxChan, Chunk, n, &Written, Timeout_ms);
            Done += Written;
            if (Written < n) break;
        }
    }
    UnlockTx();
    return Done & ~(size_t)3;
}

// ---------------------------------------------------------------------------
// RX: game audio from the FPGA, for Bluetooth
// ---------------------------------------------------------------------------
static void RxMain(void *pArg)
{
    (void)pArg;
    int16_t In[2 * kRxChunkFrames];
    int16_t Out[2 * kRxOutFrames];
    Resampler_t Resampler;
    Resampler_Init(&Resampler, FPGA_AUDIO_RATE, 44100);
    while (!RxStop)
    {
        size_t Got = 0;
        if (i2s_channel_read(RxChan, In, sizeof(In), &Got, 100) != ESP_OK || Got < 4) continue;
        const size_t Frames = Got / 4;
        if (RxFormat & kFmt_Swap) SwapHalves(In, Frames);
        const size_t Produced = Resampler_Process(&Resampler, In, Frames, Out, kRxOutFrames);
        if (GameSink != NULL && Produced > 0) GameSink(Out, Produced);
    }
    RxTask = NULL;
    vTaskDelete(NULL);
}

esp_err_t FpgaAudio_StartRx(FpgaGameSink_t Sink)
{
    if (!Available) return ESP_ERR_NOT_SUPPORTED;
    if (RxChan != NULL) return ESP_OK;
    LoadFormat();
    esp_err_t Err = OpenChannel(RX_PORT, false, RxFormat, kRxDescs, kRxFramesPerDesc, &RxChan);
    if (Err != ESP_OK)
    {
        printf("AUDIO game audio link start failed: %s\n", esp_err_to_name(Err));
        return Err;
    }
    GameSink = Sink;
    RxStop = false;
    if (xTaskCreatePinnedToCore(RxMain, "game_rx", kRxTaskStack, NULL, kRxTaskPriority, &RxTask, kRxTaskCore) != pdPASS)
    {
        RxTask = NULL;
        CloseChannel(&RxChan);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void StopRxOnly(void)
{
    if (RxChan == NULL) return;
    RxStop = true;
    for (int k = 0; k < 30 && RxTask != NULL; ++k) vTaskDelay(pdMS_TO_TICKS(10));
    CloseChannel(&RxChan);
}

static void ReopenRxIfRunning(void)
{
    if (RxChan == NULL) return;
    const FpgaGameSink_t Sink = GameSink;
    StopRxOnly();
    (void)FpgaAudio_StartRx(Sink);
}

void FpgaAudio_StopRx(void)
{
    if (RxChan == NULL) return;
    StopRxOnly();
    // Same as in FpgaAudio_StopTx: set the music channel up again.
    if (TxChan != NULL)
    {
        LockTx();
        CloseChannel(&TxChan);
        (void)OpenChannel(TX_PORT, true, TxFormat, kTxDescs, kTxFramesPerDesc, &TxChan);
        UnlockTx();
        if (TxChan == NULL)
        {
            TxOn = false;
            SysCtlChanged();
            if (SleepInhibited)
            {
                PwrMgr_AllowSleep();
                SleepInhibited = false;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Link test ("audio linktest")
// ---------------------------------------------------------------------------
static const char *FormatName(uint8_t Fmt)
{
    static char Name[48];
    snprintf(Name, sizeof(Name), "%s%s%s", (Fmt & kFmt_BitShift) ? "philips" : "msb",
             (Fmt & kFmt_MsbRight) ? "" : "+msb_left", (Fmt & kFmt_Swap) ? "+swap" : "");
    return Name;
}

// Reads frames and reports which interpretation (as sent / swapped) gives
// Want for every frame. Returns 0 none, 1 as sent, 2 swapped.
// Sends one constant word continuously while reading the echo back, so the
// sending side never runs dry (it would send silence) during the check.
// Returns 1 if every frame read matched, 2 if all matched with left/right
// swapped, 0 for wrong data, -1 for no data.
// Where the bad frames were in the last check (printed when it fails).
typedef struct { int Start, Length; uint16_t L, R; } BadRun_t;
static BadRun_t BadRuns[8];
static int BadRunCount, BadFrames, ZeroFrames;

// Returns 1 if every frame matched as sent and 2 if every frame matched with
// left/right swapped, ignoring frames of all zeros (counted in ZeroFrames);
// 0 for wrong data, -1 for no data. BadFrames counts every frame that wasn't
// right, zeros included.
static int EchoMatchesFor(i2s_chan_handle_t Tx, i2s_chan_handle_t Rx, int16_t WantL, int16_t WantR, int Rounds,
                          bool Verbose)
{
    int16_t Word[2 * 64];
    int16_t Buf[2 * 64];
    for (int k = 0; k < 64; ++k) { Word[2 * k] = WantL; Word[2 * k + 1] = WantR; }
    size_t Written = 0;
    for (int k = 0; k < kTxDescs * kTxFramesPerDesc / 64 + 1; ++k)
        (void)i2s_channel_write(Tx, Word, sizeof(Word), &Written, 200);
    int Direct = 0, Swapped = 0, Total = 0;
    bool InRun = false, RunRecorded = false;
    BadRunCount = 0;
    BadFrames = 0;
    ZeroFrames = 0;
    for (int Round = 0; Round < Rounds; ++Round)
    {
        (void)i2s_channel_write(Tx, Word, sizeof(Word), &Written, 200);
        size_t Got = 0;
        if (i2s_channel_read(Rx, Buf, sizeof(Buf), &Got, 200) != ESP_OK) continue;
        // Skip what the receive buffers held from before the echo started.
        if (Round < (kRxDescs * kRxFramesPerDesc) / 64 + 4) continue;
        for (size_t k = 0; k < Got / 4; ++k, ++Total)
        {
            const bool D = Buf[2 * k] == WantL && Buf[2 * k + 1] == WantR;
            const bool S = Buf[2 * k] == WantR && Buf[2 * k + 1] == WantL;
            Direct += D;
            Swapped += S;
            if (!D && !S)
            {
                ++BadFrames;
                if (Buf[2 * k] == 0 && Buf[2 * k + 1] == 0) ++ZeroFrames;
                if (InRun)
                {
                    if (RunRecorded) ++BadRuns[BadRunCount - 1].Length;
                }
                else
                {
                    RunRecorded = BadRunCount < 8;
                    if (RunRecorded)
                        BadRuns[BadRunCount++] = (BadRun_t){ Total, 1, (uint16_t)Buf[2 * k], (uint16_t)Buf[2 * k + 1] };
                }
                InRun = true;
            }
            else InRun = false;
        }
    }
    if (Total == 0) return -1;
    if (Verbose && BadFrames != 0)
    {
        printf("linktest:   %d of %d frames right (%d of the bad ones all zeros)\n", Total - BadFrames, Total,
               ZeroFrames);
        for (int k = 0; k < BadRunCount && k < 3; ++k)
            printf("linktest:     bad from frame %d for %d frames, first %04X %04X\n",
                   BadRuns[k].Start, BadRuns[k].Length, BadRuns[k].L, BadRuns[k].R);
    }
    if (Direct + ZeroFrames == Total && Direct > Total / 2) return 1;
    if (Swapped + ZeroFrames == Total && Swapped > Total / 2) return 2;
    return 0;
}

static int EchoMatches(i2s_chan_handle_t Tx, i2s_chan_handle_t Rx, int16_t WantL, int16_t WantR)
{
    return EchoMatchesFor(Tx, Rx, WantL, WantR, 32, false);
}

static int ReadMatches(i2s_chan_handle_t Chan, int16_t WantL, int16_t WantR)
{
    int16_t Buf[2 * 64];
    int Direct = 0, Swapped = 0, Total = 0;
    for (int Round = 0; Round < 20; ++Round)
    {
        size_t Got = 0;
        if (i2s_channel_read(Chan, Buf, sizeof(Buf), &Got, 200) != ESP_OK) continue;
        if (Round < 4) continue;    // let the DMA fill with fresh data
        for (size_t k = 0; k < Got / 4; ++k, ++Total)
        {
            if (Buf[2 * k] == WantL && Buf[2 * k + 1] == WantR) ++Direct;
            if (Buf[2 * k] == WantR && Buf[2 * k + 1] == WantL) ++Swapped;
        }
    }
    if (Total == 0) return -1;      // no data at all: no clock from the FPGA?
    if (Direct == Total) return 1;
    if (Swapped == Total) return 2;
    return 0;
}

// Counting check: sends a counter (left = n, right = n ^ 5A5A, never 0) and
// checks that the echo counts up by exactly one per frame. A fixed pattern
// can't show frames that arrive twice, go missing or get mixed up; this can.
static void RampCheck(i2s_chan_handle_t Tx, i2s_chan_handle_t Rx)
{
    int16_t Word[2 * 64];
    int16_t Buf[2 * 64];
    uint16_t n = 1;
    size_t Written = 0;
    for (int Round = -(kTxDescs * kTxFramesPerDesc / 64 + 1); Round < 300; ++Round)
    {
        for (int k = 0; k < 64; ++k)
        {
            Word[2 * k] = (int16_t)n;
            Word[2 * k + 1] = (int16_t)(n ^ 0x5A5A);
            if (++n == 0) n = 1;
        }
        (void)i2s_channel_write(Tx, Word, sizeof(Word), &Written, 200);
        if (Round < 0) continue;
        static int Ok, Zero, Repeat, Back, Skip, Jump, Torn, Frames;
        static int SkipBy[5];
        static uint16_t Prev, Around[12];
        static int AroundCount, AroundWanted;
        static bool HavePrev;
        if (Round == 0)
        {
            Ok = Zero = Repeat = Back = Skip = Jump = Torn = Frames = 0;
            memset(SkipBy, 0, sizeof(SkipBy));
            AroundCount = 0;
            AroundWanted = 0;
            HavePrev = false;
        }
        size_t Got = 0;
        if (i2s_channel_read(Rx, Buf, sizeof(Buf), &Got, 200) != ESP_OK) continue;
        if (Round < (kRxDescs * kRxFramesPerDesc) / 64 + 4) continue;
        for (size_t k = 0; k < Got / 4; ++k)
        {
            uint16_t L = (uint16_t)Buf[2 * k], R = (uint16_t)Buf[2 * k + 1];
            if (RxFormat & kFmt_Swap) { const uint16_t t = L; L = R; R = t; }
            ++Frames;
            if (AroundWanted > 0 && AroundCount < 12) { Around[AroundCount++] = L; --AroundWanted; }
            if (L == 0 && R == 0) { ++Zero; continue; }
            if ((uint16_t)(L ^ 0x5A5A) != R) { ++Torn; continue; }
            if (HavePrev)
            {
                const uint16_t d = (uint16_t)(L - Prev);
                bool Odd = true;
                if (d == 1 || (Prev == 0xFFFF && L == 1)) { ++Ok; Odd = false; }
                else if (d == 0) ++Repeat;
                else if (d >= 0x8000) ++Back;
                else if (d <= 5) { ++Skip; ++SkipBy[d - 1]; }
                else ++Jump;
                if (Odd && AroundCount == 0)
                {
                    Around[AroundCount++] = Prev;
                    Around[AroundCount++] = L;
                    AroundWanted = 6;
                }
            }
            Prev = L;
            HavePrev = true;
        }
        if (Round == 299)
        {
            printf("linktest: counting check, %d frames: %d in order, %d all zeros, %d repeated, "
                   "%d went back, %d skipped ahead (by 2:%d 3:%d 4:%d 5:%d), %d jumped, %d torn\n",
                   Frames, Ok, Zero, Repeat, Back, Skip, SkipBy[1], SkipBy[2], SkipBy[3], SkipBy[4], Jump, Torn);
            if (AroundCount > 0)
            {
                printf("linktest:   first odd spot (left values):");
                for (int i = 0; i < AroundCount; ++i) printf(" %04X", Around[i]);
                printf("\n");
            }
        }
    }
}

int FpgaAudio_RunLinkTest(void)
{
    if (!Available)
    {
        printf("linktest: the FPGA doesn't have the audio link (needs FPGA 18.39 or newer)\n");
        return 1;
    }
    FpgaAudio_StopTx();
    FpgaAudio_StopRx();
    LoadFormat();

    // 1) FPGA -> ESP32: fixed pattern 8421 / 0F35.
    TestMode = true;
    TxOn = false;
    SysCtlChanged();
    vTaskDelay(pdMS_TO_TICKS(100));
    int FoundRx = -1;
    const uint8_t Bases[4] = { kFmt_BitShift | kFmt_MsbRight, kFmt_BitShift, kFmt_MsbRight, 0 };
    for (int b = 0; b < 4 && FoundRx < 0; ++b)
    {
        i2s_chan_handle_t Chan = NULL;
        if (OpenChannel(RX_PORT, false, Bases[b], kRxDescs, kRxFramesPerDesc, &Chan) != ESP_OK) continue;
        const int r = ReadMatches(Chan, (int16_t)0x8421, (int16_t)0x0F35);
        CloseChannel(&Chan);
        printf("linktest: FPGA->ESP32 with %s: %s\n", FormatName(Bases[b]),
               r < 0 ? "NO DATA (no clock from the FPGA?)" : r == 1 ? "OK" : r == 2 ? "OK, left/right swapped" : "wrong data");
        if (r < 0) { TestMode = false; SysCtlChanged(); return 1; }
        if (r > 0) FoundRx = Bases[b] | (r == 2 ? kFmt_Swap : 0);
    }
    if (FoundRx < 0)
    {
        printf("linktest: FAILED, no setting reads the FPGA's test pattern\n");
        TestMode = false;
        SysCtlChanged();
        return 1;
    }

    // 2) ESP32 -> FPGA -> ESP32: the FPGA echoes what it receives.
    int FoundTx = -1;
    TxOn = true;            // enable + test = echo
    SysCtlChanged();
    vTaskDelay(pdMS_TO_TICKS(100));
    for (int b = 0; b < 4 && FoundTx < 0; ++b)
    {
        // Both channels are set up fresh for every try, receive side last,
        // so removing a channel can't leave the shared clock pins unset.
        i2s_chan_handle_t Tx = NULL, Rx = NULL;
        if (OpenChannel(TX_PORT, true, Bases[b], kTxDescs, kTxFramesPerDesc, &Tx) != ESP_OK) continue;
        if (OpenChannel(RX_PORT, false, (uint8_t)FoundRx, kRxDescs, kRxFramesPerDesc, &Rx) != ESP_OK)
        {
            CloseChannel(&Tx);
            continue;
        }
        int r = EchoMatches(Tx, Rx, (int16_t)0x1357, (int16_t)0xC0DE);
        CloseChannel(&Rx);
        CloseChannel(&Tx);
        // The read side's own swap was already found in step 1.
        if (r > 0 && (FoundRx & kFmt_Swap)) r = (r == 1) ? 2 : 1;
        printf("linktest: ESP32->FPGA with %s: %s\n", FormatName(Bases[b]),
               r == 1 ? "OK" : r == 2 ? "OK, left/right swapped" : r < 0 ? "no data" : "wrong data");
        if (r > 0) FoundTx = Bases[b] | (r == 2 ? kFmt_Swap : 0);
    }
    TxOn = false;
    TestMode = false;
    SysCtlChanged();

    if (FoundTx < 0)
    {
        printf("linktest: FAILED, no setting gets music to the FPGA intact\n");
        return 1;
    }
    RxFormat = (uint8_t)FoundRx;
    TxFormat = (uint8_t)FoundTx;

    // 3) Find an internal clock with which nothing gets lost: a longer run
    // (about 0.3 s) with each, keeping the first that is perfect, else the
    // one with the fewest bad frames.
    const uint8_t OldClock = ClockIndex;
    int BestClock = -1, BestBad = 0;
    TxOn = true;
    TestMode = true;
    SysCtlChanged();
    vTaskDelay(pdMS_TO_TICKS(50));
    for (int c = 0; c < kClockCount; ++c)
    {
        ClockIndex = (uint8_t)c;
        i2s_chan_handle_t Tx = NULL, Rx = NULL;
        const esp_err_t Err = OpenChannel(TX_PORT, true, TxFormat, kTxDescs, kTxFramesPerDesc, &Tx);
        if (Err == ESP_OK && OpenChannel(RX_PORT, false, RxFormat, kRxDescs, kRxFramesPerDesc, &Rx) != ESP_OK)
            CloseChannel(&Tx);
        if (Tx == NULL)
        {
            printf("linktest: clock %s: can't be used here\n", kClocks[c].pName);
            continue;
        }
        const int r = EchoMatchesFor(Tx, Rx, (int16_t)0x1357, (int16_t)0xC0DE, 220, false);
        CloseChannel(&Rx);
        CloseChannel(&Tx);
        printf("linktest: clock %s: %s", kClocks[c].pName, r <= 0 ? "wrong data" : "");
        if (r > 0) printf("%d bad frames in 0.3 s (%d all zeros)", BadFrames, ZeroFrames);
        printf("\n");
        if (r > 0 && (BestClock < 0 || BadFrames < BestBad))
        {
            BestClock = c;
            BestBad = BadFrames;
        }
        if (r > 0 && BadFrames == 0) break;
    }
    ClockIndex = BestClock >= 0 ? (uint8_t)BestClock : OldClock;

    // 4) Counting check with the chosen settings.
    {
        i2s_chan_handle_t Tx = NULL, Rx = NULL;
        if (OpenChannel(TX_PORT, true, TxFormat, kTxDescs, kTxFramesPerDesc, &Tx) == ESP_OK &&
            OpenChannel(RX_PORT, false, RxFormat, kRxDescs, kRxFramesPerDesc, &Rx) == ESP_OK)
            RampCheck(Tx, Rx);
        CloseChannel(&Rx);
        CloseChannel(&Tx);
    }

    TxOn = false;
    TestMode = false;
    SysCtlChanged();

    SaveFormat();
    printf("linktest: %s (in: %s, ", BestBad == 0 && BestClock >= 0 ? "PASSED" : "NOT PERFECT, using the best",
           FormatName(RxFormat));
    printf("out: %s, clock: %s), saved\n", FormatName(TxFormat), kClocks[ClockIndex].pName);
    return (BestBad == 0 && BestClock >= 0) ? 0 : 1;
}
