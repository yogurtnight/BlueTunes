#include "bt_audio.h"

#include "pwrmgr.h"

#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_bt.h"
#include "esp_bt_device.h"
#include "esp_bt_main.h"
#include "esp_console.h"
#include "esp_gap_bt_api.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "BtAudio";

// ---------------------------------------------------------------------------
// Tunables
// ---------------------------------------------------------------------------
enum {
    // Turn the radio off after this long with no headphones connected and
    // nothing being set up. This is the main protection against battery drain.
    kAutoOff_ms = 3 * 60 * 1000,

    // With headphones connected, keep them for this long with nothing playing
    // before turning the radio off. Dropping them sooner hands them to the
    // phone (which grabs them right away) in the middle of a play session.
    kConnectedIdleOff_ms = 15 * 60 * 1000,

    // Suspend the A2DP stream after this long with nothing to play. AirPods
    // go quiet and the ESP32 stops encoding silence. Resuming takes ~1 s.
    kSuspendAfterIdle_ms = 4000,

    kStreamStartTimeout_ms = 4000,
    kScanDuration_units = 8,            // x 1.28 s
    kReconnectAttempts = 2,     // only when we were the headphones' last device
    kReconnectInterval_ms = 8000,

    // After the link drops because the headphones went out of range (not
    // because they chose to leave), keep calling them for a while so they
    // come back on their own when you walk back.
    kLinkLossAttempts = 12,
    kLinkLossInterval_ms = 10000,

    // How long to wait after a disconnect for the reason to arrive before
    // deciding whether the headphones left us or just went out of range.
    kLeaveDecision_ms = 2000,

    kDisconnectWait_ms = 2500,

    // Pairing. Car stereos and receivers often pair, hang up, and then either
    // call us back or expect a second call, and some want to do the choosing
    // themselves. So: PAIR NEW makes us visible for a while, and once a
    // device has paired we answer its calls and try a few more times.
    kPairWindow_ms = 60000,
    kPairAttempts = 4,
    kPairRetry_ms = 3000,

    kTaskStack = 3584,
    kTaskPriority = 6,
    kQueueDepth = 8,
    kTick_ms = 200,
};

static const char *const kNvsNamespace = "cm_audio";
static const char *const kNvsKeyAddr = "bt_addr";
static const char *const kNvsKeyName = "bt_name";
static const char *const kNvsKeyLast = "bt_last";
static const char *const kNvsKeyAggressive = "bt_aggr";
static const char *const kNvsKeyDevices = "bt_devs";   // list, current first (bt_addr/bt_name: the current one)

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
typedef enum {
    kMsg_Enable,
    kMsg_Disable,
    kMsg_Scan,
    kMsg_Pair,
    kMsg_ConnectSaved,
    kMsg_ConnectSavedAt,        // Index: remembered device
    kMsg_ForgetAt,              // Index: remembered device
    kMsg_Disconnect,
    kMsg_Forget,
    // Events forwarded from stack callbacks
    kMsg_EvtConnected,
    kMsg_EvtDisconnected,
    kMsg_EvtSourceReady,
    kMsg_EvtScanDone,
    kMsg_EvtLinkLost,
    kMsg_SetVolume,
    kMsg_SetAggressive,
    kMsg_EvtRemoteControl,      // AVRCP link up (Index 1) or down (0)
    kMsg_EvtRemoteCaps,
    kMsg_EvtPaired,             // a device paired with us (the keys are made)
    kMsg_EvtPeerVolume,         // Index = volume the headphones report, 0..127
} MsgType_t;

typedef struct {
    MsgType_t Type;
    uint8_t Index;
    esp_bd_addr_t Addr;
} Msg_t;

typedef struct {
    esp_bd_addr_t Addr;
    char Name[kBtAudio_NameLength];
} FoundDevice_t;

typedef enum {
    kStream_Stopped,
    kStream_Starting,
    kStream_Started,
    kStream_Suspending,
} StreamState_t;

static portMUX_TYPE StateLock = portMUX_INITIALIZER_UNLOCKED;
static BtAudioStatus_t Status;
static FoundDevice_t Found[kBtAudio_MaxFound];
// Remembered devices, most recently used first. Names are read by other tasks
// (under StateLock); the list changes only in the manager task (and at init).
static FoundDevice_t SavedList[kBtAudio_MaxSaved];
static esp_bd_addr_t SavedAddr;         // SavedList[0].Addr, the current device
static uint8_t ReconnectNext;           // automatic reconnect: next device to try
static bool ConnectAfterDisconnect;     // CONNECT to another device: once this one has gone
static esp_bd_addr_t PeerAddr;          // device we are connecting/connected to
static int PendingPairIndex = -1;       // index into Found while pairing
static bool PairAuthed;                 // ... and it has paired; only the music link is missing
static int PairAttemptsLeft;
static bool PairRetryDue;               // call it again at PairRetryAt
static TickType_t PairRetryAt;
static bool PairWindowOpen;             // PAIR NEW: visible until PairWindowEnd
static TickType_t PairWindowEnd;
static FoundDevice_t LastPaired;        // under StateLock: the device kMsg_EvtPaired is about

static QueueHandle_t Queue;
static BtPcmSource_t PcmSource;
static BtDemandFn_t DemandFn;
static BtRemoteHandler_t RemoteHandler;

// Owned by the manager task only
static bool ControllerMemReleased;
static bool SleepInhibited;
// "We were the last device the headphones used." Set when they connect to us;
// kept if the link ends on our side (Bluetooth off, auto-off, power off);
// cleared if they leave on their side (another device took them, case closed)
// or the user disconnects. Saved in NVS. Only when it's set do we reach out to
// the headphones on our own when Bluetooth turns on.
static bool WasLastDevice;
static bool LocalDisconnect;    // the next disconnect was requested by us
static bool AutoConnecting;     // current connect attempt is an automatic one
static StreamState_t Stream;
static TickType_t StreamStateSince;
static TickType_t LastActivity;
static TickType_t LastDemand;
// Headphones that connect while a song is playing: the stream waits until
// they're done connecting (remote control, volume), as it does when they
// connect first and the song comes later.
enum { kStreamSettle_ms = 1500, kNoPull_ms = 3000 };
static TickType_t ConnectedAt;
static volatile TickType_t LastPull;    // the last time the stream took sound
static TickType_t NextReconnect;
static int ReconnectsLeft;
static TickType_t ConnectStartedAt;

// Remote (AVRCP absolute) volume
enum {
    kTl_GetCaps = 1,
    kTl_VolumeNotify = 2,
    kTl_SetVolume = 3,
    kVolumeLevels = 16,         // matches kAudioOut_MaxVolume
    kVolumeGap_ms = 300,
    // AGGRESSIVE on: keep calling the saved headphones (taking them from any
    // other device) for about 2 minutes after Bluetooth turns on or after
    // another device takes them. Not forever, so the radio can still switch
    // itself off when they really aren't around.
    kAggressiveAttempts = 8,
    kAggressiveInterval_ms = 15000,
    kTakeBackDelay_ms = 5000,
    kSignalCheck_ms = 5000,
};
static volatile bool RemoteVolume;          // headphones handle volume
static bool RemoteLinkUp;                   // AVRCP connected (manager task)
static volatile uint8_t WantedLevel = 10;   // 0..kVolumeLevels
static volatile uint16_t PeerEventBits;     // events the headphones can notify
static int SentLevel = -1;                  // last level sent to the headphones
static volatile bool Aggressive = true;     // AUDIO > AGGRESSIVE, saved in NVS
static TickType_t LastVolumeSend;
static TickType_t LastSignalCheck;
static uint32_t ReconnectGap_ms = kReconnectInterval_ms;
static bool LeavePending;       // headphones disconnected on their side; reason not settled yet
static TickType_t LeftAt;
static bool LinkLostSeen;       // the radio link timed out (out of range)
static TickType_t LinkLostAt;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
static void Touch(void)
{
    // Caller holds StateLock
    ++Status.Generation;
}

static void SetMessage(const char *pMessage)
{
    portENTER_CRITICAL(&StateLock);
    snprintf(Status.Message, sizeof(Status.Message), "%s", pMessage);
    Touch();
    portEXIT_CRITICAL(&StateLock);
}

static void SetPower(BtPower_t Power)
{
    portENTER_CRITICAL(&StateLock);
    Status.Power = Power;
    Touch();
    portEXIT_CRITICAL(&StateLock);
}

static void SetLink(BtLink_t Link)
{
    portENTER_CRITICAL(&StateLock);
    Status.Link = Link;
    Touch();
    portEXIT_CRITICAL(&StateLock);
}

static BtPower_t GetPower(void)
{
    portENTER_CRITICAL(&StateLock);
    const BtPower_t Power = Status.Power;
    portEXIT_CRITICAL(&StateLock);
    return Power;
}

static BtLink_t GetLink(void)
{
    portENTER_CRITICAL(&StateLock);
    const BtLink_t Link = Status.Link;
    portEXIT_CRITICAL(&StateLock);
    return Link;
}

static void Post(MsgType_t Type, uint8_t Index, const uint8_t *pAddr)
{
    if (Queue == NULL) return;
    Msg_t Msg = { .Type = Type, .Index = Index };
    if (pAddr != NULL) memcpy(Msg.Addr, pAddr, sizeof(esp_bd_addr_t));
    if (xQueueSend(Queue, &Msg, 0) != pdTRUE)
    {
        ESP_LOGW(TAG, "queue full, dropped %d", Type);
    }
}

static void StartConnect(const uint8_t *pAddr);

static void CopyName(char Out[kBtAudio_NameLength], const char *pIn, size_t Length)
{
    size_t k = 0;
    for (; k < Length && k + 1 < kBtAudio_NameLength && pIn[k] != '\0'; ++k)
    {
        Out[k] = pIn[k];
    }
    Out[k] = '\0';
}

static void FormatAddrName(char Out[kBtAudio_NameLength], const uint8_t *pAddr)
{
    snprintf(Out, kBtAudio_NameLength, "DEVICE %02X:%02X:%02X",
             pAddr[3], pAddr[4], pAddr[5]);
}

// ---------------------------------------------------------------------------
// Saved headphones (NVS)
// ---------------------------------------------------------------------------
// The list in memory -> Status and SavedAddr. Caller holds StateLock.
static void PublishSavedLocked(void)
{
    Status.HasSaved = Status.NumSaved > 0;
    if (Status.HasSaved)
    {
        memcpy(SavedAddr, SavedList[0].Addr, sizeof(esp_bd_addr_t));
        snprintf(Status.SavedName, sizeof(Status.SavedName), "%s", SavedList[0].Name);
    }
    else
    {
        memset(SavedAddr, 0, sizeof(SavedAddr));
        Status.SavedName[0] = '\0';
    }
    Touch();
}

static void WriteSavedList(void)
{
    uint8_t Blob[1 + kBtAudio_MaxSaved * (sizeof(esp_bd_addr_t) + kBtAudio_NameLength)];
    portENTER_CRITICAL(&StateLock);
    const uint8_t Count = Status.NumSaved;
    Blob[0] = Count;
    for (uint8_t k = 0; k < Count; ++k)
    {
        uint8_t *p = &Blob[1 + k * (sizeof(esp_bd_addr_t) + kBtAudio_NameLength)];
        memcpy(p, SavedList[k].Addr, sizeof(esp_bd_addr_t));
        memcpy(p + sizeof(esp_bd_addr_t), SavedList[k].Name, kBtAudio_NameLength);
    }
    esp_bd_addr_t Current;
    char CurrentName[kBtAudio_NameLength];
    memcpy(Current, SavedAddr, sizeof(Current));
    snprintf(CurrentName, sizeof(CurrentName), "%s", Status.SavedName);
    portEXIT_CRITICAL(&StateLock);

    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) != ESP_OK) return;
    (void)nvs_set_blob(Handle, kNvsKeyDevices, Blob, 1 + Count * (sizeof(esp_bd_addr_t) + kBtAudio_NameLength));
    // The current device also goes where older versions look for it.
    if (Count > 0)
    {
        (void)nvs_set_blob(Handle, kNvsKeyAddr, Current, sizeof(esp_bd_addr_t));
        (void)nvs_set_str(Handle, kNvsKeyName, CurrentName);
    }
    else
    {
        (void)nvs_erase_key(Handle, kNvsKeyAddr);
        (void)nvs_erase_key(Handle, kNvsKeyName);
    }
    (void)nvs_commit(Handle);
    nvs_close(Handle);
}

static void LoadSaved(void)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) != ESP_OK) return;

    uint8_t Blob[1 + kBtAudio_MaxSaved * (sizeof(esp_bd_addr_t) + kBtAudio_NameLength)];
    size_t BlobLen = sizeof(Blob);
    uint8_t Count = 0;
    bool Migrate = false;
    if (nvs_get_blob(Handle, kNvsKeyDevices, Blob, &BlobLen) == ESP_OK && BlobLen >= 1)
    {
        Count = Blob[0];
        const size_t Entry = sizeof(esp_bd_addr_t) + kBtAudio_NameLength;
        if (Count > kBtAudio_MaxSaved) Count = kBtAudio_MaxSaved;
        if (BlobLen < 1 + Count * Entry) Count = (uint8_t)((BlobLen - 1) / Entry);
        for (uint8_t k = 0; k < Count; ++k)
        {
            const uint8_t *p = &Blob[1 + k * Entry];
            memcpy(SavedList[k].Addr, p, sizeof(esp_bd_addr_t));
            memcpy(SavedList[k].Name, p + sizeof(esp_bd_addr_t), kBtAudio_NameLength);
            SavedList[k].Name[kBtAudio_NameLength - 1] = '\0';
        }
    }
    else
    {
        // Older versions remembered one device.
        size_t AddrLen = sizeof(esp_bd_addr_t);
        char Name[kBtAudio_NameLength] = {0};
        size_t NameLen = sizeof(Name);
        if (nvs_get_blob(Handle, kNvsKeyAddr, SavedList[0].Addr, &AddrLen) == ESP_OK &&
            AddrLen == sizeof(esp_bd_addr_t))
        {
            if (nvs_get_str(Handle, kNvsKeyName, Name, &NameLen) != ESP_OK)
            {
                FormatAddrName(Name, SavedList[0].Addr);
            }
            snprintf(SavedList[0].Name, sizeof(SavedList[0].Name), "%s", Name);
            Count = 1;
            Migrate = true;
        }
    }
    uint8_t Last = 0;
    if (nvs_get_u8(Handle, kNvsKeyLast, &Last) == ESP_OK) WasLastDevice = Last != 0;
    uint8_t Aggr = 1;
    if (nvs_get_u8(Handle, kNvsKeyAggressive, &Aggr) == ESP_OK) Aggressive = Aggr != 0;
    nvs_close(Handle);

    portENTER_CRITICAL(&StateLock);
    Status.NumSaved = Count;
    PublishSavedLocked();
    portEXIT_CRITICAL(&StateLock);
    if (Migrate) WriteSavedList();
}

static void SetLastDevice(bool Last)
{
    if (WasLastDevice == Last) return;
    WasLastDevice = Last;
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) != ESP_OK) return;
    (void)nvs_set_u8(Handle, kNvsKeyLast, Last ? 1 : 0);
    (void)nvs_commit(Handle);
    nvs_close(Handle);
}

static int FindSaved(const uint8_t *pAddr)
{
    int Found = -1;
    portENTER_CRITICAL(&StateLock);
    for (uint8_t k = 0; k < Status.NumSaved; ++k)
    {
        if (memcmp(SavedList[k].Addr, pAddr, sizeof(esp_bd_addr_t)) == 0) { Found = k; break; }
    }
    portEXIT_CRITICAL(&StateLock);
    return Found;
}

// Makes a remembered device the current one. Saved only if the order changed.
static void MoveToFront(int Index)
{
    if (Index <= 0) return;
    portENTER_CRITICAL(&StateLock);
    if (Index < Status.NumSaved)
    {
        const FoundDevice_t Device = SavedList[Index];
        memmove(&SavedList[1], &SavedList[0], (size_t)Index * sizeof(SavedList[0]));
        SavedList[0] = Device;
        PublishSavedLocked();
    }
    portEXIT_CRITICAL(&StateLock);
    WriteSavedList();
}

// Remembers a device as the current one (new pairing). A full list drops the
// one used longest ago.
static void StoreSaved(const uint8_t *pAddr, const char *pName)
{
    const int Existing = FindSaved(pAddr);
    esp_bd_addr_t Dropped = {0};
    bool DropBond = false;
    portENTER_CRITICAL(&StateLock);
    int From = Existing >= 0 ? Existing : Status.NumSaved;
    if (Existing < 0 && Status.NumSaved == kBtAudio_MaxSaved)
    {
        From = kBtAudio_MaxSaved - 1;
        memcpy(Dropped, SavedList[From].Addr, sizeof(Dropped));
        DropBond = true;
    }
    else if (Existing < 0)
    {
        ++Status.NumSaved;
    }
    memmove(&SavedList[1], &SavedList[0], (size_t)From * sizeof(SavedList[0]));
    memcpy(SavedList[0].Addr, pAddr, sizeof(esp_bd_addr_t));
    snprintf(SavedList[0].Name, sizeof(SavedList[0].Name), "%s", pName);
    PublishSavedLocked();
    portEXIT_CRITICAL(&StateLock);
    if (DropBond && GetPower() == kBtPower_On) esp_bt_gap_remove_bond_device(Dropped);
    WriteSavedList();
}

static void RemoveSaved(int Index)
{
    portENTER_CRITICAL(&StateLock);
    if (Index >= 0 && Index < Status.NumSaved)
    {
        memmove(&SavedList[Index], &SavedList[Index + 1],
                (size_t)(Status.NumSaved - Index - 1) * sizeof(SavedList[0]));
        --Status.NumSaved;
        PublishSavedLocked();
    }
    portEXIT_CRITICAL(&StateLock);
    WriteSavedList();
}

// Forgets the current device.
static void ClearSaved(void)
{
    RemoveSaved(0);
}

static bool HasSaved(void)
{
    portENTER_CRITICAL(&StateLock);
    const bool Saved = Status.HasSaved;
    portEXIT_CRITICAL(&StateLock);
    return Saved;
}

// The automatic reconnect goes through the remembered devices in turn,
// current first.
static void ConnectNextSaved(void)
{
    esp_bd_addr_t Addr;
    bool Have = false;
    portENTER_CRITICAL(&StateLock);
    if (Status.NumSaved > 0)
    {
        memcpy(Addr, SavedList[ReconnectNext % Status.NumSaved].Addr, sizeof(Addr));
        Have = true;
    }
    portEXIT_CRITICAL(&StateLock);
    ++ReconnectNext;
    if (Have) StartConnect(Addr);
}

// Be reachable (connectable, still invisible) only when we have saved
// headphones to wait for and aren't in the middle of pairing new ones.
// Otherwise headphones that remember us from before a FORGET keep knocking
// while we try to pair, and the two connection attempts collide.
// Exceptions: a device that has already paired may call us, and while PAIR NEW
// is open anything can find us (a car's own "add device" list).
static void UpdateScanMode(bool Pairing)
{
    if (PairWindowOpen && !Pairing && GetLink() != kBtLink_Connected)
    {
        esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_GENERAL_DISCOVERABLE);
        return;
    }
    if (Pairing && PairAuthed)
    {
        esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
        return;
    }
    // With headphones connected nobody else gets in either: a device that
    // remembers us kept connecting and being turned away every few seconds,
    // on the same radio the music goes out on.
    const bool Connectable = HasSaved() && !Pairing && GetLink() != kBtLink_Connected;
    esp_bt_gap_set_scan_mode(Connectable ? ESP_BT_CONNECTABLE : ESP_BT_NON_CONNECTABLE,
                             ESP_BT_NON_DISCOVERABLE);
}


// ---------------------------------------------------------------------------
// Stack callbacks (run in the Bluetooth stack's task: keep them short)
// ---------------------------------------------------------------------------
static void HandleDiscoveryResult(const esp_bt_gap_cb_param_t *pParam)
{
    uint32_t Cod = 0;
    char Name[kBtAudio_NameLength] = {0};
    uint8_t *pEir = NULL;

    for (int k = 0; k < pParam->disc_res.num_prop; ++k)
    {
        const esp_bt_gap_dev_prop_t *pProp = &pParam->disc_res.prop[k];
        switch (pProp->type)
        {
            case ESP_BT_GAP_DEV_PROP_COD:
                Cod = *(uint32_t *)pProp->val;
                break;
            case ESP_BT_GAP_DEV_PROP_BDNAME:
                CopyName(Name, (const char *)pProp->val, (size_t)pProp->len);
                break;
            case ESP_BT_GAP_DEV_PROP_EIR:
                pEir = (uint8_t *)pProp->val;
                break;
            default:
                break;
        }
    }

    printf("BT found %02X:%02X:%02X class=0x%06lx\n", pParam->disc_res.bda[3], pParam->disc_res.bda[4],
           pParam->disc_res.bda[5], (unsigned long)Cod);

    // Only list audio devices (headphones, speakers). Devices that do not
    // report a class at all are kept, just in case.
    if (Cod != 0 && esp_bt_gap_is_valid_cod(Cod) &&
        esp_bt_gap_get_cod_major_dev(Cod) != ESP_BT_COD_MAJOR_DEV_AV)
    {
        return;
    }

    if (Name[0] == '\0' && pEir != NULL)
    {
        uint8_t Length = 0;
        uint8_t *pName = esp_bt_gap_resolve_eir_data(pEir, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &Length);
        if (pName == NULL)
        {
            pName = esp_bt_gap_resolve_eir_data(pEir, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &Length);
        }
        if (pName != NULL) CopyName(Name, (const char *)pName, Length);
    }
    if (Name[0] == '\0') FormatAddrName(Name, pParam->disc_res.bda);

    portENTER_CRITICAL(&StateLock);
    int Slot = -1;
    for (int k = 0; k < Status.NumFound; ++k)
    {
        if (memcmp(Found[k].Addr, pParam->disc_res.bda, sizeof(esp_bd_addr_t)) == 0)
        {
            Slot = k;
            break;
        }
    }
    if (Slot < 0 && Status.NumFound < kBtAudio_MaxFound)
    {
        Slot = Status.NumFound++;
        memcpy(Found[Slot].Addr, pParam->disc_res.bda, sizeof(esp_bd_addr_t));
        Found[Slot].Name[0] = '\0';
    }
    if (Slot >= 0 && (Found[Slot].Name[0] == '\0' || strncmp(Found[Slot].Name, "DEVICE ", 7) == 0))
    {
        snprintf(Found[Slot].Name, sizeof(Found[Slot].Name), "%s", Name);
        Touch();
    }
    portEXIT_CRITICAL(&StateLock);
}

static void GapCallback(esp_bt_gap_cb_event_t Event, esp_bt_gap_cb_param_t *pParam)
{
    switch (Event)
    {
        case ESP_BT_GAP_DISC_RES_EVT:
            HandleDiscoveryResult(pParam);
            break;

        case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
            if (pParam->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED)
            {
                Post(kMsg_EvtScanDone, 0, NULL);
            }
            break;

        case ESP_BT_GAP_AUTH_CMPL_EVT:
            printf("BT auth %02X:%02X:%02X status=%d\n", pParam->auth_cmpl.bda[3],
                   pParam->auth_cmpl.bda[4], pParam->auth_cmpl.bda[5], pParam->auth_cmpl.stat);
            if (pParam->auth_cmpl.stat != ESP_BT_STATUS_SUCCESS)
            {
                char Text[kBtAudio_NameLength];
                snprintf(Text, sizeof(Text), "Pairing failed (%d)", pParam->auth_cmpl.stat);
                SetMessage(Text);
            }
            else
            {
                portENTER_CRITICAL(&StateLock);
                memcpy(LastPaired.Addr, pParam->auth_cmpl.bda, sizeof(LastPaired.Addr));
                CopyName(LastPaired.Name, (const char *)pParam->auth_cmpl.device_name,
                         sizeof(pParam->auth_cmpl.device_name));
                portEXIT_CRITICAL(&StateLock);
                Post(kMsg_EvtPaired, 0, pParam->auth_cmpl.bda);
            }
            break;

        case ESP_BT_GAP_KEY_NOTIF_EVT:
            printf("BT the other side asks for the code %06lu\n", (unsigned long)pParam->key_notif.passkey);
            break;

        case ESP_BT_GAP_READ_RSSI_DELTA_EVT:
            // 0 = signal inside the ideal range (-45..-20 dBm); negative = weaker.
            printf("BT signal: %d%s\n", (int)pParam->read_rssi_delta.rssi_delta,
                   pParam->read_rssi_delta.rssi_delta == 0 ? " (good)" :
                   pParam->read_rssi_delta.rssi_delta < 0 ? " (below ideal)" : " (very strong)");
            break;

        case ESP_BT_GAP_MODE_CHG_EVT:
            // Sniff mode means the link only wakes every "interval" slots:
            // fine while idle, but it can't carry a music stream.
            printf("BT link mode %s (%u, interval %u slots)\n",
                   pParam->mode_chg.mode == ESP_BT_PM_MD_ACTIVE ? "active" :
                   pParam->mode_chg.mode == ESP_BT_PM_MD_SNIFF ? "sniff" : "other",
                   (unsigned)pParam->mode_chg.mode, (unsigned)pParam->mode_chg.interval);
            break;

        case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT:
        {
            unsigned Stat = (unsigned)pParam->acl_conn_cmpl_stat.stat;
            if (Stat >= 0x100) Stat -= 0x100;
            printf("BT link up %02X:%02X:%02X status=0x%02X\n", pParam->acl_conn_cmpl_stat.bda[3],
                   pParam->acl_conn_cmpl_stat.bda[4], pParam->acl_conn_cmpl_stat.bda[5], Stat);
            break;
        }

        case ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT:
        {
            // ESP-IDF reports HCI reasons as 0x100 + the HCI code.
            unsigned Reason = (unsigned)pParam->acl_disconn_cmpl_stat.reason;
            if (Reason >= 0x100) Reason -= 0x100;
            printf("BT link down %02X:%02X:%02X reason=0x%02X\n", pParam->acl_disconn_cmpl_stat.bda[3],
                   pParam->acl_disconn_cmpl_stat.bda[4], pParam->acl_disconn_cmpl_stat.bda[5], Reason);
            // 0x08 connection timeout, 0x22 LMP response timeout: the radio
            // link was lost (out of range), the headphones didn't choose to go.
            if (Reason == 0x08 || Reason == 0x22)
            {
                Post(kMsg_EvtLinkLost, (uint8_t)Reason, pParam->acl_disconn_cmpl_stat.bda);
            }
            break;
        }

        case ESP_BT_GAP_PIN_REQ_EVT:
        {
            // Legacy (pre-2.1) devices. Most use 0000.
            printf("BT asked for a PIN, sending 0000\n");
            esp_bt_pin_code_t Pin = {'0', '0', '0', '0'};
            esp_bt_gap_pin_reply(pParam->pin_req.bda, true, 4, Pin);
            break;
        }

        case ESP_BT_GAP_CFM_REQ_EVT:
            // Numeric comparison: there is no keypad or way to show a code on
            // the headphones, so accept.
            printf("BT confirm request, accepting\n");
            esp_bt_gap_ssp_confirm_reply(pParam->cfm_req.bda, true);
            break;

        default:
            break;
    }
}

static void A2dpCallback(esp_a2d_cb_event_t Event, esp_a2d_cb_param_t *pParam)
{
    switch (Event)
    {
        case ESP_A2D_CONNECTION_STATE_EVT:
            printf("BT a2dp %02X:%02X:%02X state=%d reason=%d\n", pParam->conn_stat.remote_bda[3],
                   pParam->conn_stat.remote_bda[4], pParam->conn_stat.remote_bda[5],
                   pParam->conn_stat.state, pParam->conn_stat.disc_rsn);
            if (pParam->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED)
            {
                Post(kMsg_EvtConnected, 0, pParam->conn_stat.remote_bda);
            }
            else if (pParam->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED)
            {
                Post(kMsg_EvtDisconnected, 0, pParam->conn_stat.remote_bda);
            }
            break;

        case ESP_A2D_AUDIO_STATE_EVT:
        {
            // Compare against STARTED only: the name of the "suspended" state
            // changed between ESP-IDF 5.x releases.
            const bool Started = pParam->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED;
            printf("BT audio state=%d (%s)\n", pParam->audio_stat.state, Started ? "streaming" : "not streaming");
            portENTER_CRITICAL(&StateLock);
            Status.Streaming = Started;
            Touch();
            portEXIT_CRITICAL(&StateLock);
            break;
        }

        case ESP_A2D_MEDIA_CTRL_ACK_EVT:
            printf("BT media ctrl cmd=%d status=%d\n", pParam->media_ctrl_stat.cmd, pParam->media_ctrl_stat.status);
            if (pParam->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY &&
                pParam->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS)
            {
                Post(kMsg_EvtSourceReady, 0, NULL);
            }
            break;

        default:
            break;
    }
}

static int32_t A2dpDataCallback(uint8_t *pData, int32_t Length)
{
    if (pData == NULL || Length <= 0) return 0;
    LastPull = xTaskGetTickCount();
    if (PcmSource != NULL)
    {
        PcmSource((int16_t *)pData, (size_t)Length);
    }
    else
    {
        memset(pData, 0, (size_t)Length);
    }
    return Length;
}

static void AvrcCtCallback(esp_avrc_ct_cb_event_t Event, esp_avrc_ct_cb_param_t *pParam)
{
    switch (Event)
    {
        case ESP_AVRC_CT_CONNECTION_STATE_EVT:
            printf("BT remote control %s\n", pParam->conn_stat.connected ? "connected" : "disconnected");
            Post(kMsg_EvtRemoteControl, pParam->conn_stat.connected ? 1 : 0, pParam->conn_stat.remote_bda);
            break;
        case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
            printf("BT remote features=0x%lx tg=0x%x\n", (unsigned long)pParam->rmt_feats.feat_mask,
                   (unsigned)pParam->rmt_feats.tg_feat_flag);
            break;
        case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
            PeerEventBits = pParam->get_rn_caps_rsp.evt_set.bits;
            Post(kMsg_EvtRemoteCaps, 0, NULL);
            break;
        case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
            if (pParam->change_ntf.event_id == ESP_AVRC_RN_VOLUME_CHANGE)
            {
                Post(kMsg_EvtPeerVolume, pParam->change_ntf.event_parameter.volume, NULL);
            }
            break;
        case ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT:
            printf("BT headphones volume now %u/127\n", (unsigned)pParam->set_volume_rsp.volume);
            break;
        default:
            break;
    }
}

static uint8_t LevelToAbsolute(uint8_t Level)
{
    if (Level > kVolumeLevels) Level = kVolumeLevels;
    // Never 0: AirPods treat volume 0 as "muted" and can stay silent after
    // the volume is raised again (until they reconnect). 1/127 is as good as
    // silent anyway.
    const uint8_t Absolute = (uint8_t)((Level * 127u + kVolumeLevels / 2) / kVolumeLevels);
    return Absolute > 0 ? Absolute : 1;
}

static void SendHeadphoneVolume(void)
{
    if (!RemoteVolume || GetLink() != kBtLink_Connected) return;
    // Turning the wheel produces a burst of steps. Every command shares the
    // radio with the music, so send at most a few per second: the latest
    // level goes out from Periodic once the gap has passed.
    if (WantedLevel == SentLevel) return;
    if (xTaskGetTickCount() - LastVolumeSend < pdMS_TO_TICKS(kVolumeGap_ms)) return;
    LastVolumeSend = xTaskGetTickCount();
    SentLevel = WantedLevel;
    const uint8_t Absolute = LevelToAbsolute(WantedLevel);
    printf("BT setting headphones volume %u/127 (level %u)\n", (unsigned)Absolute, (unsigned)WantedLevel);
    esp_avrc_ct_send_set_absolute_volume_cmd(kTl_SetVolume, Absolute);
}

static void AvrcTgCallback(esp_avrc_tg_cb_event_t Event, esp_avrc_tg_cb_param_t *pParam)
{
    if (Event != ESP_AVRC_TG_PASSTHROUGH_CMD_EVT)
    {
        printf("BT remote event %d from headphones\n", (int)Event);
        return;
    }
    printf("BT headphones button 0x%02X %s\n", (unsigned)pParam->psth_cmd.key_code,
           pParam->psth_cmd.key_state == ESP_AVRC_PT_CMD_STATE_PRESSED ? "pressed" : "released");
    if (RemoteHandler == NULL) return;
    if (pParam->psth_cmd.key_state != ESP_AVRC_PT_CMD_STATE_PRESSED) return;

    switch (pParam->psth_cmd.key_code)
    {
        case ESP_AVRC_PT_CMD_PLAY:     RemoteHandler(kBtRemote_Play); break;
        case ESP_AVRC_PT_CMD_PAUSE:    RemoteHandler(kBtRemote_Pause); break;
        case ESP_AVRC_PT_CMD_STOP:     RemoteHandler(kBtRemote_Pause); break;
        case ESP_AVRC_PT_CMD_FORWARD:  RemoteHandler(kBtRemote_Next); break;
        case ESP_AVRC_PT_CMD_BACKWARD: RemoteHandler(kBtRemote_Previous); break;
        default: break;
    }
}

// ---------------------------------------------------------------------------
// Stack bring-up / tear-down (manager task only)
// ---------------------------------------------------------------------------
static esp_err_t StackUp(void)
{
    esp_err_t Err;

    esp_bt_controller_config_t Config = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    if ((Err = esp_bt_controller_init(&Config)) != ESP_OK) goto Fail0;
    if ((Err = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT)) != ESP_OK) goto Fail1;
    // Allow up to +9 dBm (default ceiling +3). Power control only goes that
    // high when the link needs it, which helps a stream through a hand or a
    // pocket at the cost of a little battery while it's needed.
    esp_bredr_tx_power_set(ESP_PWR_LVL_N0, ESP_PWR_LVL_P9);
    if ((Err = esp_bluedroid_init()) != ESP_OK) goto Fail2;
    if ((Err = esp_bluedroid_enable()) != ESP_OK) goto Fail3;

    esp_bt_gap_register_callback(GapCallback);

    // AVRCP must be initialised before A2DP.
    esp_avrc_ct_register_callback(AvrcCtCallback);
    esp_avrc_ct_init();
    esp_avrc_tg_register_callback(AvrcTgCallback);
    esp_avrc_tg_init();
    esp_avrc_psth_bit_mask_t PassThrough = {0};
    // Accept every passthrough command the stack can handle (play, pause,
    // next, previous, ...); unhandled ones are simply ignored in our callback.
    esp_avrc_tg_get_psth_cmd_filter(ESP_AVRC_PSTH_FILTER_ALLOWED_CMD, &PassThrough);
    esp_avrc_tg_set_psth_cmd_filter(ESP_AVRC_PSTH_FILTER_SUPPORTED_CMD, &PassThrough);

    esp_a2d_register_callback(A2dpCallback);
    esp_a2d_source_register_data_callback(A2dpDataCallback);
    if ((Err = esp_a2d_source_init()) != ESP_OK) goto Fail4;

    // "Just works" pairing: the Chromatic has no way to show or type a code.
    esp_bt_io_cap_t IoCap = ESP_BT_IO_CAP_NONE;
    esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &IoCap, sizeof(IoCap));
    esp_bt_pin_code_t Pin = {0};
    esp_bt_gap_set_pin(ESP_BT_PIN_TYPE_VARIABLE, 0, Pin);

    // Say what we are: a portable music player with an audio source. Without
    // this we're "unclassified", and some car stereos and receivers only take
    // music from devices that say they're audio.
    esp_bt_cod_t Cod = {0};
    Cod.major = ESP_BT_COD_MAJOR_DEV_AV;
    Cod.minor = 0x07;               // portable audio (the 6 bits above the format type)
    Cod.service = ESP_BT_COD_SRVC_AUDIO | ESP_BT_COD_SRVC_CAPTURING;
    if (esp_bt_gap_set_cod(Cod, ESP_BT_SET_COD_ALL) != ESP_OK) printf("BT device class not set\n");
    esp_bt_gap_set_device_name("Chromatic");

    // Connectable but invisible: headphones that already know us (paired)
    // can connect on their own, which AirPods do when taken out of the case
    // if the Chromatic was the last device they used. Unpaired devices can't
    // see us. We call the headphones ourselves only when we were the last
    // device they used (Bluetooth just turned on, or they went out of range),
    // or when you press CONNECT.
    UpdateScanMode(false);
    return ESP_OK;

Fail4:
    esp_avrc_tg_deinit();
    esp_avrc_ct_deinit();
    esp_bluedroid_disable();
Fail3:
    esp_bluedroid_deinit();
Fail2:
    esp_bt_controller_disable();
Fail1:
    esp_bt_controller_deinit();
Fail0:
    ESP_LOGE(TAG, "bring-up failed: %s", esp_err_to_name(Err));
    return Err;
}

static void StackDown(void)
{
    // AVRCP must be shut down before A2DP, and its events must be through
    // before A2DP frees its state (see DoDisable): give each step time.
    esp_avrc_tg_deinit();
    esp_avrc_ct_deinit();
    vTaskDelay(pdMS_TO_TICKS(500));
    RemoteLinkUp = false;
    esp_a2d_source_deinit();
    vTaskDelay(pdMS_TO_TICKS(500));     // let the deinit requests drain
    esp_bluedroid_disable();
    esp_bluedroid_deinit();
    esp_bt_controller_disable();
    esp_bt_controller_deinit();
}

// ---------------------------------------------------------------------------
// Manager task
// ---------------------------------------------------------------------------
static void StartConnect(const uint8_t *pAddr)
{
    if (GetPower() != kBtPower_On) return;      // never while starting or stopping
    printf("BT connecting to %02X:%02X:%02X (%s)\n", pAddr[3], pAddr[4], pAddr[5],
           PendingPairIndex >= 0 ? "pairing" : AutoConnecting ? "auto" : "manual");
    memcpy(PeerAddr, pAddr, sizeof(esp_bd_addr_t));
    ConnectStartedAt = xTaskGetTickCount();
    SetLink(kBtLink_Connecting);
    LastActivity = xTaskGetTickCount();
    if (esp_a2d_source_connect(PeerAddr) != ESP_OK)
    {
        SetLink(kBtLink_Idle);
        SetMessage("Connect failed");
    }
}

static void EndPairing(void)
{
    PendingPairIndex = -1;
    PairAuthed = false;
    PairRetryDue = false;
    PairAttemptsLeft = 0;
}

// Keys from an earlier pairing are there (also one that never got as far as
// the music link, so the device isn't in our list).
static bool IsBonded(const uint8_t *pAddr)
{
    static esp_bd_addr_t Bonds[16];
    int Count = esp_bt_gap_get_bond_device_num();
    if (Count <= 0) return false;
    if (Count > 16) Count = 16;
    if (esp_bt_gap_get_bond_device_list(&Count, Bonds) != ESP_OK) return false;
    for (int k = 0; k < Count; ++k)
    {
        if (memcmp(Bonds[k], pAddr, sizeof(esp_bd_addr_t)) == 0) return true;
    }
    return false;
}

static bool IsPendingPair(const uint8_t *pAddr)
{
    bool Same = false;
    portENTER_CRITICAL(&StateLock);
    if (PendingPairIndex >= 0 && PendingPairIndex < Status.NumFound)
    {
        Same = memcmp(Found[PendingPairIndex].Addr, pAddr, sizeof(esp_bd_addr_t)) == 0;
    }
    portEXIT_CRITICAL(&StateLock);
    return Same;
}

// A device made keys with us: the one being paired, or (PAIR NEW open) one
// that chose us from its own list.
static void OnPaired(const uint8_t *pAddr)
{
    if (IsPendingPair(pAddr))
    {
        PairAuthed = true;
        return;
    }
    if (!PairWindowOpen || PendingPairIndex >= 0 || FindSaved(pAddr) >= 0) return;
    portENTER_CRITICAL(&StateLock);
    int Slot = -1;
    for (int k = 0; k < Status.NumFound; ++k)
    {
        if (memcmp(Found[k].Addr, pAddr, sizeof(esp_bd_addr_t)) == 0) Slot = k;
    }
    if (Slot < 0)
    {
        Slot = Status.NumFound < kBtAudio_MaxFound ? Status.NumFound++ : kBtAudio_MaxFound - 1;
        memcpy(Found[Slot].Addr, pAddr, sizeof(esp_bd_addr_t));
        Found[Slot].Name[0] = '\0';
        if (memcmp(LastPaired.Addr, pAddr, sizeof(esp_bd_addr_t)) == 0)
        {
            memcpy(Found[Slot].Name, LastPaired.Name, sizeof(Found[Slot].Name));
        }
    }
    const bool Unnamed = Found[Slot].Name[0] == '\0';
    Touch();
    portEXIT_CRITICAL(&StateLock);
    if (Unnamed)
    {
        char Name[kBtAudio_NameLength];
        FormatAddrName(Name, pAddr);
        portENTER_CRITICAL(&StateLock);
        memcpy(Found[Slot].Name, Name, sizeof(Name));
        portEXIT_CRITICAL(&StateLock);
    }
    printf("BT paired from the other side\n");
    if (GetLink() == kBtLink_Scanning)
    {
        esp_bt_gap_cancel_discovery();
        SetLink(kBtLink_Idle);
    }
    // It normally opens the music link itself; if not, we call it.
    PendingPairIndex = Slot;
    PairAuthed = true;
    PairAttemptsLeft = kPairAttempts;
    PairRetryDue = true;
    PairRetryAt = xTaskGetTickCount() + pdMS_TO_TICKS(kPairRetry_ms);
    PairWindowOpen = false;
    UpdateScanMode(true);
    SetMessage("Paired, connecting");
}

static void DoEnable(void)
{
    if (GetPower() != kBtPower_Off) return;
    SetPower(kBtPower_Starting);
    if (!SleepInhibited)
    {
        PwrMgr_InhibitSleep();
        SleepInhibited = true;
    }
    if (StackUp() != ESP_OK)
    {
        PwrMgr_AllowSleep();
        SleepInhibited = false;
        SetPower(kBtPower_Off);
        SetMessage("Bluetooth error");
        return;
    }
    SetPower(kBtPower_On);
    SetLink(kBtLink_Idle);
    SetMessage(HasSaved() ? "Waiting for headphones" : "");
    Stream = kStream_Stopped;
    LastActivity = xTaskGetTickCount();
    // Reach out to the headphones only if we were the last device they used;
    // otherwise just wait for them to come to us (see the scan mode).
    LocalDisconnect = false;
    AutoConnecting = false;
    ReconnectNext = 0;
    ConnectAfterDisconnect = false;
    if (HasSaved() && Aggressive)
    {
        ReconnectsLeft = kAggressiveAttempts; ReconnectNext = 0;
        ReconnectGap_ms = kAggressiveInterval_ms;
    }
    else
    {
        ReconnectsLeft = (HasSaved() && WasLastDevice) ? kReconnectAttempts : 0;
        ReconnectGap_ms = kReconnectInterval_ms;
    }
    // Give the freshly started stack a moment before the first call: an
    // immediate attempt failed within 50 ms every time.
    NextReconnect = xTaskGetTickCount() + pdMS_TO_TICKS(1500);
    LeavePending = false;
    LinkLostSeen = false;
}

static void DoDisable(const char *pReason)
{
    if (GetPower() != kBtPower_On) return;
    SetPower(kBtPower_Stopping);

    // First, let nothing new in: the headphones reconnect by themselves the
    // moment the link drops, and an automatic call could start too. A link
    // that opens while the stack is going down crashes it (SBC encoder set up
    // on a half-closed A2DP: divide by zero).
    esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
    ReconnectsLeft = 0;
    AutoConnecting = false;

    // Headphones that just left on their side and weren't merely out of
    // range: we're no longer their last device.
    if (LeavePending && !LinkLostSeen) SetLastDevice(false);
    LeavePending = false;

    const BtLink_t Link = GetLink();
    if (Link == kBtLink_Scanning) esp_bt_gap_cancel_discovery();
    const bool Disconnecting = Link == kBtLink_Connected || Link == kBtLink_Connecting;
    if (Disconnecting)
    {
        // Turning Bluetooth off keeps "last device" as it is.
        LocalDisconnect = true;
        esp_a2d_source_disconnect(PeerAddr);
    }
    // Wait for A2DP and the remote control (AVRCP) to close. The remote
    // control's close event goes through the A2DP code's state: if it comes
    // after A2DP is shut down, that state is already freed and the chip
    // crashes (btc_a2dp_cb_handler, LoadProhibited at 0xc).
    const TickType_t Start = xTaskGetTickCount();
    while (((Disconnecting && GetLink() != kBtLink_Idle) || RemoteLinkUp) &&
           xTaskGetTickCount() - Start < pdMS_TO_TICKS(kDisconnectWait_ms))
    {
        Msg_t Msg;
        if (xQueueReceive(Queue, &Msg, pdMS_TO_TICKS(50)) != pdTRUE) continue;
        if (Msg.Type == kMsg_EvtDisconnected) SetLink(kBtLink_Idle);
        else if (Msg.Type == kMsg_EvtRemoteControl) RemoteLinkUp = Msg.Index != 0;
    }
    printf("BT off: a2dp %s, remote control %s\n", GetLink() == kBtLink_Idle ? "closed" : "STILL OPEN",
           RemoteLinkUp ? "STILL OPEN" : "closed");

    StackDown();

    portENTER_CRITICAL(&StateLock);
    Status.Link = kBtLink_Idle;
    Status.Streaming = false;
    Status.NumFound = 0;
    Touch();
    portEXIT_CRITICAL(&StateLock);
    Stream = kStream_Stopped;
    EndPairing();
    PairWindowOpen = false;

    if (SleepInhibited)
    {
        PwrMgr_AllowSleep();
        SleepInhibited = false;
    }
    SetPower(kBtPower_Off);
    SetMessage(pReason != NULL ? pReason : "");
}

static void HandleMessage(const Msg_t *pMsg)
{
    const BtPower_t Power = GetPower();
    if (pMsg->Type == kMsg_Enable) { DoEnable(); return; }
    if (pMsg->Type == kMsg_Disable) { DoDisable(NULL); return; }
    if (pMsg->Type == kMsg_ForgetAt && Power == kBtPower_Off)
    {
        if (pMsg->Index < Status.NumSaved)
        {
            if (pMsg->Index == 0) SetLastDevice(false);
            RemoveSaved(pMsg->Index);
            SetMessage("Device forgotten");
        }
        return;
    }
    if (pMsg->Type == kMsg_ConnectSavedAt && Power == kBtPower_Off)
    {
        // Bluetooth off: make it the current one, turn on and call it.
        if (pMsg->Index >= Status.NumSaved) return;
        MoveToFront(pMsg->Index);
        SetLastDevice(false);
        DoEnable();
        if (GetPower() == kBtPower_On)
        {
            ReconnectsLeft = kReconnectAttempts;
            ReconnectGap_ms = kReconnectInterval_ms;
            ReconnectNext = 0;
        }
        return;
    }
    if (pMsg->Type == kMsg_Forget && Power == kBtPower_Off)
    {
        // The stack is down, so only our record can be cleared. The old
        // pairing keys stay in the stack's storage but are never used again,
        // and pairing the same headphones later simply replaces them.
        ClearSaved();
        SetMessage("Headphones forgotten");
        return;
    }
    if (Power != kBtPower_On) return;

    switch (pMsg->Type)
    {
        case kMsg_Scan:
            if (GetLink() == kBtLink_Connected || GetLink() == kBtLink_Connecting)
            {
                LocalDisconnect = true;
                SetLastDevice(false);
                esp_a2d_source_disconnect(PeerAddr);
            }
            ReconnectsLeft = 0;
            ConnectAfterDisconnect = false;
            EndPairing();
            portENTER_CRITICAL(&StateLock);
            Status.NumFound = 0;
            Touch();
            portEXIT_CRITICAL(&StateLock);
            PairWindowOpen = true;
            PairWindowEnd = xTaskGetTickCount() + pdMS_TO_TICKS(kPairWindow_ms);
            if (esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, kScanDuration_units, 0) == ESP_OK)
            {
                SetLink(kBtLink_Scanning);
                SetMessage("");
                UpdateScanMode(false);
            }
            else
            {
                PairWindowOpen = false;
                SetMessage("Scan failed");
            }
            LastActivity = xTaskGetTickCount();
            break;

        case kMsg_EvtScanDone:
            if (GetLink() == kBtLink_Scanning) SetLink(kBtLink_Idle);
            if (PendingPairIndex < 0) UpdateScanMode(false);
            break;

        case kMsg_Pair:
        {
            esp_bd_addr_t Addr = {0};
            bool Valid;
            portENTER_CRITICAL(&StateLock);
            Valid = pMsg->Index < Status.NumFound;
            if (Valid) memcpy(Addr, Found[pMsg->Index].Addr, sizeof(Addr));
            portEXIT_CRITICAL(&StateLock);
            if (!Valid) break;
            if (GetLink() == kBtLink_Scanning) esp_bt_gap_cancel_discovery();
            EndPairing();
            PairWindowOpen = false;
            UpdateScanMode(true);
            PendingPairIndex = pMsg->Index;
            PairAttemptsLeft = kPairAttempts - 1;
            ReconnectsLeft = 0;
            AutoConnecting = false;
            StartConnect(Addr);
            break;
        }

        case kMsg_ConnectSaved:
            if (HasSaved() && GetLink() == kBtLink_Idle)
            {
                EndPairing();
                PairWindowOpen = false;
                ReconnectsLeft = 0;
                AutoConnecting = false;
                StartConnect(SavedAddr);
            }
            break;

        case kMsg_ConnectSavedAt:
        {
            const uint8_t Index = pMsg->Index;
            if (Index >= Status.NumSaved) break;
            EndPairing();
            PairWindowOpen = false;
            MoveToFront(Index);
            SetLastDevice(false);       // "last device" was about the previous current one
            ReconnectsLeft = 0;
            AutoConnecting = false;
            const BtLink_t Link = GetLink();
            if (Link == kBtLink_Connected || Link == kBtLink_Connecting)
            {
                if (memcmp(PeerAddr, SavedAddr, sizeof(esp_bd_addr_t)) == 0 && Link == kBtLink_Connected) break;
                LocalDisconnect = true;
                ConnectAfterDisconnect = true;
                esp_a2d_source_disconnect(PeerAddr);
            }
            else
            {
                if (Link == kBtLink_Scanning) esp_bt_gap_cancel_discovery();
                StartConnect(SavedAddr);
            }
            break;
        }

        case kMsg_ForgetAt:
        {
            const uint8_t Index = pMsg->Index;
            if (Index >= Status.NumSaved) break;
            esp_bd_addr_t Addr;
            portENTER_CRITICAL(&StateLock);
            memcpy(Addr, SavedList[Index].Addr, sizeof(Addr));
            portEXIT_CRITICAL(&StateLock);
            const BtLink_t Link = GetLink();
            if ((Link == kBtLink_Connected || Link == kBtLink_Connecting) &&
                memcmp(PeerAddr, Addr, sizeof(esp_bd_addr_t)) == 0)
            {
                ReconnectsLeft = 0;
                LocalDisconnect = true;
                esp_a2d_source_disconnect(PeerAddr);
            }
            if (Index == 0) SetLastDevice(false);
            esp_bt_gap_remove_bond_device(Addr);
            RemoveSaved(Index);
            UpdateScanMode(false);
            SetMessage("Device forgotten");
            break;
        }

        case kMsg_Disconnect:
            ReconnectsLeft = 0;
            EndPairing();
            if (GetLink() == kBtLink_Connected || GetLink() == kBtLink_Connecting)
            {
                // The user let them go: don't grab them next time.
                LocalDisconnect = true;
                SetLastDevice(false);
                esp_a2d_source_disconnect(PeerAddr);
            }
            break;

        case kMsg_Forget:
            ReconnectsLeft = 0;
            SetLastDevice(false);
            if (GetLink() == kBtLink_Connected || GetLink() == kBtLink_Connecting)
            {
                LocalDisconnect = true;
                esp_a2d_source_disconnect(PeerAddr);
            }
            if (HasSaved()) esp_bt_gap_remove_bond_device(SavedAddr);
            ClearSaved();
            UpdateScanMode(false);
            SetMessage("Headphones forgotten");
            break;

        case kMsg_EvtConnected:
            // Only our saved headphones (or ones being paired right now) may
            // connect. Anything else that finds us gets dropped.
            const int SavedIndex = FindSaved(pMsg->Addr);
            if (SavedIndex < 0 && PairWindowOpen && IsBonded(pMsg->Addr)) OnPaired(pMsg->Addr);
            const bool IsPending = IsPendingPair(pMsg->Addr);
            // (Saved headphones don't get to interrupt a search or a pairing.)
            if (!IsPending && (SavedIndex < 0 || PendingPairIndex >= 0 || GetLink() == kBtLink_Scanning))
            {
                printf("BT turned away %02X:%02X:%02X\n", pMsg->Addr[3], pMsg->Addr[4], pMsg->Addr[5]);
                esp_bd_addr_t Stranger;
                memcpy(Stranger, pMsg->Addr, sizeof(Stranger));
                esp_a2d_source_disconnect(Stranger);
                break;
            }
            memcpy(PeerAddr, pMsg->Addr, sizeof(esp_bd_addr_t));
            if (SavedIndex > 0) MoveToFront(SavedIndex);   // the one in use is the current one
            ConnectAfterDisconnect = false;
            SetLink(kBtLink_Connected);
            Stream = kStream_Stopped;
            ConnectedAt = xTaskGetTickCount();
            ReconnectsLeft = 0;
            AutoConnecting = false;
            LocalDisconnect = false;
            LeavePending = false;
            LinkLostSeen = false;
            SetLastDevice(true);
            LastActivity = xTaskGetTickCount();
            PairWindowOpen = false;
            if (IsPending)
            {
                char Name[kBtAudio_NameLength];
                portENTER_CRITICAL(&StateLock);
                snprintf(Name, sizeof(Name), "%s", Found[PendingPairIndex].Name);
                portEXIT_CRITICAL(&StateLock);
                StoreSaved(PeerAddr, Name);
                EndPairing();
            }
            UpdateScanMode(false);
            SetMessage("Connected");
            break;

        case kMsg_EvtDisconnected:
        {
            const BtLink_t Previous = GetLink();
            // A leftover disconnect from some other device (e.g. one we just
            // turned away) must not cancel the connection we're making.
            if ((Previous == kBtLink_Connecting || Previous == kBtLink_Connected) &&
                memcmp(pMsg->Addr, PeerAddr, sizeof(esp_bd_addr_t)) != 0)
            {
                printf("BT ignoring disconnect from another device\n");
                break;
            }
            // (During a search this is a device we turned away or just left.)
            if (Previous != kBtLink_Scanning) SetLink(kBtLink_Idle);
            if (PendingPairIndex < 0) UpdateScanMode(false);    // reachable again
            Stream = kStream_Stopped;
            RemoteVolume = false;
            portENTER_CRITICAL(&StateLock);
            Status.Streaming = false;
            Touch();
            portEXIT_CRITICAL(&StateLock);
            if (Previous == kBtLink_Connecting)
            {
                printf("BT connect failed after %u ms\n",
                       (unsigned)((xTaskGetTickCount() - ConnectStartedAt) * portTICK_PERIOD_MS));
                if (PendingPairIndex >= 0 && !PairAuthed) PairAuthed = IsBonded(PeerAddr);
                if (PendingPairIndex >= 0 && PairAuthed && PairAttemptsLeft > 0)
                {
                    // Paired, but no music link yet: answer if it calls, and
                    // call again in a moment.
                    --PairAttemptsLeft;
                    PairRetryDue = true;
                    PairRetryAt = xTaskGetTickCount() + pdMS_TO_TICKS(kPairRetry_ms);
                    UpdateScanMode(true);
                    SetMessage("Paired, connecting");
                }
                else if (PendingPairIndex >= 0)
                {
                    SetMessage(PairAuthed ? "Paired, but no music link" : "Could not pair");
                    EndPairing();
                    UpdateScanMode(false);
                }
                else SetMessage(AutoConnecting ? "Waiting for headphones" : "Headphones not found");
            }
            else if (Previous == kBtLink_Connected)
            {
                if (LocalDisconnect)
                {
                    SetMessage("Disconnected");
                }
                else
                {
                    // They went on their side. Either they chose to (another
                    // device took them, the case closed) or they went out of
                    // range. The link-down reason tells which, and it can
                    // arrive just before or just after this, so decide a
                    // moment later (see Periodic).
                    LeavePending = true;
                    LeftAt = xTaskGetTickCount();
                    SetMessage("Headphones left");
                }
            }
            LocalDisconnect = false;
            AutoConnecting = false;
            NextReconnect = xTaskGetTickCount() + pdMS_TO_TICKS(kReconnectInterval_ms);
            LastActivity = xTaskGetTickCount();
            if (ConnectAfterDisconnect && HasSaved())
            {
                // Switching devices: now call the new current one.
                ConnectAfterDisconnect = false;
                StartConnect(SavedAddr);
            }
            break;
        }

        case kMsg_SetAggressive:
            if (Aggressive && HasSaved() && GetLink() == kBtLink_Idle)
            {
                // Switched on while not connected: go get them now.
                ReconnectsLeft = kAggressiveAttempts; ReconnectNext = 0;
                ReconnectGap_ms = kAggressiveInterval_ms;
                NextReconnect = xTaskGetTickCount();
            }
            break;

        case kMsg_SetVolume:
            WantedLevel = pMsg->Index;
            SendHeadphoneVolume();
            break;

        case kMsg_EvtRemoteControl:
            RemoteLinkUp = pMsg->Index != 0;
            if (pMsg->Index)
            {
                // Ask what the headphones can report; volume support decides
                // whether they or we control the volume.
                esp_avrc_ct_send_get_rn_capabilities_cmd(kTl_GetCaps);
            }
            else
            {
                RemoteVolume = false;
            }
            break;

        case kMsg_EvtRemoteCaps:
        {
            esp_avrc_rn_evt_cap_mask_t Caps = { .bits = PeerEventBits };
            const bool Volume = esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &Caps,
                                                                   ESP_AVRC_RN_VOLUME_CHANGE);
            printf("BT headphones %s remote volume (events=0x%04x)\n", Volume ? "support" : "don't support",
                   (unsigned)PeerEventBits);
            if (Volume)
            {
                esp_avrc_ct_send_register_notification_cmd(kTl_VolumeNotify, ESP_AVRC_RN_VOLUME_CHANGE, 0);
                RemoteVolume = true;
                SentLevel = -1;     // new connection: always send
                SendHeadphoneVolume();
            }
            break;
        }

        case kMsg_EvtPaired:
            OnPaired(pMsg->Addr);
            break;

        case kMsg_EvtPeerVolume:
            printf("BT headphones report volume %u/127\n", (unsigned)pMsg->Index);
            // Notifications are one-shot: ask for the next change too.
            if (RemoteVolume)
                esp_avrc_ct_send_register_notification_cmd(kTl_VolumeNotify, ESP_AVRC_RN_VOLUME_CHANGE, 0);
            break;

        case kMsg_EvtLinkLost:
            if (FindSaved(pMsg->Addr) >= 0)
            {
                LinkLostSeen = true;
                LinkLostAt = xTaskGetTickCount();
            }
            break;

        case kMsg_EvtSourceReady:
            printf("BT source ready (stream=%d)\n", Stream);
            if (Stream == kStream_Starting && GetLink() == kBtLink_Connected)
            {
                esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
            }
            break;

        default:
            break;
    }
}

static void Periodic(void)
{
    if (GetPower() != kBtPower_On) return;

    const TickType_t Now = xTaskGetTickCount();
    const BtLink_t Link = GetLink();
    const bool Demand = DemandFn != NULL && DemandFn();
    if (Demand) LastDemand = Now;

    portENTER_CRITICAL(&StateLock);
    const bool Streaming = Status.Streaming;
    portEXIT_CRITICAL(&StateLock);

    // Keep the A2DP stream running only while there is something to hear.
    if (Link == kBtLink_Connected)
    {
        switch (Stream)
        {
            case kStream_Stopped:
                if (Demand && Now - ConnectedAt >= pdMS_TO_TICKS(kStreamSettle_ms))
                {
                    Stream = kStream_Starting;
                    StreamStateSince = Now;
                    printf("BT starting stream (free=%u largest=%u)\n",
                           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
                    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
                }
                break;
            case kStream_Starting:
                if (Streaming)
                {
                    Stream = kStream_Started;
                    LastPull = Now;
                }
                else if (Now - StreamStateSince > pdMS_TO_TICKS(kStreamStartTimeout_ms))
                {
                    printf("BT stream start timed out, retrying\n");
                    Stream = kStream_Stopped;    // retry on the next tick
                }
                break;
            case kStream_Started:
                if (!Streaming) Stream = kStream_Stopped;
                else if (!Demand && Now - LastDemand > pdMS_TO_TICKS(kSuspendAfterIdle_ms))
                {
                    Stream = kStream_Suspending;
                    StreamStateSince = Now;
                    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
                }
                // Running, but it takes no sound (it normally does every few
                // ms): silence until it is started again.
                else if (Demand && (int32_t)(Now - LastPull) > (int32_t)pdMS_TO_TICKS(kNoPull_ms))
                {
                    printf("BT stream stuck, restarting it (free=%u largest=%u)\n",
                           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
                    Stream = kStream_Suspending;
                    StreamStateSince = Now;
                    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
                }
                break;
            case kStream_Suspending:
                if (!Streaming || Now - StreamStateSince > pdMS_TO_TICKS(kStreamStartTimeout_ms))
                    Stream = kStream_Stopped;
                break;
        }
    }

    // Send the latest volume once the rate limit allows (see SendHeadphoneVolume).
    if (Link == kBtLink_Connected) SendHeadphoneVolume();

    // Signal strength to the log while music streams.
    if (Link == kBtLink_Connected && Stream == kStream_Started &&
        Now - LastSignalCheck > pdMS_TO_TICKS(kSignalCheck_ms))
    {
        LastSignalCheck = Now;
        esp_bt_gap_read_rssi_delta(PeerAddr);
    }

    // Settle why the headphones went.
    if (LeavePending && Now - LeftAt > pdMS_TO_TICKS(kLeaveDecision_ms))
    {
        LeavePending = false;
        const bool OutOfRange = LinkLostSeen &&
            (TickType_t)(LinkLostAt > LeftAt ? LinkLostAt - LeftAt : LeftAt - LinkLostAt) <
                pdMS_TO_TICKS(kLeaveDecision_ms + 1000);
        LinkLostSeen = false;
        if (OutOfRange)
        {
            // Still ours: call them back for a while.
            printf("BT headphones out of range, will keep calling them\n");
            SetLastDevice(true);
            ReconnectsLeft = kLinkLossAttempts; ReconnectNext = 0;
            ReconnectGap_ms = kLinkLossInterval_ms;
            NextReconnect = Now + pdMS_TO_TICKS(3000);
            SetMessage("Out of range");
        }
        else
        {
            printf("BT headphones left (another device or the case)\n");
            SetLastDevice(false);
            ReconnectsLeft = 0;
            if (Aggressive && HasSaved())
            {
                // Bluetooth is on here, so they're wanted here: take them back.
                printf("BT aggressive: taking them back\n");
                ReconnectsLeft = kAggressiveAttempts; ReconnectNext = 0;
                ReconnectGap_ms = kAggressiveInterval_ms;
                NextReconnect = Now + pdMS_TO_TICKS(kTakeBackDelay_ms);
                SetMessage("Reconnecting");
            }
        }
    }

    // Paired but not connected yet: call again.
    if (PairRetryDue && Link == kBtLink_Idle && (int32_t)(Now - PairRetryAt) >= 0)
    {
        esp_bd_addr_t Addr = {0};
        bool Valid;
        portENTER_CRITICAL(&StateLock);
        Valid = PendingPairIndex >= 0 && PendingPairIndex < Status.NumFound;
        if (Valid) memcpy(Addr, Found[PendingPairIndex].Addr, sizeof(Addr));
        portEXIT_CRITICAL(&StateLock);
        PairRetryDue = false;
        if (Valid) StartConnect(Addr);
        return;
    }
    if (PairWindowOpen && (int32_t)(Now - PairWindowEnd) >= 0)
    {
        PairWindowOpen = false;
        if (PendingPairIndex < 0) UpdateScanMode(false);
    }

    // Auto-reconnect to the saved headphones for a little while after
    // Bluetooth is turned on or the link drops.
    if (GetPower() == kBtPower_On && Link == kBtLink_Idle && ReconnectsLeft > 0 && HasSaved() &&
        (int32_t)(Now - NextReconnect) >= 0)
    {
        --ReconnectsLeft;
        NextReconnect = Now + pdMS_TO_TICKS(ReconnectGap_ms);
        AutoConnecting = true;
        ConnectNextSaved();
    }

    // Idle auto-off. Connected headphones are kept much longer than an empty
    // radio, so a pause in the music doesn't hand them to your phone.
    if (Demand || Link == kBtLink_Scanning || Link == kBtLink_Connecting || ReconnectsLeft > 0 || LeavePending)
    {
        LastActivity = Now;
    }
    const bool Connected = Link == kBtLink_Connected;
    if (Now - LastActivity > pdMS_TO_TICKS(Connected ? kConnectedIdleOff_ms : kAutoOff_ms))
    {
        DoDisable(Connected ? "Bluetooth off: nothing played" : "Bluetooth off: not in use");
    }
}

static void ManagerTask(void *pArg)
{
    (void)pArg;
    for (;;)
    {
        Msg_t Msg;
        if (xQueueReceive(Queue, &Msg, pdMS_TO_TICKS(kTick_ms)) == pdTRUE)
        {
            HandleMessage(&Msg);
        }
        Periodic();
    }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
esp_err_t BtAudio_Init(BtPcmSource_t Source, BtDemandFn_t Demand, BtRemoteHandler_t Handler)
{
    if (Queue != NULL) return ESP_ERR_INVALID_STATE;
    if (!ControllerMemReleased)
    {
        // We only use Classic Bluetooth. Hand the RAM reserved for the BLE
        // half of the controller back to the heap right away, at boot, so the
        // rest of the firmware keeps as much memory as possible.
        (void)esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
        ControllerMemReleased = true;
    }
    PcmSource = Source;
    DemandFn = Demand;
    RemoteHandler = Handler;
    LoadSaved();
    Queue = xQueueCreate(kQueueDepth, sizeof(Msg_t));
    if (Queue == NULL) return ESP_ERR_NO_MEM;
    if (xTaskCreate(ManagerTask, "bt_audio", kTaskStack, NULL, kTaskPriority, NULL) != pdPASS)
    {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void BtAudio_SetEnabled(bool Enabled) { Post(Enabled ? kMsg_Enable : kMsg_Disable, 0, NULL); }
void BtAudio_StartScan(void)          { Post(kMsg_Scan, 0, NULL); }
void BtAudio_PairFound(uint8_t Index) { Post(kMsg_Pair, Index, NULL); }
void BtAudio_ConnectSaved(void)       { Post(kMsg_ConnectSaved, 0, NULL); }
void BtAudio_Disconnect(void)         { Post(kMsg_Disconnect, 0, NULL); }
void BtAudio_ForgetSaved(void)        { Post(kMsg_Forget, 0, NULL); }
void BtAudio_ConnectSavedAt(uint8_t Index) { Post(kMsg_ConnectSavedAt, Index, NULL); }
void BtAudio_ForgetSavedAt(uint8_t Index)  { Post(kMsg_ForgetAt, Index, NULL); }

bool BtAudio_GetSavedName(uint8_t Index, char Name[kBtAudio_NameLength])
{
    bool Valid;
    portENTER_CRITICAL(&StateLock);
    Valid = Index < Status.NumSaved;
    if (Valid) snprintf(Name, kBtAudio_NameLength, "%s", SavedList[Index].Name);
    portEXIT_CRITICAL(&StateLock);
    return Valid;
}

void BtAudio_GetStatus(BtAudioStatus_t *pStatus)
{
    if (pStatus == NULL) return;
    portENTER_CRITICAL(&StateLock);
    *pStatus = Status;
    portEXIT_CRITICAL(&StateLock);
}

bool BtAudio_GetFoundName(uint8_t Index, char Name[kBtAudio_NameLength])
{
    bool Valid;
    portENTER_CRITICAL(&StateLock);
    Valid = Index < Status.NumFound;
    if (Valid) snprintf(Name, kBtAudio_NameLength, "%s", Found[Index].Name);
    portEXIT_CRITICAL(&StateLock);
    return Valid;
}

bool BtAudio_IsReady(void)
{
    portENTER_CRITICAL(&StateLock);
    const bool Ready = Status.Power == kBtPower_On && Status.Link == kBtLink_Connected;
    portEXIT_CRITICAL(&StateLock);
    return Ready;
}

// ---------------------------------------------------------------------------
// Console: "bt on|off|scan|pair <n>|connect|disconnect|forget|status"
// ---------------------------------------------------------------------------
static const char *PowerName(BtPower_t P)
{
    static const char *Names[] = {"off", "starting", "on", "stopping"};
    return (unsigned)P < 4 ? Names[P] : "?";
}

static const char *LinkName(BtLink_t L)
{
    static const char *Names[] = {"idle", "scanning", "connecting", "connected"};
    return (unsigned)L < 4 ? Names[L] : "?";
}

static int BtCommand(int argc, char **argv)
{
    const char *pVerb = argc > 1 ? argv[1] : "status";
    if (strcmp(pVerb, "on") == 0) BtAudio_SetEnabled(true);
    else if (strcmp(pVerb, "off") == 0) BtAudio_SetEnabled(false);
    else if (strcmp(pVerb, "scan") == 0) BtAudio_StartScan();
    else if (strcmp(pVerb, "pair") == 0 && argc > 2) BtAudio_PairFound((uint8_t)atoi(argv[2]));
    else if (strcmp(pVerb, "connect") == 0) BtAudio_ConnectSaved();
    else if (strcmp(pVerb, "disconnect") == 0) BtAudio_Disconnect();
    else if (strcmp(pVerb, "forget") == 0 && argc > 2) BtAudio_ForgetSavedAt((uint8_t)atoi(argv[2]));
    else if (strcmp(pVerb, "forget") == 0) BtAudio_ForgetSaved();
    else if (strcmp(pVerb, "use") == 0 && argc > 2) BtAudio_ConnectSavedAt((uint8_t)atoi(argv[2]));
    else if (strcmp(pVerb, "log") == 0 && argc > 2)
    {
        // The Bluetooth stack's own warnings and errors are built in but
        // silenced (the firmware logs nothing by default). They go through
        // the runtime log filter, so they can be switched on here. Only the
        // stack logs this way; everything else is compiled out.
        const bool On = strcmp(argv[2], "on") == 0;
        esp_log_level_set("*", On ? ESP_LOG_WARN : ESP_LOG_NONE);
        printf("BT stack log %s\n", On ? "on (warnings and errors)" : "off");
        return 0;
    }
    else if (strcmp(pVerb, "status") != 0)
    {
        printf("usage: bt on|off|scan|pair <n>|connect|use <n>|disconnect|forget [n]|log on|off|status\n");
        return 1;
    }

    BtAudioStatus_t S;
    BtAudio_GetStatus(&S);
    printf("{\"power\":\"%s\",\"link\":\"%s\",\"streaming\":%s,\"saved\":\"%s\",\"message\":\"%s\",\"found\":[",
           PowerName(S.Power), LinkName(S.Link), S.Streaming ? "true" : "false",
           S.HasSaved ? S.SavedName : "", S.Message);
    for (uint8_t k = 0; k < S.NumFound; ++k)
    {
        char Name[kBtAudio_NameLength];
        if (BtAudio_GetFoundName(k, Name)) printf("%s\"%s\"", k ? "," : "", Name);
    }
    printf("],\"saved_list\":[");
    for (uint8_t k = 0; k < S.NumSaved; ++k)
    {
        char Name[kBtAudio_NameLength];
        if (BtAudio_GetSavedName(k, Name)) printf("%s\"%s\"", k ? "," : "", Name);
    }
    printf("]}\n");
    return 0;
}

void BtAudio_SetAggressive(bool On)
{
    Aggressive = On;
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) == ESP_OK)
    {
        (void)nvs_set_u8(Handle, kNvsKeyAggressive, On ? 1 : 0);
        (void)nvs_commit(Handle);
        nvs_close(Handle);
    }
    Post(kMsg_SetAggressive, 0, NULL);
}

bool BtAudio_GetAggressive(void)
{
    return Aggressive;
}

void BtAudio_SetHeadphoneVolume(uint8_t Level)
{
    if (Level > kVolumeLevels) Level = kVolumeLevels;
    WantedLevel = Level;
    if (RemoteVolume) Post(kMsg_SetVolume, Level, NULL);
}

bool BtAudio_HeadphoneVolumeActive(void)
{
    return RemoteVolume;
}

esp_err_t BtAudio_RegisterConsoleCommand(void)
{
    const esp_console_cmd_t Command = {
        .command = "bt",
        .help = "Bluetooth headphones: on|off|scan|pair <n>|connect|disconnect|forget|status",
        .hint = NULL,
        .func = BtCommand,
        .argtable = NULL,
    };
    return esp_console_cmd_register(&Command);
}
