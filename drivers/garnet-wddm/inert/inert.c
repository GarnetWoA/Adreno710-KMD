// Inert stand-in for garnetwddm.sys: starts on ACPI\GRNT0710 and touches nothing.
// Proves the rollback (ROLLBACK.md) before the real miniport exists. The WDF default
// handles PnP and power; resources are ignored and no interrupt is connected.
#include <ntddk.h>
#include <wdf.h>

DRIVER_INITIALIZE DriverEntry;
static EVT_WDF_DRIVER_DEVICE_ADD device_add;

static NTSTATUS device_add(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
   WDFDEVICE device;
   UNREFERENCED_PARAMETER(driver);
   return WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &device);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT driver, PUNICODE_STRING path)
{
   WDF_DRIVER_CONFIG config;
   WDF_DRIVER_CONFIG_INIT(&config, device_add);
   return WdfDriverCreate(driver, path, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
