#pragma once
// A made-up SD card in RAM for the code under test (-include memfs.h): files,
// folders and dates behave as on FAT, and the power can fail at any write.
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char *strdup(const char *);
void *bsearch(const void *, const void *, size_t, size_t, int (*)(const void *, const void *));
char *strtok(char *, const char *);

typedef struct MemFile MemFile;
extern int MemErrno;
extern long MemWritesLeft;          // -1: no limit; at 0 nothing can be changed any more
extern unsigned MemReads;           // bytes read
extern unsigned MemCalls;           // reads from the card: fread gets 128 bytes at a time, one without a buffer
MemFile *MemOpen(const char *pPath, const char *pMode);
int MemClose(MemFile *f);
int MemOpenFd(const char *pPath);
int MemReadFd(int Fd, void *p, size_t Size);
int MemCloseFd(int Fd);
void MemBuffer(MemFile *f, size_t Size);
size_t MemRead(void *p, size_t Size, size_t n, MemFile *f);
size_t MemWrite(const void *p, size_t Size, size_t n, MemFile *f);
int MemSeek(MemFile *f, long At, int Whence);
long MemTell(MemFile *f);
char *MemGets(char *p, int Size, MemFile *f);
int MemPrint(MemFile *f, const char *pFormat, ...);
int MemRename(const char *a, const char *b);
int MemUnlink(const char *p);
int MemMkdir(const char *p, int Mode);
int MemRmdir(const char *p);
int MemOpenFiles(void);
// For the test
void MemReset(void);
void MemPut(const char *pPath, const void *pData, size_t Size, uint32_t Time);
bool MemExists(const char *pPath);
const uint8_t *MemGet(const char *pPath, size_t *pSize);

struct stat { unsigned st_mode; long st_size; };
int MemStat(const char *p, struct stat *s);
#define S_ISDIR(m) ((m) == 1)
#define S_ISREG(m) ((m) == 2)
typedef struct { char Path[400]; int Next; struct dirent { char d_name[256]; } Entry; } DIR;
DIR *opendir(const char *p);
struct dirent *readdir(DIR *d);
int closedir(DIR *d);

typedef enum { FR_OK, FR_DISK_ERR, FR_NO_FILE = 4, FR_NO_PATH = 5, FR_NOT_ENOUGH_CORE = 17 } FRESULT;
typedef struct { char Path[400]; int Next; } FF_DIR;
typedef struct { uint64_t fsize; uint16_t fdate, ftime; uint8_t fattrib; char fname[256]; } FILINFO;
#define AM_DIR 0x10
FRESULT f_opendir(FF_DIR *pDir, const char *pPath);
FRESULT f_readdir(FF_DIR *pDir, FILINFO *pInfo);
FRESULT f_closedir(FF_DIR *pDir);

#ifndef MEMFS_IMPLEMENTATION
#undef errno
#define errno MemErrno
#ifndef SEEK_SET
#define SEEK_SET 0
#endif
#ifndef SEEK_END
#define SEEK_END 2
#endif
#ifndef _IONBF
#define _IONBF 4
#endif
#undef ENOENT
#undef ENOTDIR
#undef EEXIST
#undef ENOSPC
#define ENOENT 2
#define EEXIST 17
#define ENOTDIR 20
#define ENOSPC 28
#define FILE MemFile
#define fopen MemOpen
#define fclose MemClose
#define fread MemRead
#define fwrite MemWrite
#define fseek MemSeek
#define ftell MemTell
#define fgets MemGets
#define fprintf MemPrint
#define rewind(f) MemSeek(f, 0, 0)
#define fflush(f) 0
#define fileno(f) 0
#define fsync(n) 0
#define setvbuf(f, p, m, n) (MemBuffer(f, (m) == _IONBF ? 1 : (n)), 0)
#define O_RDONLY 0
#define open(p, m) MemOpenFd(p)
#define read(f, p, n) MemReadFd(f, p, n)
#define close(f) MemCloseFd(f)
#define ferror(f) 0
#define rename MemRename
#define unlink MemUnlink
#define mkdir MemMkdir
#define rmdir MemRmdir
#define stat(p, s) MemStat(p, s)
#endif
