/*
 * Force-included (-include) ahead of every renderer file in the Vulkan build.
 *
 * The renderer is compiled unchanged from the PC build. This supplies what
 * MSVC and the Windows SDK give it that the server's windows.h does not, so
 * no #ifdef has to go into the shared files.
 */
#ifndef VKD_PRELUDE_H
#define VKD_PRELUDE_H

#include <windows.h>
#include <stdint.h>
#include <limits.h>
#include <unistd.h>

#ifndef _TRUNCATE
#define _TRUNCATE ((size_t)-1)
#endif
#ifndef PAGE_EXECUTE_WRITECOPY
#define PAGE_EXECUTE_WRITECOPY 0x80
#endif
#ifndef WC_ERR_INVALID_CHARS
#define WC_ERR_INVALID_CHARS 0x80
#endif
#ifndef ERROR_WRITE_FAULT
#define ERROR_WRITE_FAULT 29L
#endif
#ifndef ERROR_SHARING_VIOLATION
#define ERROR_SHARING_VIOLATION 32L
#endif
#ifndef ERROR_LOCK_VIOLATION
#define ERROR_LOCK_VIOLATION 33L
#endif

#ifndef VKD_SYSTEM_INFO
#define VKD_SYSTEM_INFO
typedef struct {
    WORD wProcessorArchitecture, wReserved;
    DWORD dwPageSize;
    LPVOID lpMinimumApplicationAddress, lpMaximumApplicationAddress;
    DWORD_PTR dwActiveProcessorMask;
    DWORD dwNumberOfProcessors, dwProcessorType, dwAllocationGranularity;
    WORD wProcessorLevel, wProcessorRevision;
} SYSTEM_INFO;
static inline void GetSystemInfo(SYSTEM_INFO *si)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    memset(si, 0, sizeof *si);
    si->dwPageSize = 4096;
    si->dwAllocationGranularity = 65536;
    si->dwNumberOfProcessors = n > 0 ? (DWORD)n : 1;
}
#endif


/* Windows calls the renderer makes that the server's windows.h lacks (vk_win.c). Paths are
 * wchar_t (UTF-32 on Linux), converted to UTF-8 with '\\' turned into '/'. */
#include <stdio.h>
#include <wchar.h>
#ifndef MemoryBarrier
#define MemoryBarrier() __sync_synchronize()
#endif
#ifndef InterlockedExchangeAdd64
#define InterlockedExchangeAdd64(p, v) __atomic_fetch_add((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedIncrement64(p) (__atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST))
#define InterlockedExchange64(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#endif
#ifndef INVALID_FILE_ATTRIBUTES
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#endif
#ifndef FILE_ATTRIBUTE_DIRECTORY
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#endif
FILE *_wfopen(const wchar_t *path, const wchar_t *mode);
wchar_t *_wgetenv(const wchar_t *name);
int _snwprintf_s(wchar_t *out, size_t size, size_t count, const wchar_t *fmt, ...);
DWORD GetFileAttributesW(const wchar_t *path);
BOOL CreateDirectoryW(const wchar_t *path, void *sa);
BOOL DeleteFileW(const wchar_t *path);
BOOL MoveFileExW(const wchar_t *from, const wchar_t *to, DWORD flags);
DWORD GetFullPathNameW(const wchar_t *path, DWORD n, wchar_t *out, wchar_t **part);
DWORD GetModuleFileNameW(HMODULE m, wchar_t *out, DWORD n);
HMODULE GetModuleHandleA(const char *name);
HMODULE GetModuleHandleW(const wchar_t *name);
void *GetProcAddress(HMODULE m, const char *name);
HANDLE GetCurrentProcess(void);
BOOL ReadProcessMemory(HANDLE p, const void *from, void *to, SIZE_T n, SIZE_T *done);
NTSTATUS BCryptHash(void *alg, PUCHAR secret, ULONG nsecret, PUCHAR in, ULONG nin, PUCHAR out, ULONG nout);
/* The toolkit's MultiByteToWideChar writes 16-bit units (Windows WCHAR); wchar_t here is 32-bit, so the renderer's
 * paths came out garbled (shader cache off: "cache directory path is too long"). This one writes wchar_t. */
int vkw_mb2wc(unsigned cp, unsigned long flags, const char *mb, int n, wchar_t *out, int nout);
#define MultiByteToWideChar vkw_mb2wc
/* and CreateFileW, which reads its path as 16-bit units too */
HANDLE vkw_CreateFileW(const wchar_t *name, DWORD access, DWORD share, void *sa, DWORD disp, DWORD flags, HANDLE tmpl);
#define CreateFileW vkw_CreateFileW

/* d3d11_backend.c calls these before it defines them (MSVC allows that). */
#ifdef VKD_BACKEND_TU
#include <math.h>
#include "tex_pack.h"           /* included by the renderer only in debug builds; MSVC lets C call it undeclared */
/* video/gpu_present.h is Windows-only: the calls the renderer makes (vk_present.c) */
int gpu_present_shared_ready(uint32_t width, uint32_t height);
int gpu_present_output_size(uint32_t *width, uint32_t *height);
uint64_t xbox_FramebufferWindowNextFrameId(void);
int gpu_present_submit_shared(HANDLE handle, uint32_t width, uint32_t height, uint64_t frame_id);
static int rtlog_on(void);
static int arbdbg(void);
static uint32_t arbdbg_sum(uint32_t va, uint32_t pitch, uint32_t h);
#endif

#endif
