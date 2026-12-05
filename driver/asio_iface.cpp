#include <ntifs.h>
#include "driver/driver.h"

extern "C" {
NTKERNELAPI NTSTATUS NTAPI PsAcquireProcessExitSynchronization(
    _In_ PEPROCESS Process
    );

NTKERNELAPI VOID NTAPI PsReleaseProcessExitSynchronization(
    _In_ PEPROCESS Process
    );
}

static NTSTATUS DsOrcaAsioCompleteIrp(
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

static BOOLEAN DsOrcaDeviceIsRemovedLocked(
    _In_ const DSORCA_DEVICE_EXT* DevExt
    )
{
    return (InterlockedCompareExchange((volatile LONG*)&DevExt->UsbEngine.DeviceRemoved, 0, 0) != 0 ||
            !DevExt->UsbInitialized)
        ? TRUE
        : FALSE;
}

static BOOLEAN DsOrcaAsioIsRemovedLocked(
    _In_ const DSORCA_DEVICE_EXT* DevExt
    )
{
    return (DsOrcaDeviceIsRemovedLocked(DevExt) ||
            InterlockedCompareExchange((volatile LONG*)&DevExt->Mixer.AsioSlot.SurpriseRemoved, 0, 0) != 0)
        ? TRUE
        : FALSE;
}

static BOOLEAN DsOrcaAsioIsValidBufferSamples(
    _In_ ULONG BufferSamples
    )
{
    if (BufferSamples < DSORCA_MIN_BUFFER_SAMPLES ||
        BufferSamples > DSORCA_MAX_BUFFER_SAMPLES) {
        return FALSE;
    }
    return ((BufferSamples & (BufferSamples - 1u)) == 0u) ? TRUE : FALSE;
}

static ULONG DsOrcaAsioCalcOutputLatencySamples(
    _In_ ULONG SampleRate
    )
{
    ULONG rate = (SampleRate != 0u) ? SampleRate : DSORCA_DEFAULT_SAMPLE_RATE;
    return (rate * DSORCA_URB_RING_DEPTH) / 1000u;
}

static ULONG DsOrcaAsioCalcInputLatencySamples(
    _In_ ULONG SampleRate
    )
{
    ULONG rate = (SampleRate != 0u) ? SampleRate : DSORCA_DEFAULT_SAMPLE_RATE;
    ULONG ringDepthFrames = ((rate * DSORCA_URB_RING_DEPTH) + 999u) / 1000u;
    ULONG fifoCap = ringDepthFrames * 6u;

    if (fifoCap < 2048u) {
        fifoCap = 2048u;
    }
    if (fifoCap > DSORCA_CAPTURE_FIFO_MAX_FRAMES) {
        fifoCap = DSORCA_CAPTURE_FIFO_MAX_FRAMES;
    }
    return ((rate * DSORCA_URB_RING_DEPTH) / 1000u) + (fifoCap / 2u);
}

static __inline BOOLEAN DsOrcaIs32BitClient(
    _In_opt_ PIRP Irp
    )
{
#ifdef _WIN64
    return IoIs32bitProcess(Irp);
#else
    UNREFERENCED_PARAMETER(Irp);
    return TRUE;
#endif
}

static NTSTATUS DsOrcaAsioMapMdlToUserMode(
    _In_ PMDL Mdl,
    _Out_ PVOID* OutUserAddress
    )
{
    PVOID mapped = NULL;
    NTSTATUS status = STATUS_SUCCESS;

    *OutUserAddress = NULL;

    __try {
        mapped = MmMapLockedPagesSpecifyCache(
            Mdl,
            UserMode,
            MmCached,
            NULL,
            FALSE,
            NormalPagePriority | ExDefaultMdlProtection);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        status = GetExceptionCode();
        if (NT_SUCCESS(status)) {
            status = STATUS_INSUFFICIENT_RESOURCES;
        }
        mapped = NULL;
    }

    if (!NT_SUCCESS(status)) {
        return status;
    }
    if (mapped == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *OutUserAddress = mapped;
    return STATUS_SUCCESS;
}

static VOID DsOrcaAsioUnmapUserMdl(
    _In_opt_ PVOID UserAddress,
    _In_opt_ PMDL Mdl,
    _In_opt_ PEPROCESS OwningProcess
    )
{
    KAPC_STATE apcState;
    BOOLEAN attached = FALSE;
    BOOLEAN exitSyncHeld = FALSE;
    BOOLEAN canUnmap = TRUE;

    if (UserAddress == NULL || Mdl == NULL) {
        return;
    }

    if (OwningProcess != NULL && PsGetCurrentProcess() != OwningProcess) {
        if (NT_SUCCESS(PsAcquireProcessExitSynchronization(OwningProcess))) {
            exitSyncHeld = TRUE;
            KeStackAttachProcess((PRKPROCESS)OwningProcess, &apcState);
            attached = TRUE;
        } else {
            /* Owning process is exiting / address space is being or has been torn down. */
            canUnmap = FALSE;
        }
    }

    if (canUnmap) {
        MmUnmapLockedPages(UserAddress, Mdl);
    }

    if (attached) {
        KeUnstackDetachProcess(&apcState);
    }
    if (exitSyncHeld) {
        PsReleaseProcessExitSynchronization(OwningProcess);
    }
}

/* Must be called with AsioSlot.Mutex held at PASSIVE_LEVEL. */
static VOID DsOrcaAsioReleaseResourcesLocked(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    )
{
    PDSORCA_ENGINE_MIXER mixer = &DevExt->Mixer;
    PDSORCA_ASIO_SLOT asio = &mixer->AsioSlot;
    KIRQL oldIrql;
    PVOID userAddr = NULL;
    PMDL mdl = NULL;
    PVOID sharedBlock = NULL;
    PEPROCESS owningProc = NULL;
    PKEVENT switchEvt = NULL;

    /* Detach shared buffers from the DISPATCH_LEVEL mixer before unmapping or freeing. */
    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    asio->Active = 0;
    asio->BuffersPrepared = 0;
    if (asio->SharedHeader != NULL) {
        asio->SharedHeader->device_alive = 0u;
        KeMemoryBarrier();
    }

    userAddr = asio->UserMappedAddress;
    mdl = asio->SharedMdl;
    sharedBlock = asio->SharedBlock;
    owningProc = asio->OwningProcess;
    switchEvt = asio->SwitchEvent;

    asio->UserMappedAddress = NULL;
    asio->SharedMdl = NULL;
    asio->SharedBlock = NULL;
    asio->SharedBlockBytes = 0u;
    asio->SharedHeader = NULL;
    asio->OwningProcess = NULL;
    asio->SwitchEvent = NULL;
    asio->BufferSamples = 0u;
    asio->FrameCursor = 0u;
    asio->KernelHalf = 0u;
    asio->SamplePosition = 0ULL;
    RtlZeroMemory(asio->InCh, sizeof(asio->InCh));
    RtlZeroMemory(asio->OutCh, sizeof(asio->OutCh));
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    if (asio->StreamAcquired) {
        asio->StreamAcquired = FALSE;
        DsOrcaUsbReleaseStream(&DevExt->UsbEngine, TRUE);
    }

    DsOrcaAsioUnmapUserMdl(userAddr, mdl, owningProc);

    if (mdl != NULL) {
        IoFreeMdl(mdl);
    }
    if (sharedBlock != NULL) {
        ExFreePoolWithTag(sharedBlock, DSORCA_POOL_TAG);
    }
    if (switchEvt != NULL) {
        ObDereferenceObject(switchEvt);
    }
    if (owningProc != NULL) {
        ObDereferenceObject(owningProc);
    }
}

static NTSTATUS DsOrcaAsioIoctlGetCaps(
    _In_ PDSORCA_DEVICE_EXT DevExt,
    _In_ ULONG OutLen,
    _Out_opt_ PVOID SysBuf,
    _Out_ PULONG_PTR OutInfo
    )
{
    DSORCA_CAPS* caps;
    ULONG count;
    ULONG i;
    ULONG rate;

    *OutInfo = 0u;
    if (OutLen < sizeof(DSORCA_CAPS) || SysBuf == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    caps = (DSORCA_CAPS*)SysBuf;
    RtlZeroMemory(caps, sizeof(*caps));

    count = DevExt->UsbEngine.NumSupportedRates;
    if (count > DSORCA_MAX_SAMPLE_RATES) {
        count = DSORCA_MAX_SAMPLE_RATES;
    }
    if (count == 0u) {
        caps->num_sample_rates = 1u;
        caps->sample_rates[0] = DSORCA_DEFAULT_SAMPLE_RATE;
    } else {
        caps->num_sample_rates = count;
        for (i = 0u; i < count; ++i) {
            caps->sample_rates[i] = DevExt->UsbEngine.SupportedRates[i];
        }
    }

    rate = DevExt->UsbEngine.ActiveSampleRate;
    if (rate == 0u) {
        rate = DSORCA_DEFAULT_SAMPLE_RATE;
    }

    ULONG safeExtra = (InterlockedCompareExchange(&DevExt->UsbEngine.SafeModeEnabled, 0, 0) != 0)
        ? ((rate * (DSORCA_URB_RING_MAX_DEPTH - DSORCA_URB_RING_NORMAL_DEPTH) + 999u) / 1000u)
        : 0u;

    caps->input_channels = DSORCA_NUM_IN_CHANNELS;
    caps->output_channels = DSORCA_NUM_OUT_CHANNELS;
    caps->min_buffer_samples = DSORCA_MIN_BUFFER_SAMPLES;
    caps->max_buffer_samples = DSORCA_MAX_BUFFER_SAMPLES;
    caps->preferred_buffer_samples = DSORCA_DEFAULT_BUFFER_SAMPLES;
    caps->buffer_granularity = -1;
    caps->input_latency_samples = DsOrcaAsioCalcInputLatencySamples(rate) + safeExtra;
    caps->output_latency_samples = DsOrcaAsioCalcOutputLatencySamples(rate) + safeExtra;

    *OutInfo = sizeof(DSORCA_CAPS);
    return STATUS_SUCCESS;
}

static NTSTATUS DsOrcaAsioIoctlSetSampleRate(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ ULONG InLen,
    _In_opt_ PVOID SysBuf,
    _Out_ PULONG_PTR OutInfo
    )
{
    DSORCA_ASIO_SLOT* asio = &DevExt->Mixer.AsioSlot;
    DSORCA_SET_RATE_REQ req;
    NTSTATUS status;

    *OutInfo = 0u;
    if (InLen < sizeof(DSORCA_SET_RATE_REQ) || SysBuf == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (asio->Active != 0) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    req = *(const DSORCA_SET_RATE_REQ*)SysBuf;
    status = DsOrcaUsbSetSampleRate(&DevExt->UsbEngine, req.sample_rate);
    if (status == STATUS_DEVICE_NOT_CONNECTED ||
        status == STATUS_NO_SUCH_DEVICE ||
        status == STATUS_DEVICE_REMOVED) {
        InterlockedExchange(&asio->SurpriseRemoved, 1);
        return STATUS_DEVICE_REMOVED;
    }
    if (NT_SUCCESS(status)) {
        DsOrcaMixerOnHardwareRateChanged(&DevExt->Mixer, DevExt->UsbEngine.ActiveSampleRate);
    }

    return status;
}

static NTSTATUS DsOrcaAsioIoctlPrepareBuffers(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp,
    _In_ ULONG InLen,
    _In_ ULONG OutLen,
    _Inout_opt_ PVOID SysBuf,
    _Out_ PULONG_PTR OutInfo
    )
{
    PDSORCA_ENGINE_MIXER mixer = &DevExt->Mixer;
    PDSORCA_ASIO_SLOT asio = &mixer->AsioSlot;
    DSORCA_PREPARE_REQ req;
    DSORCA_PREPARE_RESP* resp;
    ULONG bufSamples;
    ULONG planesOffset;
    ULONG planeBytes;
    SIZE_T rawBytes;
    SIZE_T allocBytes;
    HANDLE evtHandle;
    PKEVENT switchEvent = NULL;
    PVOID sharedBlock = NULL;
    PMDL mdl = NULL;
    PVOID userAddr = NULL;
    PEPROCESS owningProc = NULL;
    DSORCA_SHARED_HEADER* hdr;
    PUCHAR planesBase;
    ULONG ch;
    ULONG half;
    KIRQL oldIrql;
    NTSTATUS status;

    *OutInfo = 0u;
    if (InLen < sizeof(DSORCA_PREPARE_REQ) || SysBuf == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    if (OutLen < sizeof(DSORCA_PREPARE_RESP)) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    if (asio->Active != 0 || asio->BuffersPrepared != 0) {
        return STATUS_DEVICE_BUSY;
    }

    req = *(const DSORCA_PREPARE_REQ*)SysBuf;
    bufSamples = req.buffer_samples;
    if (!DsOrcaAsioIsValidBufferSamples(bufSamples) || req.event_handle == 0ULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (DsOrcaIs32BitClient(Irp) && (req.event_handle >> 32u) != 0ULL) {
        return STATUS_INVALID_HANDLE;
    }

    evtHandle = (HANDLE)(ULONG_PTR)req.event_handle;
    status = ObReferenceObjectByHandle(
        evtHandle,
        EVENT_MODIFY_STATE,
        *ExEventObjectType,
        UserMode,
        (PVOID*)&switchEvent,
        NULL);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    planesOffset = (ULONG)sizeof(DSORCA_SHARED_HEADER);
    planeBytes = bufSamples * (ULONG)sizeof(INT32);
    rawBytes = (SIZE_T)planesOffset + ((SIZE_T)DSORCA_TOTAL_PLANES * (SIZE_T)planeBytes);
    allocBytes = ROUND_TO_PAGES(rawBytes);

    /* >= PAGE_SIZE allocations are page-aligned so UserMode mapping cannot expose adjacent kernel pool. */
    sharedBlock = DsOrcaAllocNonPaged(allocBytes);
    if (sharedBlock == NULL) {
        ObDereferenceObject(switchEvent);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    if (((ULONG_PTR)sharedBlock & (PAGE_SIZE - 1u)) != 0u) {
        ExFreePoolWithTag(sharedBlock, DSORCA_POOL_TAG);
        ObDereferenceObject(switchEvent);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(sharedBlock, allocBytes);

    mdl = IoAllocateMdl(sharedBlock, (ULONG)allocBytes, FALSE, FALSE, NULL);
    if (mdl == NULL) {
        ExFreePoolWithTag(sharedBlock, DSORCA_POOL_TAG);
        ObDereferenceObject(switchEvent);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    MmBuildMdlForNonPagedPool(mdl);

    status = DsOrcaAsioMapMdlToUserMode(mdl, &userAddr);
    if (!NT_SUCCESS(status)) {
        IoFreeMdl(mdl);
        ExFreePoolWithTag(sharedBlock, DSORCA_POOL_TAG);
        ObDereferenceObject(switchEvent);
        return status;
    }

    if (DsOrcaIs32BitClient(Irp) && ((ULONG_PTR)userAddr > 0xFFFFFFFFULL)) {
        MmUnmapLockedPages(userAddr, mdl);
        IoFreeMdl(mdl);
        ExFreePoolWithTag(sharedBlock, DSORCA_POOL_TAG);
        ObDereferenceObject(switchEvent);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    owningProc = PsGetCurrentProcess();
    ObReferenceObject(owningProc);

    hdr = (DSORCA_SHARED_HEADER*)sharedBlock;
    hdr->sample_position = 0ULL;
    hdr->qpc_timestamp = (uint64_t)KeQueryPerformanceCounter(NULL).QuadPart;
    hdr->active_buffer_index = 0u;
    hdr->device_alive = 1u;
    hdr->xrun_count = (uint32_t)InterlockedCompareExchange(&DevExt->UsbEngine.XrunCount, 0, 0);
    hdr->buffer_samples = bufSamples;

    planesBase = (PUCHAR)sharedBlock + planesOffset;

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (DsOrcaAsioIsRemovedLocked(DevExt)) {
        KeReleaseSpinLock(&mixer->Lock, oldIrql);
        DsOrcaAsioUnmapUserMdl(userAddr, mdl, owningProc);
        IoFreeMdl(mdl);
        ExFreePoolWithTag(sharedBlock, DSORCA_POOL_TAG);
        ObDereferenceObject(switchEvent);
        ObDereferenceObject(owningProc);
        return STATUS_DEVICE_REMOVED;
    }

    for (ch = 0u; ch < DSORCA_NUM_IN_CHANNELS; ++ch) {
        for (half = 0u; half < DSORCA_NUM_HALF_BUFFERS; ++half) {
            ULONG planeIdx = DSORCA_PLANE_IN(ch, half);
            asio->InCh[ch][half] = (INT32*)(planesBase + ((SIZE_T)planeIdx * (SIZE_T)planeBytes));
        }
    }
    for (ch = 0u; ch < DSORCA_NUM_OUT_CHANNELS; ++ch) {
        for (half = 0u; half < DSORCA_NUM_HALF_BUFFERS; ++half) {
            ULONG planeIdx = DSORCA_PLANE_OUT(ch, half);
            asio->OutCh[ch][half] = (INT32*)(planesBase + ((SIZE_T)planeIdx * (SIZE_T)planeBytes));
        }
    }

    asio->BufferSamples = bufSamples;
    asio->FrameCursor = 0u;
    asio->KernelHalf = 0u;
    asio->SamplePosition = 0ULL;
    asio->SharedHeader = hdr;
    asio->SharedBlock = sharedBlock;
    asio->SharedBlockBytes = allocBytes;
    asio->SharedMdl = mdl;
    asio->UserMappedAddress = userAddr;
    asio->OwningProcess = owningProc;
    asio->SwitchEvent = switchEvent;
    asio->Active = 0;
    asio->BuffersPrepared = 1;
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    resp = (DSORCA_PREPARE_RESP*)SysBuf;
    RtlZeroMemory(resp, sizeof(*resp));
    resp->shared_base = (uint64_t)(ULONG_PTR)userAddr;
    resp->mapped_bytes = (uint32_t)allocBytes;
    resp->planes_offset = planesOffset;
    resp->plane_bytes = planeBytes;
    resp->buffer_samples = bufSamples;

    *OutInfo = sizeof(DSORCA_PREPARE_RESP);
    return STATUS_SUCCESS;
}

static NTSTATUS DsOrcaAsioIoctlStart(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    )
{
    PDSORCA_ENGINE_MIXER mixer = &DevExt->Mixer;
    PDSORCA_ASIO_SLOT asio = &mixer->AsioSlot;
    BOOLEAN isHotStart;
    KIRQL oldIrql;
    NTSTATUS status;

    if (asio->BuffersPrepared == 0 ||
        asio->SharedHeader == NULL ||
        asio->SwitchEvent == NULL ||
        asio->BufferSamples == 0u) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    if (asio->Active != 0 && asio->StreamAcquired) {
        return STATUS_SUCCESS;
    }

    isHotStart = (InterlockedCompareExchange(&DevExt->UsbEngine.IsochRunning, 0, 0) != 0)
        ? TRUE
        : FALSE;

    if (!asio->StreamAcquired) {
        status = DsOrcaUsbAcquireStream(&DevExt->UsbEngine, 0u, TRUE, NULL);
        if (!NT_SUCCESS(status)) {
            if (status == STATUS_DEVICE_NOT_CONNECTED ||
                status == STATUS_NO_SUCH_DEVICE ||
                status == STATUS_DEVICE_REMOVED) {
                InterlockedExchange(&asio->SurpriseRemoved, 1);
                return STATUS_DEVICE_REMOVED;
            }
            return status;
        }
        asio->StreamAcquired = TRUE;
    }

    DsOrcaMixerResetCaptureFifoForAsio(mixer, isHotStart);
    DsOrcaMixerOnHardwareRateChanged(mixer, DevExt->UsbEngine.ActiveSampleRate);

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (DsOrcaAsioIsRemovedLocked(DevExt)) {
        KeReleaseSpinLock(&mixer->Lock, oldIrql);
        if (asio->StreamAcquired) {
            asio->StreamAcquired = FALSE;
            DsOrcaUsbReleaseStream(&DevExt->UsbEngine, TRUE);
        }
        return STATUS_DEVICE_REMOVED;
    }

    asio->FrameCursor = 0u;
    asio->KernelHalf = 0u;
    asio->SamplePosition = 0ULL;

    asio->SharedHeader->sample_position = 0ULL;
    asio->SharedHeader->qpc_timestamp = (uint64_t)KeQueryPerformanceCounter(NULL).QuadPart;
    asio->SharedHeader->active_buffer_index = 0u;
    asio->SharedHeader->device_alive = 1u;
    asio->SharedHeader->xrun_count =
        (uint32_t)InterlockedCompareExchange(&DevExt->UsbEngine.XrunCount, 0, 0);

    KeClearEvent(asio->SwitchEvent);
    KeMemoryBarrier();
    asio->Active = 1;
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    return STATUS_SUCCESS;
}

static NTSTATUS DsOrcaAsioIoctlStop(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    )
{
    PDSORCA_ENGINE_MIXER mixer = &DevExt->Mixer;
    PDSORCA_ASIO_SLOT asio = &mixer->AsioSlot;
    KIRQL oldIrql;

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    asio->Active = 0;
    asio->FrameCursor = 0u;
    asio->KernelHalf = 0u;
    if (asio->SharedBlock != NULL && asio->SharedBlockBytes > sizeof(DSORCA_SHARED_HEADER)) {
        RtlZeroMemory(
            (PUCHAR)asio->SharedBlock + sizeof(DSORCA_SHARED_HEADER),
            asio->SharedBlockBytes - sizeof(DSORCA_SHARED_HEADER));
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    if (asio->StreamAcquired) {
        asio->StreamAcquired = FALSE;
        DsOrcaUsbReleaseStream(&DevExt->UsbEngine, TRUE);
    }

    return STATUS_SUCCESS;
}

static NTSTATUS DsOrcaAsioIoctlGetStatus(
    _In_ PDSORCA_DEVICE_EXT DevExt,
    _In_ ULONG OutLen,
    _Out_opt_ PVOID SysBuf,
    _Out_ PULONG_PTR OutInfo
    )
{
    PDSORCA_ENGINE_MIXER mixer = &DevExt->Mixer;
    const DSORCA_ASIO_SLOT* asio = &mixer->AsioSlot;
    DSORCA_STATUS* st;
    KIRQL oldIrql;

    *OutInfo = 0u;
    if (OutLen < sizeof(DSORCA_STATUS) || SysBuf == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    st = (DSORCA_STATUS*)SysBuf;
    RtlZeroMemory(st, sizeof(*st));

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    st->connected = DsOrcaDeviceIsRemovedLocked(DevExt) ? 0u : 1u;
    st->streaming = (asio->Active != 0) ? 1u : 0u;
    st->sample_rate = DevExt->UsbEngine.ActiveSampleRate;
    st->buffer_samples = asio->BufferSamples;
    st->xrun_count = (uint32_t)InterlockedCompareExchange(&DevExt->UsbEngine.XrunCount, 0, 0);
    st->wavert_active = (mixer->WaveRtRender.Active != 0 || mixer->WaveRtCapture.Active != 0)
        ? 1u
        : 0u;
    st->sample_position = asio->SamplePosition;
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    *OutInfo = sizeof(DSORCA_STATUS);
    return STATUS_SUCCESS;
}

extern "C" NTSTATUS DsOrcaAsioInit(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    )
{
    PDSORCA_ASIO_SLOT asio;

    if (DevExt == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    asio = &DevExt->Mixer.AsioSlot;
    if (!asio->Initialized) {
        KeInitializeMutex(&asio->Mutex, 0u);
        asio->Initialized = TRUE;
    }

    if (InterlockedCompareExchange(&asio->ClientOpen, 0, 0) == 0) {
        InterlockedExchange(&asio->SurpriseRemoved, 0);
    }

    return STATUS_SUCCESS;
}

extern "C" NTSTATUS DsOrcaAsioHandleCreate(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp;
    PFILE_OBJECT fileObj;
    PDSORCA_ASIO_SLOT asio;

    if (Irp == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    irpSp = IoGetCurrentIrpStackLocation(Irp);
    fileObj = irpSp->FileObject;
    if (DevExt == NULL || fileObj == NULL) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0u);
    }

    if ((irpSp->Parameters.Create.Options & FILE_DIRECTORY_FILE) != 0u) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_NOT_A_DIRECTORY, 0u);
    }

    asio = &DevExt->Mixer.AsioSlot;
    if (!asio->Initialized || !DevExt->UsbInitialized || !DevExt->AsioInterfaceEnabled) {
        NTSTATUS notReadyStatus = (InterlockedCompareExchange(&DevExt->UsbEngine.DeviceRemoved, 0, 0) != 0)
            ? STATUS_DEVICE_REMOVED
            : STATUS_DEVICE_NOT_READY;
        return DsOrcaAsioCompleteIrp(Irp, notReadyStatus, 0u);
    }

    if (InterlockedCompareExchange(&DevExt->UsbEngine.DeviceRemoved, 0, 0) != 0) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_DEVICE_REMOVED, 0u);
    }

    if (InterlockedCompareExchange(&asio->ClientOpen, 1, 0) != 0) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_DEVICE_BUSY, 0u);
    }

    DsOrcaDevExtAddRef(DevExt);
    fileObj->FsContext2 = DevExt;

    KeWaitForSingleObject(&asio->Mutex, Executive, KernelMode, FALSE, NULL);
    if (InterlockedCompareExchange(&DevExt->UsbEngine.DeviceRemoved, 0, 0) != 0 ||
        !DevExt->UsbInitialized ||
        !DevExt->AsioInterfaceEnabled) {
        KeReleaseMutex(&asio->Mutex, FALSE);
        fileObj->FsContext2 = NULL;
        DsOrcaDevExtRelease(DevExt);
        InterlockedExchange(&asio->ClientOpen, 0);
        return DsOrcaAsioCompleteIrp(Irp, STATUS_DEVICE_REMOVED, 0u);
    }

    InterlockedExchange(&asio->SurpriseRemoved, 0);
    asio->OwningFileObject = fileObj;
    asio->ClientPid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
    asio->ClientBits = DsOrcaIs32BitClient(Irp) ? 32u : 64u;
    RtlZeroMemory(asio->ClientName, sizeof(asio->ClientName));
    RtlCopyMemory(asio->ClientName, L"ASIO Host", sizeof(L"ASIO Host"));
    fileObj->FsContext = (PVOID)(ULONG_PTR)DSORCA_ASIO_FILE_MAGIC;
    KeReleaseMutex(&asio->Mutex, FALSE);

    return DsOrcaAsioCompleteIrp(Irp, STATUS_SUCCESS, FILE_OPENED);
}

static VOID DsOrcaAsioResetSlotLocked(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    )
{
    PDSORCA_ASIO_SLOT asio = &DevExt->Mixer.AsioSlot;

    DsOrcaAsioReleaseResourcesLocked(DevExt);
    asio->OwningFileObject = NULL;
    asio->ClientPid = 0u;
    asio->ClientBits = 0u;
    RtlZeroMemory(asio->ClientName, sizeof(asio->ClientName));
    InterlockedExchange(&asio->SurpriseRemoved, 0);
}

extern "C" NTSTATUS DsOrcaAsioHandleCleanup(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp;
    PFILE_OBJECT fileObj;
    PDSORCA_ASIO_SLOT asio;

    if (Irp == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (DevExt == NULL) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_SUCCESS, 0u);
    }

    irpSp = IoGetCurrentIrpStackLocation(Irp);
    fileObj = irpSp->FileObject;
    asio = &DevExt->Mixer.AsioSlot;

    if (!asio->Initialized) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_SUCCESS, 0u);
    }

    KeWaitForSingleObject(&asio->Mutex, Executive, KernelMode, FALSE, NULL);
    if (fileObj == NULL || asio->OwningFileObject == fileObj) {
        DsOrcaAsioResetSlotLocked(DevExt);
        KeReleaseMutex(&asio->Mutex, FALSE);

        /* Release ownership only after buffers/event/stream teardown is 100% finished. */
        InterlockedExchange(&asio->ClientOpen, 0);
    } else {
        KeReleaseMutex(&asio->Mutex, FALSE);
    }

    /* Leave FileObject->FsContext tagged so IRP_MJ_CLOSE bypasses PortCls cleanly. */
    return DsOrcaAsioCompleteIrp(Irp, STATUS_SUCCESS, 0u);
}

static NTSTATUS DsOrcaAsioIoctlGetDeviceInfo(
    _In_ PDSORCA_DEVICE_EXT DevExt,
    _In_ ULONG OutLen,
    _Out_opt_ PVOID SysBuf,
    _Out_ PULONG_PTR OutInfo
    )
{
    DSORCA_DEVICE_INFO* info;
    const DSORCA_USB_ENGINE* usb = &DevExt->UsbEngine;
    const DSORCA_ASIO_SLOT* asio = &DevExt->Mixer.AsioSlot;
    ULONG safeMode;

    *OutInfo = 0u;
    if (OutLen < sizeof(DSORCA_DEVICE_INFO) || SysBuf == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    info = (DSORCA_DEVICE_INFO*)SysBuf;
    RtlZeroMemory(info, sizeof(DSORCA_DEVICE_INFO));

    safeMode = (InterlockedCompareExchange((volatile LONG*)&usb->SafeModeEnabled, 0, 0) != 0) ? 1u : 0u;
    info->vendor_id = usb->VendorId;
    info->product_id = usb->ProductId;
    info->bcd_device = usb->BcdDevice;
    info->usb_speed_high = 1u;
    info->driver_version_packed = DSORCA_DRIVER_VERSION_PACKED;
    info->safe_mode_enabled = safeMode;
    info->asio_client_open = (InterlockedCompareExchange((volatile LONG*)&asio->ClientOpen, 0, 0) != 0) ? 1u : 0u;
    info->asio_streaming = (InterlockedCompareExchange((volatile LONG*)&asio->Active, 0, 0) != 0) ? 1u : 0u;
    info->asio_client_pid = asio->ClientPid;
    info->asio_client_bits = asio->ClientBits;
    info->wavert_render_active = (InterlockedCompareExchange((volatile LONG*)&DevExt->Mixer.WaveRtRender.Active, 0, 0) != 0) ? 1u : 0u;
    info->wavert_capture_active = (InterlockedCompareExchange((volatile LONG*)&DevExt->Mixer.WaveRtCapture.Active, 0, 0) != 0) ? 1u : 0u;

    RtlCopyMemory(info->manufacturer, usb->ManufacturerStr, sizeof(info->manufacturer));
    RtlCopyMemory(info->product, usb->ProductStr, sizeof(info->product));
    RtlCopyMemory(info->serial_number, usb->SerialNumberStr, sizeof(info->serial_number));
    RtlCopyMemory(info->asio_client_name, asio->ClientName, sizeof(info->asio_client_name));

    *OutInfo = sizeof(DSORCA_DEVICE_INFO);
    return STATUS_SUCCESS;
}

static NTSTATUS DsOrcaAsioIoctlSetSafeMode(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ ULONG InLen,
    _In_opt_ PVOID SysBuf,
    _Out_ PULONG_PTR OutInfo
    )
{
    const DSORCA_SAFE_MODE_REQ* req;

    *OutInfo = 0u;
    if (InLen < sizeof(DSORCA_SAFE_MODE_REQ) || SysBuf == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    req = (const DSORCA_SAFE_MODE_REQ*)SysBuf;
    InterlockedExchange(&DevExt->UsbEngine.SafeModeEnabled, req->safe_mode_enabled ? 1 : 0);
    return STATUS_SUCCESS;
}

static NTSTATUS DsOrcaAsioIoctlSetAsioClientInfo(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ ULONG InLen,
    _In_opt_ PVOID SysBuf,
    _Out_ PULONG_PTR OutInfo
    )
{
    const DSORCA_ASIO_CLIENT_INFO_REQ* req;
    DSORCA_ASIO_SLOT* asio = &DevExt->Mixer.AsioSlot;

    *OutInfo = 0u;
    if (InLen < sizeof(DSORCA_ASIO_CLIENT_INFO_REQ) || SysBuf == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    req = (const DSORCA_ASIO_CLIENT_INFO_REQ*)SysBuf;
    RtlCopyMemory(asio->ClientName, req->client_name, sizeof(asio->ClientName));
    asio->ClientName[RTL_NUMBER_OF(asio->ClientName) - 1u] = L'\0';
    return STATUS_SUCCESS;
}

static NTSTATUS DsOrcaAsioIoctlResetXruns(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _Out_ PULONG_PTR OutInfo
    )
{
    *OutInfo = 0u;
    InterlockedExchange(&DevExt->UsbEngine.XrunCount, 0);
    return STATUS_SUCCESS;
}

extern "C" NTSTATUS DsOrcaAsioHandleIoctl(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp;
    PDSORCA_ASIO_SLOT asio;
    ULONG code;
    ULONG inLen;
    ULONG outLen;
    PVOID sysBuf;
    ULONG_PTR info = 0u;
    NTSTATUS status;

    if (Irp == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (DevExt == NULL) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_DEVICE_REMOVED, 0u);
    }

    irpSp = IoGetCurrentIrpStackLocation(Irp);
    asio = &DevExt->Mixer.AsioSlot;
    if (!asio->Initialized) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_INVALID_DEVICE_STATE, 0u);
    }

    code = irpSp->Parameters.DeviceIoControl.IoControlCode;
    inLen = irpSp->Parameters.DeviceIoControl.InputBufferLength;
    outLen = irpSp->Parameters.DeviceIoControl.OutputBufferLength;
    sysBuf = Irp->AssociatedIrp.SystemBuffer;

    KeWaitForSingleObject(&asio->Mutex, Executive, KernelMode, FALSE, NULL);

    if (irpSp->FileObject == NULL || asio->OwningFileObject != irpSp->FileObject) {
        KeReleaseMutex(&asio->Mutex, FALSE);
        return DsOrcaAsioCompleteIrp(Irp, STATUS_ACCESS_DENIED, 0u);
    }

    if (DsOrcaAsioIsRemovedLocked(DevExt)) {
        if (code == IOCTL_DSORCA_STOP) {
            (VOID)DsOrcaAsioIoctlStop(DevExt);
        } else if (code == IOCTL_DSORCA_RELEASE_BUFFERS) {
            DsOrcaAsioReleaseResourcesLocked(DevExt);
        }
        KeReleaseMutex(&asio->Mutex, FALSE);
        return DsOrcaAsioCompleteIrp(Irp, STATUS_DEVICE_REMOVED, 0u);
    }

    switch (code) {
    case IOCTL_DSORCA_GET_CAPS:
        status = DsOrcaAsioIoctlGetCaps(DevExt, outLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_SET_SAMPLE_RATE:
        status = DsOrcaAsioIoctlSetSampleRate(DevExt, inLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_PREPARE_BUFFERS:
        status = DsOrcaAsioIoctlPrepareBuffers(DevExt, Irp, inLen, outLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_START:
        status = DsOrcaAsioIoctlStart(DevExt);
        break;
    case IOCTL_DSORCA_STOP:
        status = DsOrcaAsioIoctlStop(DevExt);
        break;
    case IOCTL_DSORCA_RELEASE_BUFFERS:
        DsOrcaAsioReleaseResourcesLocked(DevExt);
        status = STATUS_SUCCESS;
        break;
    case IOCTL_DSORCA_GET_STATUS:
        status = DsOrcaAsioIoctlGetStatus(DevExt, outLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_GET_DEVICE_INFO:
        status = DsOrcaAsioIoctlGetDeviceInfo(DevExt, outLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_SET_SAFE_MODE:
        status = DsOrcaAsioIoctlSetSafeMode(DevExt, inLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_SET_ASIO_CLIENT_INFO:
        status = DsOrcaAsioIoctlSetAsioClientInfo(DevExt, inLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_RESET_XRUNS:
        status = DsOrcaAsioIoctlResetXruns(DevExt, &info);
        break;
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    KeReleaseMutex(&asio->Mutex, FALSE);
    return DsOrcaAsioCompleteIrp(Irp, status, info);
}

extern "C" NTSTATUS DsOrcaCtrlHandleCreate(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp;
    PFILE_OBJECT fileObj;

    if (Irp == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    irpSp = IoGetCurrentIrpStackLocation(Irp);
    fileObj = irpSp->FileObject;
    if (DevExt == NULL || fileObj == NULL) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_INVALID_PARAMETER, 0u);
    }

    if ((irpSp->Parameters.Create.Options & FILE_DIRECTORY_FILE) != 0u) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_NOT_A_DIRECTORY, 0u);
    }

    if (!DevExt->UsbInitialized || !DevExt->CtrlInterfaceEnabled) {
        NTSTATUS notReadyStatus = (InterlockedCompareExchange(&DevExt->UsbEngine.DeviceRemoved, 0, 0) != 0)
            ? STATUS_DEVICE_REMOVED
            : STATUS_DEVICE_NOT_READY;
        return DsOrcaAsioCompleteIrp(Irp, notReadyStatus, 0u);
    }

    if (InterlockedCompareExchange(&DevExt->UsbEngine.DeviceRemoved, 0, 0) != 0) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_DEVICE_REMOVED, 0u);
    }

    DsOrcaDevExtAddRef(DevExt);
    fileObj->FsContext2 = DevExt;
    fileObj->FsContext = (PVOID)(ULONG_PTR)DSORCA_CTRL_FILE_MAGIC;
    InterlockedIncrement(&DevExt->CtrlOpenCount);

    return DsOrcaAsioCompleteIrp(Irp, STATUS_SUCCESS, FILE_OPENED);
}

extern "C" NTSTATUS DsOrcaCtrlHandleCleanup(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    )
{
    if (Irp == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (DevExt != NULL) {
        InterlockedDecrement(&DevExt->CtrlOpenCount);
    }

    return DsOrcaAsioCompleteIrp(Irp, STATUS_SUCCESS, 0u);
}

extern "C" NTSTATUS DsOrcaCtrlHandleIoctl(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    )
{
    PIO_STACK_LOCATION irpSp;
    PDSORCA_ASIO_SLOT asio;
    ULONG code;
    ULONG inLen;
    ULONG outLen;
    PVOID sysBuf;
    ULONG_PTR info = 0u;
    NTSTATUS status;

    if (Irp == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    if (DevExt == NULL) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_DEVICE_REMOVED, 0u);
    }

    irpSp = IoGetCurrentIrpStackLocation(Irp);
    asio = &DevExt->Mixer.AsioSlot;
    if (!asio->Initialized) {
        return DsOrcaAsioCompleteIrp(Irp, STATUS_INVALID_DEVICE_STATE, 0u);
    }

    code = irpSp->Parameters.DeviceIoControl.IoControlCode;
    inLen = irpSp->Parameters.DeviceIoControl.InputBufferLength;
    outLen = irpSp->Parameters.DeviceIoControl.OutputBufferLength;
    sysBuf = Irp->AssociatedIrp.SystemBuffer;

    KeWaitForSingleObject(&asio->Mutex, Executive, KernelMode, FALSE, NULL);

    if (DsOrcaDeviceIsRemovedLocked(DevExt)) {
        KeReleaseMutex(&asio->Mutex, FALSE);
        return DsOrcaAsioCompleteIrp(Irp, STATUS_DEVICE_REMOVED, 0u);
    }

    switch (code) {
    case IOCTL_DSORCA_GET_CAPS:
        status = DsOrcaAsioIoctlGetCaps(DevExt, outLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_GET_STATUS:
        status = DsOrcaAsioIoctlGetStatus(DevExt, outLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_GET_DEVICE_INFO:
        status = DsOrcaAsioIoctlGetDeviceInfo(DevExt, outLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_SET_SAFE_MODE:
        status = DsOrcaAsioIoctlSetSafeMode(DevExt, inLen, sysBuf, &info);
        break;
    case IOCTL_DSORCA_RESET_XRUNS:
        status = DsOrcaAsioIoctlResetXruns(DevExt, &info);
        break;
    default:
        status = STATUS_ACCESS_DENIED;
        break;
    }

    KeReleaseMutex(&asio->Mutex, FALSE);
    return DsOrcaAsioCompleteIrp(Irp, status, info);
}

extern "C" VOID DsOrcaAsioNotifySurpriseRemoval(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    )
{
    PDSORCA_ENGINE_MIXER mixer;
    PDSORCA_ASIO_SLOT asio;
    KIRQL oldIrql;

    if (DevExt == NULL) {
        return;
    }

    mixer = &DevExt->Mixer;
    asio = &mixer->AsioSlot;
    if (!asio->Initialized) {
        return;
    }

    InterlockedExchange(&asio->SurpriseRemoved, 1);

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    asio->Active = 0;
    if (asio->SharedHeader != NULL) {
        asio->SharedHeader->device_alive = 0u;
        KeMemoryBarrier();
    }
    if (asio->SwitchEvent != NULL) {
        KeSetEvent(asio->SwitchEvent, IO_NO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);
}
