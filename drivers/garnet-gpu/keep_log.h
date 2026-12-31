/* The first save of a Windows boot moves what the previous boot left in value `name` to `prev`. A volatile subkey marks the boot: BootId and the
 * clock can repeat after a crash. PASSIVE. Nothing here can fail the caller. Include once per registry key. */
#ifndef GARNET_KEEP_LOG_H
#define GARNET_KEEP_LOG_H
#define KEEP_LOG_MAX 0x20000u
static void keep_previous(HANDLE key, PCUNICODE_STRING name, PCUNICODE_STRING prev, ULONG tag)
{
   static int done;
   DECLARE_CONST_UNICODE_STRING(marker, L"ThisBoot");
   OBJECT_ATTRIBUTES oa;
   HANDLE boot;
   ULONG how = 0, size = 0;

   if (done)
      return;
   done = 1;
   InitializeObjectAttributes(&oa, (PUNICODE_STRING)&marker, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, key, NULL);
   if (!NT_SUCCESS(ZwCreateKey(&boot, KEY_READ, &oa, 0, NULL, REG_OPTION_VOLATILE, &how)))
      return;
   ZwClose(boot);
   if (how != REG_CREATED_NEW_KEY) /* a driver restart: this boot already kept it */
      return;
   ZwQueryValueKey(key, (PUNICODE_STRING)name, KeyValuePartialInformation, NULL, 0, &size);
   if (size <= FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) || size > KEEP_LOG_MAX)
      return;
   KEY_VALUE_PARTIAL_INFORMATION *v = ExAllocatePool2(POOL_FLAG_PAGED, size, tag);
   if (!v)
      return;
   if (NT_SUCCESS(ZwQueryValueKey(key, (PUNICODE_STRING)name, KeyValuePartialInformation, v, size, &size)))
      ZwSetValueKey(key, (PUNICODE_STRING)prev, 0, v->Type, v->Data, v->DataLength);
   ExFreePoolWithTag(v, tag);
}
#endif
