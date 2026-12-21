// Patch Ribbon Windows 11 Virtual Audio Cable — DriverEntry, AddDevice & PnP Dispatch

#include <initguid.h>
#include "Driver.hpp"

namespace {

PDRIVER_DISPATCH g_PortClsPnpDispatch = nullptr;
PDRIVER_UNLOAD   g_PortClsUnload      = nullptr;

// PnP IRP wrapper so remove/surprise-remove can be traced cleanly while delegating to PortCls.
_Use_decl_annotations_
NTSTATUS PrPnpDispatch(
    PDEVICE_OBJECT DeviceObject,
    PIRP           Irp) {
    PAGED_CODE();

    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    if (stack != nullptr) {
        if (stack->MinorFunction == IRP_MN_REMOVE_DEVICE ||
            stack->MinorFunction == IRP_MN_SURPRISE_REMOVAL) {
            KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_INFO_LEVEL,
                       "PatchRibbonCable: PnP minor=0x%02X on DO=%p\n",
                       stack->MinorFunction, DeviceObject));
        }
    }

    if (g_PortClsPnpDispatch != nullptr) {
        return g_PortClsPnpDispatch(DeviceObject, Irp);
    }
    return PcDispatchIrp(DeviceObject, Irp);
}

_Use_decl_annotations_
VOID PrDriverUnload(PDRIVER_OBJECT DriverObject) {
    PAGED_CODE();
    KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_INFO_LEVEL,
               "PatchRibbonCable: DriverUnload DO=%p\n", DriverObject));
    if (g_PortClsUnload != nullptr) {
        g_PortClsUnload(DriverObject);
    }
}

} // namespace

#pragma code_seg("PAGE")
_Use_decl_annotations_
NTSTATUS PrAddDevice(
    PDRIVER_OBJECT DriverObject,
    PDEVICE_OBJECT PhysicalDeviceObject) {
    PAGED_CODE();

    KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_INFO_LEVEL,
               "PatchRibbonCable: AddDevice PDO=%p\n", PhysicalDeviceObject));

    NTSTATUS status = PcAddAdapterDevice(
        DriverObject,
        PhysicalDeviceObject,
        PrStartDevice,
        PR_MAX_MINIPORTS,
        0);

    if (!NT_SUCCESS(status)) {
        KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_ERROR_LEVEL,
                   "PatchRibbonCable: PcAddAdapterDevice failed (0x%08X)\n", status));
    }
    return status;
}

#pragma code_seg("INIT")
extern "C"
_Use_decl_annotations_
NTSTATUS DriverEntry(
    PDRIVER_OBJECT  DriverObject,
    PUNICODE_STRING RegistryPath) {
    PAGED_CODE();

    KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_INFO_LEVEL,
               "PatchRibbonCable: DriverEntry (Windows 11 PortCls WaveRT Virtual Cable)\n"));

    NTSTATUS status = PcInitializeAdapterDriver(DriverObject, RegistryPath, PrAddDevice);
    if (!NT_SUCCESS(status)) {
        KdPrintEx((DPFLTR_IHVAUDIO_ID, DPFLTR_ERROR_LEVEL,
                   "PatchRibbonCable: PcInitializeAdapterDriver failed (0x%08X)\n", status));
        return status;
    }

    g_PortClsPnpDispatch = DriverObject->MajorFunction[IRP_MJ_PNP];
    DriverObject->MajorFunction[IRP_MJ_PNP] = PrPnpDispatch;

    g_PortClsUnload = DriverObject->DriverUnload;
    DriverObject->DriverUnload = PrDriverUnload;

    return STATUS_SUCCESS;
}
#pragma code_seg()
