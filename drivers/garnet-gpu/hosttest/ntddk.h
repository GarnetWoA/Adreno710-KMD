/* Just enough WDK for hw_a710.c and garnet-gmuboot on the host. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef uint32_t ULONG, *PULONG; typedef uint8_t UCHAR, *PUCHAR, BOOLEAN; typedef int32_t LONG, NTSTATUS; typedef uint64_t ULONGLONG, ULONG64, SIZE_T;
typedef uintptr_t ULONG_PTR; typedef int64_t LONGLONG; typedef void VOID, *PVOID, *HANDLE; typedef unsigned short WCHAR; typedef char CCHAR;
typedef union { int64_t QuadPart; } LARGE_INTEGER, PHYSICAL_ADDRESS;
typedef struct { uint16_t Length, MaximumLength; const WCHAR *Buffer; } UNICODE_STRING, *PUNICODE_STRING; typedef const UNICODE_STRING *PCUNICODE_STRING;
typedef struct { int x; } OBJECT_ATTRIBUTES, FAST_MUTEX;
typedef struct { NTSTATUS Status; ULONG_PTR Information; } IO_STATUS_BLOCK;
typedef struct { PHYSICAL_ADDRESS BaseAddress; LARGE_INTEGER NumberOfBytes; } PHYSICAL_MEMORY_RANGE, *PPHYSICAL_MEMORY_RANGE;
typedef struct { UCHAR MajorFunction; struct { struct { ULONG IoControlCode, InputBufferLength, OutputBufferLength; } DeviceIoControl; } Parameters; } IO_STACK_LOCATION, *PIO_STACK_LOCATION;
typedef struct { struct { void *SystemBuffer; } AssociatedIrp; IO_STATUS_BLOCK IoStatus; int RequestorMode; IO_STACK_LOCATION sp; } IRP, *PIRP;
typedef struct { ULONG Flags; } DEVICE_OBJECT, *PDEVICE_OBJECT;
typedef struct { void *MajorFunction[32], *DriverUnload; PDEVICE_OBJECT DeviceObject; } DRIVER_OBJECT, *PDRIVER_OBJECT;
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#define FIELD_OFFSET(t, f) ((LONG)offsetof(t, f))
#define C_ASSERT(x) _Static_assert(x, #x)
#define CONTAINING_RECORD(p, t, f) ((t *)((char *)(p) - offsetof(t, f)))
#define DECLARE_CONST_UNICODE_STRING(n, s) const UNICODE_STRING n = {sizeof(s) - 2, sizeof(s), s}
#define RTL_CONSTANT_STRING(s) {sizeof(s) - 2, sizeof(s), s}
#define CTL_CODE(t, f, m, a) ((ULONG)(t) << 16 | (a) << 14 | (f) << 2 | (m))
#define __declspec(x)
enum { PAGE_READONLY = 2, PAGE_READWRITE = 4, PAGE_NOCACHE = 0x200, PAGE_WRITECOMBINE = 0x400, FILE_DEVICE_UNKNOWN = 0x22, METHOD_BUFFERED = 0, FILE_READ_DATA = 1, FILE_WRITE_DATA = 2,
       STATUS_SUCCESS = 0, STATUS_END_OF_FILE = (int)0xC0000011, STATUS_INVALID_PARAMETER = (int)0xC000000D, STATUS_DEVICE_NOT_READY = (int)0xC00000A3,
       STATUS_INSUFFICIENT_RESOURCES = (int)0xC000009A, STATUS_ACCESS_DENIED = (int)0xC0000022, STATUS_PRIVILEGE_NOT_HELD = (int)0xC0000061,
       MmNonCached = 0, KernelMode = 0, IO_NO_INCREMENT = 0, IRP_MJ_CREATE = 0, IRP_MJ_CLOSE = 2, IRP_MJ_DEVICE_CONTROL = 14, SE_DEBUG_PRIVILEGE = 20,
       FILE_DEVICE_SECURE_OPEN = 0x100, DO_DEVICE_INITIALIZING = 0x80, POOL_FLAG_PAGED = 1, POOL_FLAG_NON_PAGED = 2, OBJ_CASE_INSENSITIVE = 0, OBJ_KERNEL_HANDLE = 0,
       KEY_WRITE = 0, KEY_READ = 0, REG_OPTION_VOLATILE = 1, REG_CREATED_NEW_KEY = 1, KeyValuePartialInformation = 2, REG_OPTION_NON_VOLATILE = 0, REG_BINARY = 3, SYNCHRONIZE = 0, FILE_ATTRIBUTE_NORMAL = 0, FILE_SHARE_READ = 0, FILE_OPEN = 0,
       FILE_SYNCHRONOUS_IO_NONALERT = 0, FILE_NON_DIRECTORY_FILE = 0, GENERIC_READ = 0, _ARM64_BARRIER_SY = 0 };
#define FALSE 0
#define TRUE 1
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#define RtlZeroMemory(p, n) memset(p, 0, n)
#define RtlCopyMemory memcpy
#define InitializeObjectAttributes(a, b, c, d, e) ((void)(a), (void)(b))
#define __dsb(x) ((void)(x))
#define KeMemoryBarrier() ((void)0)
#ifndef InterlockedExchange
#define InterlockedExchange(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
#endif
#define KeStallExecutionProcessor(x) ((void)(x))
#define KeDelayExecutionThread(a, b, c) ((void)(c))
#define KeEnterCriticalRegion() ((void)0)
#define KeLeaveCriticalRegion() ((void)0)
#define ExInitializeFastMutex(x) ((void)(x))
#define ExAcquireFastMutex(x) ((void)(x))
#define ExReleaseFastMutex(x) ((void)(x))
#define DbgPrint(...) ((void)0)
#define IoCompleteRequest(a, b) ((void)0)
#define IoGetCurrentIrpStackLocation(i) (&(i)->sp)
#define IoCreateDevice(...) 0
#define IoCreateSymbolicLink(...) 0
#define IoDeleteDevice(x) ((void)(x))
#define IoDeleteSymbolicLink(x) ((void)(x))
#define SeSinglePrivilegeCheck(...) 1
#define ZwCreateKey(k, ...) ((void)(k), -1)
#define ZwSetValueKey(...) 0
#define ZwQueryValueKey(...) (-1)
typedef struct { ULONG TitleIndex, Type, DataLength; UCHAR Data[1]; } KEY_VALUE_PARTIAL_INFORMATION;
#define ZwFlushKey(k) ((void)(k))
#define ZwClose(k) ((void)(k))
#define ZwCreateFile(f, a, o, i, ...) ((void)(f), (void)(i), 0)
uint32_t READ_REGISTER_ULONG(volatile ULONG *p);
void WRITE_REGISTER_ULONG(volatile ULONG *p, uint32_t v);
void *MmMapIoSpaceEx(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG prot);
void MmUnmapIoSpace(void *p, SIZE_T n);
void *MmAllocateContiguousMemorySpecifyCache(SIZE_T n, PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi, PHYSICAL_ADDRESS b, int cache);
#define MmFreeContiguousMemorySpecifyCache(p, n, c) ((void)(p))
PHYSICAL_ADDRESS MmGetPhysicalAddress(void *p);
PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void);
typedef struct { PHYSICAL_ADDRESS PhysicalAddress; } MM_COPY_ADDRESS;
#define MM_COPY_MEMORY_PHYSICAL 1
NTSTATUS MmCopyMemory(void *to, MM_COPY_ADDRESS from, SIZE_T n, ULONG flags, SIZE_T *done);
void *ExAllocatePool2(ULONG64 f, SIZE_T n, ULONG tag);
void ExFreePool(void *p);
#define ExFreePoolWithTag(p, t) ExFreePool(p)
NTSTATUS read_fw(IO_STATUS_BLOCK *io, void *p, ULONG n);
#define ZwReadFile(f, a, b, c, io, p, n, d, e) read_fw(io, p, n)
SIZE_T RtlCompareMemory(const void *a, const void *b, SIZE_T n);
