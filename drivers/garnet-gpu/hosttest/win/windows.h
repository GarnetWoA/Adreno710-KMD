/* Just enough Win32 to run gpu_m2.c and gpu_m3.c on the host against mock.c. The `kill` mode only has to compile. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
typedef void *HANDLE; typedef unsigned long DWORD; typedef unsigned long long ULONGLONG;
typedef union { long long QuadPart; } LARGE_INTEGER;
typedef struct { DWORD n; void *sd; int inherit; } SECURITY_ATTRIBUTES;
typedef struct { DWORD cb, dwFlags; HANDLE hStdOutput, hStdError; } STARTUPINFOA;
typedef struct { HANDLE hProcess, hThread; } PROCESS_INFORMATION;
enum { MAX_PATH = 260, TRUE = 1, GENERIC_READ = 1, GENERIC_WRITE = 2, FILE_SHARE_READ = 1, FILE_SHARE_WRITE = 2, OPEN_EXISTING = 3, HANDLE_FLAG_INHERIT = 1,
       STARTF_USESTDHANDLES = 1, WAIT_OBJECT_0 = 0, MEM_COMMIT = 1, MEM_RESERVE = 2, MEM_RELEASE = 4, PAGE_READWRITE = 4, ES_CONTINUOUS = 1, ES_SYSTEM_REQUIRED = 2 };
#define INVALID_HANDLE_VALUE ((HANDLE)-1)
#define CreateFileA(...) ((HANDLE)1)
#define GetLastError() 0ul
#define ExitProcess exit
#define SetThreadExecutionState(x) ((void)0)
#define QueryPerformanceFrequency(p) ((p)->QuadPart = 1000)
#define QueryPerformanceCounter(p) ((p)->QuadPart = 0)
#define GetTickCount64() 0ull
#define Sleep(x) ((void)(x))
#define VirtualAlloc(a, n, b, c) malloc(n)
#define VirtualFree(p, n, f) free(p)
#define CloseHandle(h) ((void)(h))
#define CreatePipe(r, w, s, n) ((void)(s), *(r) = *(w) = 0, 0)
#define SetHandleInformation(...) 0
#define GetModuleFileNameA(a, b, n) ((void)((b)[0] = 0))
#define CreateProcessA(a, b, c, d, e, f, g, h, si, pi) ((void)(si), memset(pi, 0, sizeof(*(pi))), 0)
#define ReadFile(h, p, n, r, o) (*(r) = 0, 0)
#define TerminateProcess(...) 0
#define WaitForSingleObject(...) 1
#define GetExitCodeProcess(h, p) (*(p) = 0, 0)
int DeviceIoControl(HANDLE h, uint32_t code, void *in, uint32_t in_len, void *out, uint32_t out_len, DWORD *n, void *ov);
