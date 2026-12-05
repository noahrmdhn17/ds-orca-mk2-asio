#include <initguid.h>
#include <portcls.h>
#include "driver/driver.h"

#define DSORCA_MAX_ADAPTERS   16u
#define DSORCA_MAX_PC_OBJECTS 8u

typedef struct _DSORCA_DEV_TABLE_ENTRY {
    PDEVICE_OBJECT     DeviceObject;
    PDSORCA_DEVICE_EXT DevExt;
} DSORCA_DEV_TABLE_ENTRY;

static KSPIN_LOCK             g_DsOrcaDevTableLock;
static DSORCA_DEV_TABLE_ENTRY g_DsOrcaDevTable[DSORCA_MAX_ADAPTERS];

static PDRIVER_DISPATCH g_PortClsCreate        = NULL;
static PDRIVER_DISPATCH g_PortClsCleanup       = NULL;
static PDRIVER_DISPATCH g_PortClsClose         = NULL;
static PDRIVER_DISPATCH g_PortClsDeviceControl = NULL;
static PDRIVER_DISPATCH g_PortClsPnp           = NULL;
static PDRIVER_DISPATCH g_PortClsPower         = NULL;

void* __cdecl operator new(size_t size, POOL_TYPE poolType, ULONG tag) noexcept
{
#pragma warning(push)
#pragma warning(disable : 4996)
    PVOID ptr = ExAllocatePoolWithTag(poolType, size, tag);
#pragma warning(pop)
    if (ptr != NULL) {
        RtlZeroMemory(ptr, size);
    }
    return ptr;
}

void* __cdecl operator new(size_t size, void* ptr) noexcept
{
    UNREFERENCED_PARAMETER(size);
    return ptr;
}

void __cdecl operator delete(void* ptr) noexcept
{
    if (ptr != NULL) {
        ExFreePoolWithTag(ptr, DSORCA_POOL_TAG);
    }
}

void __cdecl operator delete(void* ptr, size_t size) noexcept
{
    UNREFERENCED_PARAMETER(size);
    if (ptr != NULL) {
        ExFreePoolWithTag(ptr, DSORCA_POOL_TAG);
    }
}

void __cdecl operator delete(void* ptr, POOL_TYPE poolType, ULONG tag) noexcept
{
    UNREFERENCED_PARAMETER(poolType);
    if (ptr != NULL) {
        ExFreePoolWithTag(ptr, tag);
    }
}

extern "C" VOID DsOrcaDevExtAddRef(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    )
{
    if (DevExt != NULL) {
        InterlockedIncrement(&DevExt->RefCount);
    }
}

extern "C" VOID DsOrcaDevExtRelease(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    )
{
    if (DevExt != NULL && InterlockedDecrement(&DevExt->RefCount) == 0) {
        DsOrcaMixerCleanup(&DevExt->Mixer);
        if (DevExt->UsbInitialized) {
            DsOrcaUsbCleanup(&DevExt->UsbEngine);
            DevExt->UsbInitialized = FALSE;
        }
        if (DevExt->AsioInterfaceSymLink.Buffer != NULL) {
            RtlFreeUnicodeString(&DevExt->AsioInterfaceSymLink);
            DevExt->AsioInterfaceSymLink.Buffer = NULL;
        }
        if (DevExt->CtrlInterfaceSymLink.Buffer != NULL) {
            RtlFreeUnicodeString(&DevExt->CtrlInterfaceSymLink);
            DevExt->CtrlInterfaceSymLink.Buffer = NULL;
        }
        if (DevExt->LowerDoRef != NULL) {
            ObDereferenceObject(DevExt->LowerDoRef);
            DevExt->LowerDoRef = NULL;
        }
        ExFreePoolWithTag(DevExt, DSORCA_POOL_TAG);
    }
}

static BOOLEAN DsOrcaHasFreeAdapterSlot()
{
    KIRQL oldIrql;
    ULONG i;
    BOOLEAN hasFree = FALSE;

    KeAcquireSpinLock(&g_DsOrcaDevTableLock, &oldIrql);
    for (i = 0u; i < DSORCA_MAX_ADAPTERS; ++i) {
        if (g_DsOrcaDevTable[i].DeviceObject == NULL) {
            hasFree = TRUE;
            break;
        }
    }
    KeReleaseSpinLock(&g_DsOrcaDevTableLock, oldIrql);
    return hasFree;
}

static NTSTATUS DsOrcaRegisterDeviceExt(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PDSORCA_DEVICE_EXT DevExt
    )
{
    KIRQL oldIrql;
    ULONG i;
    NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;

    KeAcquireSpinLock(&g_DsOrcaDevTableLock, &oldIrql);
    for (i = 0u; i < DSORCA_MAX_ADAPTERS; ++i) {
        if (g_DsOrcaDevTable[i].DeviceObject == NULL) {
            g_DsOrcaDevTable[i].DeviceObject = DeviceObject;
            g_DsOrcaDevTable[i].DevExt = DevExt;
            status = STATUS_SUCCESS;
            break;
        }
    }
    KeReleaseSpinLock(&g_DsOrcaDevTableLock, oldIrql);
    return status;
}

static VOID DsOrcaUnregisterDeviceExt(
    _In_ PDEVICE_OBJECT DeviceObject
    )
{
    KIRQL oldIrql;
    ULONG i;

    KeAcquireSpinLock(&g_DsOrcaDevTableLock, &oldIrql);
    for (i = 0u; i < DSORCA_MAX_ADAPTERS; ++i) {
        if (g_DsOrcaDevTable[i].DeviceObject == DeviceObject) {
            g_DsOrcaDevTable[i].DeviceObject = NULL;
            g_DsOrcaDevTable[i].DevExt = NULL;
            break;
        }
    }
    KeReleaseSpinLock(&g_DsOrcaDevTableLock, oldIrql);
}

static PDSORCA_DEVICE_EXT DsOrcaLookupAndRefDeviceExt(
    _In_ PDEVICE_OBJECT DeviceObject
    )
{
    KIRQL oldIrql;
    ULONG i;
    PDSORCA_DEVICE_EXT found = NULL;

    KeAcquireSpinLock(&g_DsOrcaDevTableLock, &oldIrql);
    for (i = 0u; i < DSORCA_MAX_ADAPTERS; ++i) {
        if (g_DsOrcaDevTable[i].DeviceObject == DeviceObject) {
            found = g_DsOrcaDevTable[i].DevExt;
            if (found != NULL) {
                DsOrcaDevExtAddRef(found);
            }
            break;
        }
    }
    KeReleaseSpinLock(&g_DsOrcaDevTableLock, oldIrql);
    return found;
}

static BOOLEAN DsOrcaIsAsioCreatePath(
    _In_opt_ PCUNICODE_STRING FileName
    )
{
    UNICODE_STRING target;

    if (FileName == NULL || FileName->Buffer == NULL) {
        return FALSE;
    }

    RtlInitUnicodeString(&target, DSORCA_ASIO_DEVICE_SUFFIX); /* L"\\asio" */
    if (RtlEqualUnicodeString(FileName, &target, TRUE)) {
        return TRUE;
    }

    RtlInitUnicodeString(&target, DSORCA_ASIO_REF_STRING);    /* L"asio"  */
    if (RtlEqualUnicodeString(FileName, &target, TRUE)) {
        return TRUE;
    }

    return FALSE;
}

static BOOLEAN DsOrcaIsAsioFileObject(
    _In_opt_ PFILE_OBJECT FileObject
    )
{
    return (FileObject != NULL &&
            FileObject->FsContext == (PVOID)(ULONG_PTR)DSORCA_ASIO_FILE_MAGIC)
        ? TRUE
        : FALSE;
}

static BOOLEAN DsOrcaIsCtrlCreatePath(
    _In_opt_ PCUNICODE_STRING FileName
    )
{
    UNICODE_STRING target;

    if (FileName == NULL || FileName->Length == 0 || FileName->Buffer == NULL) {
        return FALSE;
    }

    RtlInitUnicodeString(&target, L"\\" DSORCA_CTRL_REF_STRING);
    if (RtlEqualUnicodeString(FileName, &target, TRUE)) {
        return TRUE;
    }

    RtlInitUnicodeString(&target, DSORCA_CTRL_REF_STRING);
    if (RtlEqualUnicodeString(FileName, &target, TRUE)) {
        return TRUE;
    }

    return FALSE;
}

static BOOLEAN DsOrcaIsCtrlFileObject(
    _In_opt_ PFILE_OBJECT FileObject
    )
{
    return (FileObject != NULL &&
            FileObject->FsContext == (PVOID)(ULONG_PTR)DSORCA_CTRL_FILE_MAGIC)
        ? TRUE
        : FALSE;
}

static NTSTATUS DsOrcaCompleteIrp(
    _Inout_ PIRP Irp,
    _In_ NTSTATUS Status,
    _In_ ULONG_PTR Information
    )
{
    Irp->IoStatus.Status = Status;
    Irp->IoStatus.Information = Information;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return Status;
}

static NTSTATUS DsOrcaCreateDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    PFILE_OBJECT fileObj = irpSp->FileObject;

    if (fileObj != NULL &&
        (DsOrcaIsAsioFileObject(fileObj->RelatedFileObject) ||
         DsOrcaIsCtrlFileObject(fileObj->RelatedFileObject))) {
        return DsOrcaCompleteIrp(Irp, STATUS_OBJECT_PATH_NOT_FOUND, 0u);
    }

    if (fileObj != NULL && DsOrcaIsAsioCreatePath(&fileObj->FileName)) {
        PDSORCA_DEVICE_EXT devExt = DsOrcaLookupAndRefDeviceExt(DeviceObject);
        NTSTATUS status;

        if (devExt == NULL) {
            return DsOrcaCompleteIrp(Irp, STATUS_NO_SUCH_DEVICE, 0u);
        }
        status = DsOrcaAsioHandleCreate(devExt, Irp);
        DsOrcaDevExtRelease(devExt);
        return status;
    }

    if (fileObj != NULL && DsOrcaIsCtrlCreatePath(&fileObj->FileName)) {
        PDSORCA_DEVICE_EXT devExt = DsOrcaLookupAndRefDeviceExt(DeviceObject);
        NTSTATUS status;

        if (devExt == NULL) {
            return DsOrcaCompleteIrp(Irp, STATUS_NO_SUCH_DEVICE, 0u);
        }
        status = DsOrcaCtrlHandleCreate(devExt, Irp);
        DsOrcaDevExtRelease(devExt);
        return status;
    }

    return g_PortClsCreate(DeviceObject, Irp);
}

static PDSORCA_DEVICE_EXT DsOrcaAcquireAsioFileDevExt(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_opt_ PFILE_OBJECT FileObject
    )
{
    PDSORCA_DEVICE_EXT devExt = DsOrcaLookupAndRefDeviceExt(DeviceObject);
    if (devExt == NULL && FileObject != NULL) {
        devExt = (PDSORCA_DEVICE_EXT)FileObject->FsContext2;
        if (devExt != NULL) {
            DsOrcaDevExtAddRef(devExt);
        }
    }
    return devExt;
}

static NTSTATUS DsOrcaCleanupDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);

    if (DsOrcaIsAsioFileObject(irpSp->FileObject)) {
        PDSORCA_DEVICE_EXT devExt = DsOrcaAcquireAsioFileDevExt(DeviceObject, irpSp->FileObject);
        NTSTATUS status;

        if (devExt == NULL) {
            return DsOrcaCompleteIrp(Irp, STATUS_SUCCESS, 0u);
        }
        status = DsOrcaAsioHandleCleanup(devExt, Irp);
        DsOrcaDevExtRelease(devExt);
        return status;
    }

    if (DsOrcaIsCtrlFileObject(irpSp->FileObject)) {
        PDSORCA_DEVICE_EXT devExt = DsOrcaAcquireAsioFileDevExt(DeviceObject, irpSp->FileObject);
        NTSTATUS status;

        if (devExt == NULL) {
            return DsOrcaCompleteIrp(Irp, STATUS_SUCCESS, 0u);
        }
        status = DsOrcaCtrlHandleCleanup(devExt, Irp);
        DsOrcaDevExtRelease(devExt);
        return status;
    }

    return g_PortClsCleanup(DeviceObject, Irp);
}

static NTSTATUS DsOrcaCloseDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);

    if (DsOrcaIsAsioFileObject(irpSp->FileObject) || DsOrcaIsCtrlFileObject(irpSp->FileObject)) {
        PDSORCA_DEVICE_EXT fileDevExt = (PDSORCA_DEVICE_EXT)irpSp->FileObject->FsContext2;
        irpSp->FileObject->FsContext = NULL;
        irpSp->FileObject->FsContext2 = NULL;
        DsOrcaDevExtRelease(fileDevExt);
        return DsOrcaCompleteIrp(Irp, STATUS_SUCCESS, 0u);
    }

    return g_PortClsClose(DeviceObject, Irp);
}

static NTSTATUS DsOrcaDeviceControlDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);

    if (DsOrcaIsAsioFileObject(irpSp->FileObject)) {
        PDSORCA_DEVICE_EXT devExt = DsOrcaAcquireAsioFileDevExt(DeviceObject, irpSp->FileObject);
        NTSTATUS status;

        if (devExt == NULL) {
            return DsOrcaCompleteIrp(Irp, STATUS_DEVICE_REMOVED, 0u);
        }
        status = DsOrcaAsioHandleIoctl(devExt, Irp);
        DsOrcaDevExtRelease(devExt);
        return status;
    }

    if (DsOrcaIsCtrlFileObject(irpSp->FileObject)) {
        PDSORCA_DEVICE_EXT devExt = DsOrcaAcquireAsioFileDevExt(DeviceObject, irpSp->FileObject);
        NTSTATUS status;

        if (devExt == NULL) {
            return DsOrcaCompleteIrp(Irp, STATUS_DEVICE_REMOVED, 0u);
        }
        status = DsOrcaCtrlHandleIoctl(devExt, Irp);
        DsOrcaDevExtRelease(devExt);
        return status;
    }

    return g_PortClsDeviceControl(DeviceObject, Irp);
}

static VOID DsOrcaDisableAsioInterface(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    )
{
    if (DevExt->AsioInterfaceEnabled && DevExt->AsioInterfaceSymLink.Buffer != NULL) {
        (VOID)IoSetDeviceInterfaceState(&DevExt->AsioInterfaceSymLink, FALSE);
        DevExt->AsioInterfaceEnabled = FALSE;
    }
    if (DevExt->CtrlInterfaceEnabled && DevExt->CtrlInterfaceSymLink.Buffer != NULL) {
        (VOID)IoSetDeviceInterfaceState(&DevExt->CtrlInterfaceSymLink, FALSE);
        DevExt->CtrlInterfaceEnabled = FALSE;
    }
}

static NTSTATUS DsOrcaPnpDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    PDSORCA_DEVICE_EXT devExt = DsOrcaLookupAndRefDeviceExt(DeviceObject);
    UCHAR minor = irpSp->MinorFunction;
    NTSTATUS status;

    if (devExt == NULL) {
        return g_PortClsPnp(DeviceObject, Irp);
    }

    if (minor == IRP_MN_QUERY_REMOVE_DEVICE) {
        if (devExt->Mixer.AsioSlot.Initialized &&
            InterlockedCompareExchange(&devExt->Mixer.AsioSlot.ClientOpen, 0, 0) != 0) {
            DsOrcaDevExtRelease(devExt);
            return DsOrcaCompleteIrp(Irp, STATUS_DEVICE_BUSY, 0u);
        }
        DsOrcaDevExtRelease(devExt);
        return g_PortClsPnp(DeviceObject, Irp);
    }

    if (minor == IRP_MN_SURPRISE_REMOVAL) {
        InterlockedExchange(&devExt->UsbEngine.DeviceRemoved, 1);
        DsOrcaAsioNotifySurpriseRemoval(devExt);
        DsOrcaUsbStopAndDrain(&devExt->UsbEngine);
        DsOrcaDisableAsioInterface(devExt);
        DsOrcaDevExtRelease(devExt);
        return g_PortClsPnp(DeviceObject, Irp);
    }

    if (minor == IRP_MN_STOP_DEVICE) {
        DsOrcaAsioNotifySurpriseRemoval(devExt);
        DsOrcaUsbStopAndDrain(&devExt->UsbEngine);
        DsOrcaDisableAsioInterface(devExt);
        if (devExt->UsbInitialized) {
            DsOrcaUsbCleanup(&devExt->UsbEngine);
            devExt->UsbInitialized = FALSE;
        }
        DsOrcaDevExtRelease(devExt);
        return g_PortClsPnp(DeviceObject, Irp);
    }

    if (minor == IRP_MN_REMOVE_DEVICE) {
        InterlockedExchange(&devExt->UsbEngine.DeviceRemoved, 1);
        DsOrcaAsioNotifySurpriseRemoval(devExt);
        DsOrcaUsbStopAndDrain(&devExt->UsbEngine);
        DsOrcaDisableAsioInterface(devExt);
        DsOrcaUnregisterDeviceExt(DeviceObject);

        status = g_PortClsPnp(DeviceObject, Irp);

        DsOrcaDevExtRelease(devExt); /* Lookup reference */
        DsOrcaDevExtRelease(devExt); /* Initial AddDevice reference */
        return status;
    }

    DsOrcaDevExtRelease(devExt);
    return g_PortClsPnp(DeviceObject, Irp);
}

static NTSTATUS DsOrcaPowerDispatch(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Inout_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);

    if (irpSp->MinorFunction == IRP_MN_SET_POWER &&
        irpSp->Parameters.Power.Type == DevicePowerState) {
        PDSORCA_DEVICE_EXT devExt = DsOrcaLookupAndRefDeviceExt(DeviceObject);
        if (devExt != NULL) {
            if (irpSp->Parameters.Power.State.DeviceState != PowerDeviceD0) {
                DsOrcaAsioNotifySurpriseRemoval(devExt);
                if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
                    DsOrcaUsbStopAndDrain(&devExt->UsbEngine);
                }
            } else {
                devExt->UsbEngine.ClockConfigured = FALSE;
                if (devExt->Mixer.AsioSlot.Initialized &&
                    InterlockedCompareExchange(&devExt->Mixer.AsioSlot.ClientOpen, 0, 0) == 0) {
                    InterlockedExchange(&devExt->Mixer.AsioSlot.SurpriseRemoved, 0);
                }
            }
            DsOrcaDevExtRelease(devExt);
        }
    }

    return g_PortClsPower(DeviceObject, Irp);
}

extern "C" NTSTATUS DsOrcaStartDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PRESOURCELIST ResourceList
    )
{
    PDSORCA_DEVICE_EXT devExt;
    NTSTATUS status;
    PPORT portTopo = NULL;
    PPORT portWave = NULL;
    PUNKNOWN miniTopo = NULL;
    PUNKNOWN miniWave = NULL;

    UNREFERENCED_PARAMETER(Irp);

    devExt = DsOrcaLookupAndRefDeviceExt(DeviceObject);
    if (devExt == NULL) {
        return STATUS_NO_SUCH_DEVICE;
    }

    if (devExt->UsbInitialized) {
        DsOrcaUsbCleanup(&devExt->UsbEngine);
        devExt->UsbInitialized = FALSE;
    }

    status = DsOrcaUsbInit(devExt->Pdo, devExt->LowerDo, &devExt->UsbEngine);
    if (!NT_SUCCESS(status)) {
        DsOrcaDevExtRelease(devExt);
        return status;
    }
    devExt->UsbInitialized = TRUE;

    if (devExt->Mixer.CaptureFifoStorage == NULL) {
        status = DsOrcaMixerInit(&devExt->Mixer, &devExt->UsbEngine);
        if (!NT_SUCCESS(status)) {
            DsOrcaUsbCleanup(&devExt->UsbEngine);
            devExt->UsbInitialized = FALSE;
            DsOrcaDevExtRelease(devExt);
            return status;
        }
    }

    devExt->UsbEngine.PullCb = DsOrcaMixerPullRenderFrames;
    devExt->UsbEngine.PushCb = DsOrcaMixerPushCaptureFrames;
    devExt->UsbEngine.BusRestartCb = DsOrcaMixerOnBusRestart;
    devExt->UsbEngine.MixerContext = &devExt->Mixer;

    if (!devExt->SubdevicesRegistered) {
        status = PcNewPort(&portTopo, CLSID_PortTopology);
        if (NT_SUCCESS(status)) {
            status = CreateMiniportTopology_DsOrca(&miniTopo, NULL, NonPagedPool, devExt);
        }
        if (NT_SUCCESS(status)) {
            status = portTopo->Init(DeviceObject, Irp, miniTopo, NULL, ResourceList);
        }
        if (NT_SUCCESS(status)) {
            status = PcRegisterSubdevice(DeviceObject, L"Topology", portTopo);
        }

        if (NT_SUCCESS(status)) {
            status = PcNewPort(&portWave, CLSID_PortWaveRT);
        }
        if (NT_SUCCESS(status)) {
            status = CreateMiniportWaveRT_DsOrca(&miniWave, NULL, NonPagedPool, devExt);
        }
        if (NT_SUCCESS(status)) {
            status = portWave->Init(DeviceObject, Irp, miniWave, NULL, ResourceList);
        }
        if (NT_SUCCESS(status)) {
            status = PcRegisterSubdevice(DeviceObject, L"Wave", portWave);
        }

        if (NT_SUCCESS(status)) {
            status = PcRegisterPhysicalConnection(
                DeviceObject,
                portWave,
                DSORCA_WAVE_PIN_RENDER_BRIDGE,
                portTopo,
                DSORCA_TOPO_PIN_RENDER_IN);
        }
        if (NT_SUCCESS(status)) {
            status = PcRegisterPhysicalConnection(
                DeviceObject,
                portTopo,
                DSORCA_TOPO_PIN_CAPTURE_OUT,
                portWave,
                DSORCA_WAVE_PIN_CAPTURE_BRIDGE);
        }

        if (miniWave != NULL) {
            miniWave->Release();
        }
        if (portWave != NULL) {
            portWave->Release();
        }
        if (miniTopo != NULL) {
            miniTopo->Release();
        }
        if (portTopo != NULL) {
            portTopo->Release();
        }

        if (!NT_SUCCESS(status)) {
            DsOrcaUsbCleanup(&devExt->UsbEngine);
            devExt->UsbInitialized = FALSE;
            DsOrcaDevExtRelease(devExt);
            return status;
        }
        devExt->SubdevicesRegistered = TRUE;
    }

    if (devExt->AsioInterfaceSymLink.Buffer == NULL) {
        UNICODE_STRING refStr;
        RtlInitUnicodeString(&refStr, DSORCA_ASIO_REF_STRING);
        status = IoRegisterDeviceInterface(
            devExt->Pdo,
            &GUID_DEVINTERFACE_DSORCA_ASIO,
            &refStr,
            &devExt->AsioInterfaceSymLink);
        if (!NT_SUCCESS(status)) {
            DsOrcaDevExtRelease(devExt);
            return status;
        }
    }

    if (devExt->CtrlInterfaceSymLink.Buffer == NULL) {
        UNICODE_STRING ctrlRefStr;
        RtlInitUnicodeString(&ctrlRefStr, DSORCA_CTRL_REF_STRING);
        status = IoRegisterDeviceInterface(
            devExt->Pdo,
            &GUID_DEVINTERFACE_DSORCA_CONTROL,
            &ctrlRefStr,
            &devExt->CtrlInterfaceSymLink);
        if (!NT_SUCCESS(status)) {
            DsOrcaDevExtRelease(devExt);
            return status;
        }
    }

    status = DsOrcaAsioInit(devExt);
    if (!NT_SUCCESS(status)) {
        DsOrcaDevExtRelease(devExt);
        return status;
    }

    status = IoSetDeviceInterfaceState(&devExt->AsioInterfaceSymLink, TRUE);
    if (NT_SUCCESS(status)) {
        devExt->AsioInterfaceEnabled = TRUE;
    }

    if (NT_SUCCESS(status)) {
        NTSTATUS ctrlStatus = IoSetDeviceInterfaceState(&devExt->CtrlInterfaceSymLink, TRUE);
        if (NT_SUCCESS(ctrlStatus)) {
            devExt->CtrlInterfaceEnabled = TRUE;
        }
    }

    DsOrcaDevExtRelease(devExt);
    return status;
}

extern "C" NTSTATUS DsOrcaAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject
    )
{
    PDEVICE_OBJECT prevHead;
    PDEVICE_OBJECT lowerTop;
    PDEVICE_OBJECT fdo;
    PDSORCA_DEVICE_EXT devExt;
    NTSTATUS status;

    if (DriverObject == NULL || PhysicalDeviceObject == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (!DsOrcaHasFreeAdapterSlot()) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    prevHead = DriverObject->DeviceObject;
    lowerTop = IoGetAttachedDeviceReference(PhysicalDeviceObject);
    if (lowerTop == NULL) {
        return STATUS_NO_SUCH_DEVICE;
    }

    devExt = (PDSORCA_DEVICE_EXT)DsOrcaAllocNonPaged(sizeof(DSORCA_DEVICE_EXT));
    if (devExt == NULL) {
        ObDereferenceObject(lowerTop);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(devExt, sizeof(DSORCA_DEVICE_EXT));
    devExt->RefCount = 1;
    devExt->Pdo = PhysicalDeviceObject;
    devExt->LowerDo = lowerTop;
    devExt->LowerDoRef = lowerTop;

    status = PcAddAdapterDevice(
        DriverObject,
        PhysicalDeviceObject,
        (PCPFNSTARTDEVICE)DsOrcaStartDevice,
        DSORCA_MAX_PC_OBJECTS,
        0u);
    if (!NT_SUCCESS(status)) {
        DsOrcaDevExtRelease(devExt);
        return status;
    }

    fdo = DriverObject->DeviceObject;
    if (fdo == NULL || fdo == prevHead) {
        DsOrcaDevExtRelease(devExt);
        return STATUS_UNSUCCESSFUL;
    }
    devExt->Fdo = fdo;

    status = DsOrcaRegisterDeviceExt(fdo, devExt);
    if (!NT_SUCCESS(status)) {
        DsOrcaDevExtRelease(devExt);
        return status;
    }

    return STATUS_SUCCESS;
}

extern "C" NTSTATUS DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    NTSTATUS status;

    ExInitializeDriverRuntime(DrvRtPoolNxOptIn);
    KeInitializeSpinLock(&g_DsOrcaDevTableLock);
    RtlZeroMemory(g_DsOrcaDevTable, sizeof(g_DsOrcaDevTable));

    status = PcInitializeAdapterDriver(
        DriverObject,
        RegistryPath,
        (PDRIVER_ADD_DEVICE)DsOrcaAddDevice);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    g_PortClsCreate        = DriverObject->MajorFunction[IRP_MJ_CREATE];
    g_PortClsCleanup       = DriverObject->MajorFunction[IRP_MJ_CLEANUP];
    g_PortClsClose         = DriverObject->MajorFunction[IRP_MJ_CLOSE];
    g_PortClsDeviceControl = DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL];
    g_PortClsPnp           = DriverObject->MajorFunction[IRP_MJ_PNP];
    g_PortClsPower         = DriverObject->MajorFunction[IRP_MJ_POWER];

    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DsOrcaCreateDispatch;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = DsOrcaCleanupDispatch;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DsOrcaCloseDispatch;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = DsOrcaDeviceControlDispatch;
    DriverObject->MajorFunction[IRP_MJ_PNP]            = DsOrcaPnpDispatch;
    DriverObject->MajorFunction[IRP_MJ_POWER]          = DsOrcaPowerDispatch;

    return STATUS_SUCCESS;
}
