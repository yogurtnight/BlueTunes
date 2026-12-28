#pragma once

#include <stdbool.h>

#include "esp_err.h"

#include <stdint.h>

typedef enum {
    kFPGA_TxConsts_BufferSize = 1024,    // [bytes]
} FPGA_TxConsts_t;

void FPGA_TxTask(void *arg);
void FPGA_Tx_Resume(void);
void FPGA_Tx_Pause(void);
void FPGA_Tx_SendAll(void);
void FPGA_Tx_WriteBrightness(void);
void FPGA_Tx_SendSysCtl(void);
void FPGA_Tx_PokeButtons(void);
// Audio mod FPGA packet 0x11: bit 0 mutes the game's sound everywhere (music
// from the ESP32 keeps playing), bit 1 pauses the game (and mutes it).
// Packet 0x11 bits. Hold (FPGA 18.40+) keeps the game in reset: nothing runs
// (boot menu, EXIT GAME). On 18.39 bit 1 paused the core instead, which broke
// the picture, so it is only sent to 18.40 or newer.
// [2] (FPGA 18.41+): the next game boots in GAME BOY MODE (the boot ROM
// reads it at $FF50 bit 2; see BootROMs/cgb_boot.asm).
// [4:3] (FPGA 18.42+): the game's sound on the speaker/wired headphones is
// lowered by 6 dB per step (0-3), to the music's level with SOUND CHECK.
enum { kGameCtl_Mute = 1u << 0, kGameCtl_Hold = 1u << 1, kGameCtl_GbMode = 1u << 2,
       kGameCtl_CutShift = 3, kGameCtl_CutMax = 3,
       kGameCtl_SaveShift = 5 };
bool FPGA_Tx_SetGameControl(uint16_t Bits);   // false: not sent (TX task not up yet)
void FPGA_Tx_WritePaletteStyle(void);
esp_err_t FPGA_Tx_CartRequest(const uint8_t Request[8]);
esp_err_t FPGA_Tx_QueueCartRequest(const uint8_t Request[8]);
esp_err_t FPGA_Tx_CartStreamAck(uint8_t Sequence);
esp_err_t FPGA_Tx_PulseButtons(uint16_t Buttons);
