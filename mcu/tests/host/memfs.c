#define MEMFS_IMPLEMENTATION
#include "memfs.h"
#include <assert.h>
#include <stdarg.h>
#include <strings.h>

typedef struct { bool Used, Folder; char Path[400]; uint8_t *p; size_t Size; uint32_t Time; } Node_t;
static Node_t *Nodes;
static int NumNodes;
static int Open;
int MemErrno;
long MemWritesLeft = -1;
unsigned MemReads, MemCalls;
struct MemFile { int Node; size_t At, Buffer; bool Write, Append; };
enum { kENOENT = 2, kEEXIST = 17, kENOTDIR = 20, kENOSPC = 28 };

static int Find(const char *p) { for (int k = 0; k < NumNodes; ++k) if (Nodes[k].Used && strcasecmp(Nodes[k].Path, p) == 0) return k; return -1; }
static bool MayWrite(void) { if (MemWritesLeft == 0) { MemErrno = kENOSPC; return false; } if (MemWritesLeft > 0) --MemWritesLeft; return true; }
static int ParentOf(const char *p) { char a[400]; snprintf(a, sizeof(a), "%s", p); char *s = strrchr(a, '/'); *s = '\0'; return Find(a); }
static int Add(const char *p, bool Folder)
{
    assert(strlen(p) < 400);
    if (NumNodes % 256 == 0) Nodes = realloc(Nodes, sizeof(Node_t) * (size_t)(NumNodes + 256));
    memset(&Nodes[NumNodes], 0, sizeof(Node_t));
    Nodes[NumNodes].Used = true; Nodes[NumNodes].Folder = Folder;
    snprintf(Nodes[NumNodes].Path, 400, "%s", p);
    return NumNodes++;
}
void MemReset(void)
{
    assert(Open == 0);
    for (int k = 0; k < NumNodes; ++k) free(Nodes[k].p);
    NumNodes = 0;
    MemWritesLeft = -1;
    (void)Add("/sdcard", true);
}
void MemPut(const char *pPath, const void *pData, size_t Size, uint32_t Time)
{
    char Folder[400];
    for (const char *s = strchr(pPath + 1, '/'); s != NULL; s = strchr(s + 1, '/'))
    {
        snprintf(Folder, sizeof(Folder), "%.*s", (int)(s - pPath), pPath);
        if (Find(Folder) < 0) (void)Add(Folder, true);
    }
    int n = Find(pPath);
    if (n < 0) n = Add(pPath, false);
    free(Nodes[n].p);
    Nodes[n].p = malloc(Size + 1);
    memcpy(Nodes[n].p, pData, Size);
    Nodes[n].Size = Size;
    Nodes[n].Time = Time;
}
bool MemExists(const char *p) { return Find(p) >= 0; }
const uint8_t *MemGet(const char *p, size_t *pSize) { const int n = Find(p); if (n < 0) return NULL; *pSize = Nodes[n].Size; return Nodes[n].p; }
int MemOpenFiles(void) { return Open; }

MemFile *MemOpen(const char *pPath, const char *pMode)
{
    int n = Find(pPath);
    const bool Read = pMode[0] == 'r', Write = !Read || strchr(pMode, '+') != NULL;
    if (Read && n < 0) { MemErrno = kENOENT; return NULL; }
    if (n >= 0 && Nodes[n].Folder) { MemErrno = kENOENT; return NULL; }
    if (!Read)
    {
        const int d = ParentOf(pPath);
        if (d < 0) { MemErrno = kENOENT; return NULL; }
        if (!MayWrite()) return NULL;
        if (n < 0) n = Add(pPath, false);
        if (pMode[0] == 'w') Nodes[n].Size = 0;
    }
    MemFile *f = calloc(1, sizeof(*f));
    f->Buffer = 128; f->Node = n; f->Write = Write; f->Append = pMode[0] == 'a';
    ++Open;
    return f;
}
void MemBuffer(MemFile *f, size_t Size) { f->Buffer = Size; }
static MemFile *Fds[8];
int MemOpenFd(const char *pPath)
{
    for (int k = 0; k < 8; ++k)
        if (Fds[k] == NULL) { Fds[k] = MemOpen(pPath, "rb"); if (Fds[k] != NULL) Fds[k]->Buffer = 1 << 20; return Fds[k] != NULL ? k : -1; }
    return -1;
}
int MemReadFd(int Fd, void *p, size_t Size) { return (int)MemRead(p, 1, Size, Fds[Fd]); }
int MemCloseFd(int Fd) { MemClose(Fds[Fd]); Fds[Fd] = NULL; return 0; }
int MemClose(MemFile *f) { free(f); --Open; assert(Open >= 0); return 0; }
size_t MemRead(void *p, size_t Size, size_t n, MemFile *f)
{
    const Node_t *d = &Nodes[f->Node];
    const size_t Left = f->At < d->Size ? d->Size - f->At : 0;
    size_t Want = Size * n;
    if (Want > Left) Want = Left;
    memcpy(p, d->p + f->At, Want);
    f->At += Want;
    MemReads += (unsigned)Want;
    MemCalls += (unsigned)(Want / f->Buffer) + 1;
    return Want / Size;
}
size_t MemWrite(const void *p, size_t Size, size_t n, MemFile *f)
{
    assert(f->Write);
    if (!MayWrite()) return 0;
    Node_t *d = &Nodes[f->Node];
    if (f->Append) f->At = d->Size;
    if (f->At + Size * n > d->Size) { d->p = realloc(d->p, f->At + Size * n + 1); assert(f->At <= d->Size); d->Size = f->At + Size * n; }
    memcpy(d->p + f->At, p, Size * n);
    f->At += Size * n;
    return n;
}
int MemSeek(MemFile *f, long At, int Whence) { f->At = Whence == 2 ? Nodes[f->Node].Size : (size_t)At; return 0; }
long MemTell(MemFile *f) { return (long)f->At; }
char *MemGets(char *p, int Size, MemFile *f)
{
    int n = 0;
    while (n + 1 < Size && f->At < Nodes[f->Node].Size) { p[n] = (char)Nodes[f->Node].p[f->At++]; if (p[n++] == '\n') break; }
    p[n] = '\0';
    return n > 0 ? p : NULL;
}
int MemPrint(MemFile *f, const char *pFormat, ...)
{
    char Text[1000]; va_list a; va_start(a, pFormat); const int n = vsnprintf(Text, sizeof(Text), pFormat, a); va_end(a);
    return MemWrite(Text, 1, (size_t)n, f) == (size_t)n ? n : -1;
}
int MemRename(const char *a, const char *b)
{
    const int n = Find(a);
    if (n < 0 || ParentOf(b) < 0) { MemErrno = kENOENT; return -1; }
    if (Find(b) >= 0) { MemErrno = kEEXIST; return -1; }        // as FATFS
    const size_t La = strlen(a);
    assert(strncasecmp(b, a, La) != 0 || b[La] != '/');         // into itself
    if (!MayWrite()) return -1;
    for (int k = 0; k < NumNodes; ++k)
        if (Nodes[k].Used && strncasecmp(Nodes[k].Path, a, La) == 0 && (Nodes[k].Path[La] == '/' || k == n))
        {
            char New[800];
            snprintf(New, sizeof(New), "%s%s", b, Nodes[k].Path + La);
            assert(strlen(New) < 400);
            strcpy(Nodes[k].Path, New);
        }
    return 0;
}
static int Remove(const char *p, bool Folder)
{
    const int n = Find(p);
    if (n < 0) { MemErrno = kENOENT; return -1; }
    const size_t L = strlen(p);
    if (Nodes[n].Folder != Folder) return -1;
    for (int k = 0; Folder && k < NumNodes; ++k)
        if (Nodes[k].Used && strncasecmp(Nodes[k].Path, p, L) == 0 && Nodes[k].Path[L] == '/') return -1;
    if (!MayWrite()) return -1;
    Nodes[n].Used = false;
    return 0;
}
int MemUnlink(const char *p) { return Remove(p, false); }
int MemRmdir(const char *p) { return Remove(p, true); }
int MemMkdir(const char *p, int Mode)
{
    (void)Mode;
    if (Find(p) >= 0) { MemErrno = kEEXIST; return -1; }
    if (ParentOf(p) < 0) { MemErrno = kENOENT; return -1; }
    if (!MayWrite()) return -1;
    (void)Add(p, true);
    return 0;
}
int MemStat(const char *p, struct stat *s)
{
    const int n = Find(p);
    if (n < 0) { MemErrno = kENOENT; return -1; }
    s->st_mode = Nodes[n].Folder ? 1 : 2; s->st_size = (long)Nodes[n].Size;
    return 0;
}
// The next entry of a folder.
static int NextIn(const char *pFolder, int *pNext)
{
    const size_t L = strlen(pFolder);
    for (; *pNext < NumNodes; ++*pNext)
    {
        const Node_t *d = &Nodes[*pNext];
        if (d->Used && strncasecmp(d->Path, pFolder, L) == 0 && d->Path[L] == '/' && strchr(d->Path + L + 1, '/') == NULL) return (*pNext)++;
    }
    return -1;
}
DIR *opendir(const char *p)
{
    const int n = Find(p);
    if (n < 0 || !Nodes[n].Folder) { MemErrno = n < 0 ? kENOENT : kENOTDIR; return NULL; }
    DIR *d = calloc(1, sizeof(*d)); snprintf(d->Path, sizeof(d->Path), "%s", p); ++Open; return d;
}
struct dirent *readdir(DIR *d)
{
    const int n = NextIn(d->Path, &d->Next);
    if (n < 0) return NULL;
    snprintf(d->Entry.d_name, 256, "%s", strrchr(Nodes[n].Path, '/') + 1);
    return &d->Entry;
}
int closedir(DIR *d) { free(d); --Open; return 0; }
FRESULT f_opendir(FF_DIR *d, const char *p)
{
    assert(strncmp(p, "0:", 2) == 0);
    snprintf(d->Path, sizeof(d->Path), "/sdcard%s", p + 2);
    d->Next = 0;
    const int n = Find(d->Path);
    if (n < 0 || !Nodes[n].Folder) return FR_NO_PATH;
    ++Open;
    return FR_OK;
}
FRESULT f_readdir(FF_DIR *d, FILINFO *i)
{
    memset(i, 0, sizeof(*i));
    const int n = NextIn(d->Path, &d->Next);
    if (n < 0) return FR_OK;
    snprintf(i->fname, sizeof(i->fname), "%s", strrchr(Nodes[n].Path, '/') + 1);
    i->fattrib = Nodes[n].Folder ? AM_DIR : 0;
    i->fsize = Nodes[n].Size;
    i->fdate = (uint16_t)(Nodes[n].Time >> 16); i->ftime = (uint16_t)Nodes[n].Time;
    return FR_OK;
}
FRESULT f_closedir(FF_DIR *d) { (void)d; --Open; return FR_OK; }
