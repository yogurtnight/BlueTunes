#pragma once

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
enum { kGameCtl_Mute = 1u << 0, kGameCtl_Stop = 1u << 1 };
void FPGA_Tx_SetGameControl(uint16_t Bits);
void FPGA_Tx_WritePaletteStyle(void);
esp_err_t FPGA_Tx_CartRequest(const uint8_t Request[8]);
esp_err_t FPGA_Tx_QueueCartRequest(const uint8_t Request[8]);
esp_err_t FPGA_Tx_CartStreamAck(uint8_t Sequence);
esp_err_t FPGA_Tx_PulseButtons(uint16_t Buttons);
