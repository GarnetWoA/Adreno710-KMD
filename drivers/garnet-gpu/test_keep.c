/* keep_log.h against a small registry: one key, a volatile marker, values by name. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
typedef uint32_t ULONG; typedef void *HANDLE; typedef int NTSTATUS;
typedef struct { uint16_t Length, MaximumLength; const wchar_t *Buffer; } UNICODE_STRING, *PUNICODE_STRING; typedef const UNICODE_STRING *PCUNICODE_STRING;
typedef struct { HANDLE root; PUNICODE_STRING name; } OBJECT_ATTRIBUTES;
typedef struct { ULONG TitleIndex, Type, DataLength; uint8_t Data[1]; } KEY_VALUE_PARTIAL_INFORMATION;
enum { KEY_READ = 1, REG_OPTION_VOLATILE = 1, REG_CREATED_NEW_KEY = 1, REG_OPENED_EXISTING_KEY = 2, OBJ_CASE_INSENSITIVE = 0, OBJ_KERNEL_HANDLE = 0, KeyValuePartialInformation = 2, POOL_FLAG_PAGED = 1 };
#define FIELD_OFFSET(t, f) ((ULONG)__builtin_offsetof(t, f))
#define NT_SUCCESS(s) ((s) >= 0)
#define DECLARE_CONST_UNICODE_STRING(n, s) const UNICODE_STRING n = {sizeof(s) - sizeof(wchar_t), sizeof(s), s}
#define InitializeObjectAttributes(o, n, f, r, s) (*(o) = (OBJECT_ATTRIBUTES){r, n})
static int marker, no_create, no_memory, blocks, handles;
static struct { const wchar_t *name; ULONG type, size; uint8_t data[300000]; } val[2];
static NTSTATUS ZwCreateKey(HANDLE *h, int access, OBJECT_ATTRIBUTES *o, int t, void *c, int options, ULONG *how)
{
   (void)access; (void)t; (void)c;
   if (no_create) return -1;
   if (o->root != (HANDLE)7 || options != REG_OPTION_VOLATILE || wcscmp(o->name->Buffer, L"ThisBoot")) exit(2);
   *how = marker ? REG_OPENED_EXISTING_KEY : REG_CREATED_NEW_KEY;
   marker = 1; handles++; *h = (HANDLE)8;
   return 0;
}
static void ZwClose(HANDLE h) { if (h != (HANDLE)8) exit(3); handles--; }
static int find(PUNICODE_STRING n) { for (int i = 0; i < 2; i++) if (val[i].name && !wcscmp(val[i].name, n->Buffer)) return i; return -1; }
static NTSTATUS ZwQueryValueKey(HANDLE k, PUNICODE_STRING n, int c, void *to, ULONG size, ULONG *need)
{
   (void)c;
   int i = find(n); if (k != (HANDLE)7 || i < 0) return -1; /* need stays as it was */
   *need = 12 + val[i].size;
   if (size < *need) return -2;
   KEY_VALUE_PARTIAL_INFORMATION *v = to; v->Type = val[i].type; v->DataLength = val[i].size; memcpy(v->Data, val[i].data, val[i].size);
   return 0;
}
static NTSTATUS ZwSetValueKey(HANDLE k, PUNICODE_STRING n, int z, ULONG type, const void *data, ULONG size)
{
   (void)z; int i = find(n); if (i < 0) i = 1;
   if (k != (HANDLE)7) exit(4);
   val[i].name = n->Buffer; val[i].type = type; val[i].size = size; memcpy(val[i].data, data, size);
   return 0;
}
static void *ExAllocatePool2(int f, size_t n, ULONG t) { (void)f; (void)t; if (no_memory) return NULL; blocks++; return malloc(n); }
static void ExFreePoolWithTag(void *p, ULONG t) { (void)t; blocks--; free(p); }
#include "keep_log.h"
#define CHECK(x) do { if (!(x)) { printf("test_keep.c:%d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(int n, char **v)
{
   DECLARE_CONST_UNICODE_STRING(name, L"Log"); DECLARE_CONST_UNICODE_STRING(prev, L"LogPrev");
   int c = atoi(v[n - 1]); /* one case per process: the function works once per load */
   val[0].name = L"Log"; val[0].type = 3; val[0].size = 1000; memset(val[0].data, 0x5a, 1000);
   val[1].name = L"LogPrev"; val[1].type = 3; val[1].size = 4; /* older still */
   if (c == 1) marker = 1;        /* driver restarted in the same boot */
   if (c == 2) no_create = 1;
   if (c == 3) no_memory = 1;
   if (c == 4) val[0].name = NULL; /* first boot ever */
   if (c == 5) val[0].size = 200000;
   if (c == 6) val[0].size = 0;
   keep_previous((HANDLE)7, &name, &prev, 1);
   CHECK(!blocks && !handles);
   if (c) CHECK(val[1].size == 4);
   else CHECK(val[1].size == 1000 && val[1].type == 3 && !memcmp(val[1].data, val[0].data, 1000));
   val[0].data[0] = 1; val[0].size = 8; val[0].name = L"Log"; marker = 0; no_create = no_memory = 0; /* this boot writes; no second move */
   keep_previous((HANDLE)7, &name, &prev, 1);
   CHECK(val[1].size == (c ? 4u : 1000u));
   return 0;
}
