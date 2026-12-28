#pragma once
// FATFS as library.c uses it; the test provides the folders.
#include <stdint.h>
typedef enum { FR_OK, FR_DISK_ERR, FR_NO_FILE = 4, FR_NO_PATH = 5, FR_NOT_ENOUGH_CORE = 17 } FRESULT;
typedef struct { int Folder, Next; } FF_DIR;
typedef struct { uint64_t fsize; uint16_t fdate, ftime; uint8_t fattrib; char fname[256]; } FILINFO;
#define AM_DIR 0x10
FRESULT f_opendir(FF_DIR *pDir, const char *pPath);
FRESULT f_readdir(FF_DIR *pDir, FILINFO *pInfo);
FRESULT f_closedir(FF_DIR *pDir);
