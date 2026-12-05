#include "driver/driver.h"

#define DSORCA_MAX_USB_IFACES      16u
#define DSORCA_USB_CTRL_TIMEOUT_MS 2000u
#define DSORCA_CLK_VALID_POLL_MS   2u
#define DSORCA_CLK_VALID_MAX_MS    50u

static const ULONG g_DsOrcaCanonicalRates[] = {
    44100u,
    48000u,
    88200u,
    96000u,
    176400u,
    192000u
};

static NTSTATUS DsOrcaSyncUrbCompletion(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context
    )
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);

    if (Context != NULL) {
        KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

NTSTATUS DsOrcaUsbSubmitUrbSync(
    _In_ PDEVICE_OBJECT LowerDo,
    _Inout_ PURB Urb,
    _In_ ULONG TimeoutMs
    )
{
    PIRP irp;
    PIO_STACK_LOCATION nextStack;
    KEVENT doneEvent;
    NTSTATUS status;
    LARGE_INTEGER timeout;

    if (LowerDo == NULL || Urb == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    irp = IoAllocateIrp(LowerDo->StackSize, FALSE);
    if (irp == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    KeInitializeEvent(&doneEvent, NotificationEvent, FALSE);

    nextStack = IoGetNextIrpStackLocation(irp);
    nextStack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    nextStack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    nextStack->Parameters.Others.Argument1 = Urb;

    IoSetCompletionRoutine(
        irp,
        DsOrcaSyncUrbCompletion,
        &doneEvent,
        TRUE,
        TRUE,
        TRUE);

    status = IoCallDriver(LowerDo, irp);
    if (status == STATUS_PENDING) {
        if (TimeoutMs > 0u) {
            timeout.QuadPart = -10000LL * (LONGLONG)TimeoutMs;
            status = KeWaitForSingleObject(&doneEvent, Executive, KernelMode, FALSE, &timeout);
            if (status == STATUS_TIMEOUT) {
                IoCancelIrp(irp);
                KeWaitForSingleObject(&doneEvent, Executive, KernelMode, FALSE, NULL);
                status = STATUS_IO_TIMEOUT;
            } else {
                status = irp->IoStatus.Status;
            }
        } else {
            KeWaitForSingleObject(&doneEvent, Executive, KernelMode, FALSE, NULL);
            status = irp->IoStatus.Status;
        }
    } else {
        status = irp->IoStatus.Status;
    }

    IoFreeIrp(irp);

    if (NT_SUCCESS(status) && !USBD_SUCCESS(Urb->UrbHeader.Status)) {
        if (Urb->UrbHeader.Status == USBD_STATUS_DEVICE_GONE) {
            status = STATUS_DEVICE_NOT_CONNECTED;
        } else {
            status = STATUS_UNSUCCESSFUL;
        }
    }

    return status;
}

static NTSTATUS DsOrcaUsbControlTransferRaw(
    _In_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR Request,
    _In_ USHORT Value,
    _In_ USHORT Index,
    _Inout_updates_bytes_opt_(*Length) PVOID Buffer,
    _Inout_ PUSHORT Length,
    _In_ BOOLEAN DirectionOut
    )
{
    PURB urb;
    PUCHAR bounce = NULL;
    USHORT xferLen;
    ULONG flags;
    NTSTATUS status;

    if (Engine == NULL || Engine->LowerDo == NULL || Length == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    xferLen = *Length;
    if (xferLen > 0u && Buffer == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    urb = (PURB)DsOrcaAllocNonPaged(sizeof(struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST));
    if (urb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(urb, sizeof(struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST));

    if (xferLen > 0u) {
        bounce = (PUCHAR)DsOrcaAllocNonPaged(xferLen);
        if (bounce == NULL) {
            ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (DirectionOut) {
            RtlCopyMemory(bounce, Buffer, xferLen);
        } else {
            RtlZeroMemory(bounce, xferLen);
        }
    }

    flags = DirectionOut
        ? USBD_TRANSFER_DIRECTION_OUT
        : (USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK);

    UsbBuildVendorRequest(
        urb,
        URB_FUNCTION_CLASS_INTERFACE,
        (USHORT)sizeof(struct _URB_CONTROL_VENDOR_OR_CLASS_REQUEST),
        flags,
        0u,
        Request,
        Value,
        Index,
        bounce,
        NULL,
        xferLen,
        NULL);

    status = DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, DSORCA_USB_CTRL_TIMEOUT_MS);
    if (status == STATUS_DEVICE_NOT_CONNECTED ||
        status == STATUS_NO_SUCH_DEVICE ||
        status == STATUS_DEVICE_REMOVED) {
        InterlockedExchange(&Engine->DeviceRemoved, 1);
    }
    if (NT_SUCCESS(status) && !DirectionOut && xferLen > 0u) {
        ULONG actual = urb->UrbControlVendorClassRequest.TransferBufferLength;
        if (actual > xferLen) {
            actual = xferLen;
        }
        RtlCopyMemory(Buffer, bounce, actual);
        *Length = (USHORT)actual;
    }

    if (bounce != NULL) {
        ExFreePoolWithTag(bounce, DSORCA_POOL_TAG);
    }
    ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
    return status;
}

static NTSTATUS DsOrcaUsbFetchConfigDescriptor(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    PURB urb;
    PUSB_CONFIGURATION_DESCRIPTOR probeHdr;
    PUSB_CONFIGURATION_DESCRIPTOR fullDesc;
    USHORT totalLen;
    NTSTATUS status;

    urb = (PURB)DsOrcaAllocNonPaged(sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST));
    if (urb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    probeHdr = (PUSB_CONFIGURATION_DESCRIPTOR)DsOrcaAllocNonPaged(sizeof(USB_CONFIGURATION_DESCRIPTOR));
    if (probeHdr == NULL) {
        ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(urb, sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST));
    RtlZeroMemory(probeHdr, sizeof(USB_CONFIGURATION_DESCRIPTOR));

    UsbBuildGetDescriptorRequest(
        urb,
        (USHORT)sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST),
        USB_CONFIGURATION_DESCRIPTOR_TYPE,
        0u,
        0u,
        probeHdr,
        NULL,
        sizeof(USB_CONFIGURATION_DESCRIPTOR),
        NULL);

    status = DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, DSORCA_USB_CTRL_TIMEOUT_MS);
    totalLen = probeHdr->wTotalLength;
    ExFreePoolWithTag(probeHdr, DSORCA_POOL_TAG);

    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
        return status;
    }

    if (totalLen < sizeof(USB_CONFIGURATION_DESCRIPTOR)) {
        ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
        return STATUS_DEVICE_DATA_ERROR;
    }

    fullDesc = (PUSB_CONFIGURATION_DESCRIPTOR)DsOrcaAllocNonPaged(totalLen);
    if (fullDesc == NULL) {
        ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(urb, sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST));
    RtlZeroMemory(fullDesc, totalLen);

    UsbBuildGetDescriptorRequest(
        urb,
        (USHORT)sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST),
        USB_CONFIGURATION_DESCRIPTOR_TYPE,
        0u,
        0u,
        fullDesc,
        NULL,
        totalLen,
        NULL);

    status = DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, DSORCA_USB_CTRL_TIMEOUT_MS);
    ExFreePoolWithTag(urb, DSORCA_POOL_TAG);

    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(fullDesc, DSORCA_POOL_TAG);
        return status;
    }

    if (fullDesc->wTotalLength != totalLen) {
        ExFreePoolWithTag(fullDesc, DSORCA_POOL_TAG);
        return STATUS_DEVICE_DATA_ERROR;
    }

    Engine->ConfigDesc = fullDesc;
    Engine->ConfigDescLength = totalLen;
    return STATUS_SUCCESS;
}

static NTSTATUS DsOrcaUsbSelectConfigurationAlt0(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    USBD_INTERFACE_LIST_ENTRY entries[DSORCA_MAX_USB_IFACES + 1u];
    PUCHAR cfgStart;
    PUCHAR cfgEnd;
    PVOID searchPos;
    ULONG count = 0u;
    PURB selCfgUrb;
    NTSTATUS status;

    RtlZeroMemory(entries, sizeof(entries));
    cfgStart = (PUCHAR)Engine->ConfigDesc;
    cfgEnd = cfgStart + Engine->ConfigDescLength;
    searchPos = cfgStart;

    while (count < DSORCA_MAX_USB_IFACES && (PUCHAR)searchPos < cfgEnd) {
        PUSB_INTERFACE_DESCRIPTOR ifDesc = USBD_ParseConfigurationDescriptorEx(
            Engine->ConfigDesc,
            searchPos,
            -1,
            0,
            -1,
            -1,
            -1);
        BOOLEAN seen = FALSE;
        ULONG i;

        if (ifDesc == NULL) {
            break;
        }

        for (i = 0u; i < count; ++i) {
            if (entries[i].InterfaceDescriptor->bInterfaceNumber == ifDesc->bInterfaceNumber) {
                seen = TRUE;
                break;
            }
        }

        if (!seen) {
            entries[count].InterfaceDescriptor = ifDesc;
            entries[count].Interface = NULL;
            count++;
        }

        if (ifDesc->bLength == 0u) {
            break;
        }
        searchPos = (PUCHAR)ifDesc + ifDesc->bLength;
    }

    if (count == 0u) {
        return STATUS_DEVICE_DATA_ERROR;
    }

    selCfgUrb = USBD_CreateConfigurationRequestEx(Engine->ConfigDesc, entries);
    if (selCfgUrb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    status = DsOrcaUsbSubmitUrbSync(Engine->LowerDo, selCfgUrb, DSORCA_USB_CTRL_TIMEOUT_MS);
    if (NT_SUCCESS(status)) {
        Engine->ConfigurationHandle = selCfgUrb->UrbSelectConfiguration.ConfigurationHandle;
    }

    ExFreePool(selCfgUrb);
    return status;
}

static BOOLEAN DsOrcaRateInUac2RangeBlob(
    _In_reads_bytes_(BlobLen) const UCHAR* Blob,
    _In_ USHORT BlobLen,
    _In_ ULONG Rate
    )
{
    USHORT numSubRanges;
    USHORT i;

    if (Blob == NULL || BlobLen < 2u) {
        return FALSE;
    }

    numSubRanges = (USHORT)Blob[0] | ((USHORT)Blob[1] << 8u);
    for (i = 0u; i < numSubRanges; ++i) {
        USHORT off = (USHORT)(2u + i * 12u);
        ULONG rMin;
        ULONG rMax;
        ULONG rRes;

        if ((ULONG)off + 12u > (ULONG)BlobLen) {
            break;
        }

        rMin = (ULONG)Blob[off + 0u] | ((ULONG)Blob[off + 1u] << 8u) |
               ((ULONG)Blob[off + 2u] << 16u) | ((ULONG)Blob[off + 3u] << 24u);
        rMax = (ULONG)Blob[off + 4u] | ((ULONG)Blob[off + 5u] << 8u) |
               ((ULONG)Blob[off + 6u] << 16u) | ((ULONG)Blob[off + 7u] << 24u);
        rRes = (ULONG)Blob[off + 8u] | ((ULONG)Blob[off + 9u] << 8u) |
               ((ULONG)Blob[off + 10u] << 16u) | ((ULONG)Blob[off + 11u] << 24u);

        if (Rate >= rMin && Rate <= rMax) {
            if (rRes == 0u || ((Rate - rMin) % rRes) == 0u) {
                return TRUE;
            }
        }
    }

    return FALSE;
}

static BOOLEAN DsOrcaIsRateSupported(
    _In_ const DSORCA_USB_ENGINE* Engine,
    _In_ ULONG Rate
    )
{
    ULONG i;
    for (i = 0u; i < Engine->NumSupportedRates; ++i) {
        if (Engine->SupportedRates[i] == Rate) {
            return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS DsOrcaUsbQueryClockRanges(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    UCHAR pbBlob[256];
    UCHAR capBlob[256];
    USHORT pbLen = sizeof(pbBlob);
    USHORT capLen = sizeof(capBlob);
    NTSTATUS pbStatus;
    NTSTATUS capStatus;
    ULONG i;
    ULONG count = 0u;
    UCHAR curBuf[4];
    USHORT curLen = sizeof(curBuf);

    RtlZeroMemory(pbBlob, sizeof(pbBlob));
    RtlZeroMemory(capBlob, sizeof(capBlob));

    pbStatus = DsOrcaUsbControlTransferRaw(
        Engine,
        DSORCA_UAC2_REQ_RANGE,
        (USHORT)(DSORCA_UAC2_CS_SAM_FREQ_CONTROL << 8u),
        (USHORT)(((USHORT)Engine->Desc.clk_playback_id << 8u) | Engine->Desc.ac_iface),
        pbBlob,
        &pbLen,
        FALSE);
    if (pbStatus == STATUS_DEVICE_NOT_CONNECTED) {
        return pbStatus;
    }

    capStatus = DsOrcaUsbControlTransferRaw(
        Engine,
        DSORCA_UAC2_REQ_RANGE,
        (USHORT)(DSORCA_UAC2_CS_SAM_FREQ_CONTROL << 8u),
        (USHORT)(((USHORT)Engine->Desc.clk_capture_id << 8u) | Engine->Desc.ac_iface),
        capBlob,
        &capLen,
        FALSE);
    if (capStatus == STATUS_DEVICE_NOT_CONNECTED) {
        return capStatus;
    }

    for (i = 0u; i < (ULONG)(sizeof(g_DsOrcaCanonicalRates) / sizeof(g_DsOrcaCanonicalRates[0])); ++i) {
        ULONG rate = g_DsOrcaCanonicalRates[i];
        BOOLEAN pbOk = NT_SUCCESS(pbStatus) ? DsOrcaRateInUac2RangeBlob(pbBlob, pbLen, rate) : TRUE;
        BOOLEAN capOk = NT_SUCCESS(capStatus) ? DsOrcaRateInUac2RangeBlob(capBlob, capLen, rate) : TRUE;

        if (pbOk && capOk && count < DSORCA_MAX_SUPPORTED_RATES) {
            Engine->SupportedRates[count++] = rate;
        }
    }

    if (count == 0u) {
        for (i = 0u; i < (ULONG)(sizeof(g_DsOrcaCanonicalRates) / sizeof(g_DsOrcaCanonicalRates[0])); ++i) {
            if (count < DSORCA_MAX_SUPPORTED_RATES) {
                Engine->SupportedRates[count++] = g_DsOrcaCanonicalRates[i];
            }
        }
    }
    Engine->NumSupportedRates = count;

    Engine->ActiveSampleRate = DSORCA_DEFAULT_SAMPLE_RATE;
    if (NT_SUCCESS(DsOrcaUsbControlTransferRaw(
            Engine,
            DSORCA_UAC2_REQ_CUR,
            (USHORT)(DSORCA_UAC2_CS_SAM_FREQ_CONTROL << 8u),
            (USHORT)(((USHORT)Engine->Desc.clk_playback_id << 8u) | Engine->Desc.ac_iface),
            curBuf,
            &curLen,
            FALSE)) && curLen >= 4u) {
        ULONG curRate = (ULONG)curBuf[0] | ((ULONG)curBuf[1] << 8u) |
                        ((ULONG)curBuf[2] << 16u) | ((ULONG)curBuf[3] << 24u);
        if (DsOrcaIsRateSupported(Engine, curRate)) {
            Engine->ActiveSampleRate = curRate;
        }
    }

    if (!DsOrcaIsRateSupported(Engine, Engine->ActiveSampleRate) && Engine->NumSupportedRates > 0u) {
        Engine->ActiveSampleRate = Engine->SupportedRates[0];
    }

    return STATUS_SUCCESS;
}

static NTSTATUS DsOrcaUsbApplySingleClockRate(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR ClockId,
    _In_ ULONG SampleRate
    )
{
    UCHAR rateBytes[4];
    USHORT len = 4u;
    NTSTATUS status;
    ULONG elapsedMs;

    rateBytes[0] = (UCHAR)(SampleRate & 0xFFu);
    rateBytes[1] = (UCHAR)((SampleRate >> 8u) & 0xFFu);
    rateBytes[2] = (UCHAR)((SampleRate >> 16u) & 0xFFu);
    rateBytes[3] = (UCHAR)((SampleRate >> 24u) & 0xFFu);

    status = DsOrcaUsbControlTransferRaw(
        Engine,
        DSORCA_UAC2_REQ_CUR,
        (USHORT)(DSORCA_UAC2_CS_SAM_FREQ_CONTROL << 8u),
        (USHORT)(((USHORT)ClockId << 8u) | Engine->Desc.ac_iface),
        rateBytes,
        &len,
        TRUE);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    for (elapsedMs = 0u; elapsedMs <= DSORCA_CLK_VALID_MAX_MS; elapsedMs += DSORCA_CLK_VALID_POLL_MS) {
        UCHAR valid = 0u;
        USHORT validLen = 1u;
        LARGE_INTEGER delay;

        status = DsOrcaUsbControlTransferRaw(
            Engine,
            DSORCA_UAC2_REQ_CUR,
            (USHORT)(DSORCA_UAC2_CS_CLOCK_VALID_CONTROL << 8u),
            (USHORT)(((USHORT)ClockId << 8u) | Engine->Desc.ac_iface),
            &valid,
            &validLen,
            FALSE);
        if (!NT_SUCCESS(status)) {
            if (status == STATUS_DEVICE_NOT_CONNECTED) {
                return status;
            }
        } else if (validLen >= 1u && valid != 0u) {
            return STATUS_SUCCESS;
        }

        if (elapsedMs + DSORCA_CLK_VALID_POLL_MS > DSORCA_CLK_VALID_MAX_MS) {
            break;
        }

        delay.QuadPart = -10000LL * (LONGLONG)DSORCA_CLK_VALID_POLL_MS;
        KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }

    return STATUS_IO_TIMEOUT;
}

static NTSTATUS DsOrcaUsbApplyClockRateLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ ULONG SampleRate
    )
{
    NTSTATUS status;

    status = DsOrcaUsbApplySingleClockRate(Engine, Engine->Desc.clk_playback_id, SampleRate);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (Engine->Desc.clk_capture_id != 0u &&
        Engine->Desc.clk_capture_id != Engine->Desc.clk_playback_id) {
        status = DsOrcaUsbApplySingleClockRate(Engine, Engine->Desc.clk_capture_id, SampleRate);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }

    return STATUS_SUCCESS;
}

NTSTATUS DsOrcaUsbSelectAltSettingLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR InterfaceNumber,
    _In_ UCHAR AlternateSetting,
    _In_ UCHAR ExpectedEndpoint,
    _Out_opt_ USBD_PIPE_HANDLE* OutPipeHandle,
    _Out_opt_ PULONG OutMaxPacketSize
    )
{
    PUSB_INTERFACE_DESCRIPTOR ifDesc;
    ULONG numPipes;
    USHORT urbLen;
    PURB urb;
    ULONG p;
    NTSTATUS status;

    if (OutPipeHandle != NULL) {
        *OutPipeHandle = NULL;
    }
    if (OutMaxPacketSize != NULL) {
        *OutMaxPacketSize = 0u;
    }

    if (Engine->ConfigDesc == NULL || Engine->ConfigurationHandle == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    ifDesc = USBD_ParseConfigurationDescriptorEx(
        Engine->ConfigDesc,
        Engine->ConfigDesc,
        (LONG)InterfaceNumber,
        (LONG)AlternateSetting,
        -1,
        -1,
        -1);
    if (ifDesc == NULL) {
        return STATUS_NOT_FOUND;
    }

    numPipes = ifDesc->bNumEndpoints;
    urbLen = (USHORT)GET_SELECT_INTERFACE_REQUEST_SIZE(numPipes);
    urb = (PURB)DsOrcaAllocNonPaged(urbLen);
    if (urb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(urb, urbLen);

    UsbBuildSelectInterfaceRequest(
        urb,
        urbLen,
        Engine->ConfigurationHandle,
        InterfaceNumber,
        AlternateSetting);
    urb->UrbSelectInterface.Interface.NumberOfPipes = numPipes;

    for (p = 0u; p < numPipes; ++p) {
        urb->UrbSelectInterface.Interface.Pipes[p].MaximumTransferSize = USBD_DEFAULT_MAXIMUM_TRANSFER_SIZE;
        urb->UrbSelectInterface.Interface.Pipes[p].PipeFlags = 0u;
    }

    status = DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, DSORCA_USB_CTRL_TIMEOUT_MS);
    if (status == STATUS_DEVICE_NOT_CONNECTED ||
        status == STATUS_NO_SUCH_DEVICE ||
        status == STATUS_DEVICE_REMOVED) {
        InterlockedExchange(&Engine->DeviceRemoved, 1);
    }
    if (NT_SUCCESS(status) && numPipes > 0u) {
        BOOLEAN found = FALSE;
        for (p = 0u; p < urb->UrbSelectInterface.Interface.NumberOfPipes; ++p) {
            PUSBD_PIPE_INFORMATION pipe = &urb->UrbSelectInterface.Interface.Pipes[p];
            if (ExpectedEndpoint == 0u || pipe->EndpointAddress == ExpectedEndpoint) {
                if (OutPipeHandle != NULL) {
                    *OutPipeHandle = pipe->PipeHandle;
                }
                if (OutMaxPacketSize != NULL) {
                    *OutMaxPacketSize = pipe->MaximumPacketSize;
                }
                found = (pipe->PipeHandle != NULL);
                break;
            }
        }
        if (!found) {
            status = STATUS_DEVICE_DATA_ERROR;
        }
    }

    ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
    return status;
}

NTSTATUS DsOrcaUsbResetPipeLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ USBD_PIPE_HANDLE PipeHandle
    )
{
    PURB urb;
    NTSTATUS status;

    if (Engine == NULL || PipeHandle == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    urb = (PURB)DsOrcaAllocNonPaged(sizeof(struct _URB_PIPE_REQUEST));
    if (urb == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(urb, sizeof(struct _URB_PIPE_REQUEST));
    urb->UrbHeader.Length = (USHORT)sizeof(struct _URB_PIPE_REQUEST);
    urb->UrbHeader.Function = URB_FUNCTION_SYNC_RESET_PIPE_AND_CLEAR_STALL;
    urb->UrbPipeRequest.PipeHandle = PipeHandle;

    status = DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, DSORCA_USB_CTRL_TIMEOUT_MS);
    if (!NT_SUCCESS(status) && status != STATUS_DEVICE_NOT_CONNECTED) {
        RtlZeroMemory(urb, sizeof(struct _URB_PIPE_REQUEST));
        urb->UrbHeader.Length = (USHORT)sizeof(struct _URB_PIPE_REQUEST);
        urb->UrbHeader.Function = URB_FUNCTION_SYNC_RESET_PIPE;
        urb->UrbPipeRequest.PipeHandle = PipeHandle;
        status = DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, DSORCA_USB_CTRL_TIMEOUT_MS);
    }

    ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
    return status;
}

static VOID DsOrcaUsbRevertAlt0Locked(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    if (Engine->InterfacesSelected &&
        InterlockedCompareExchange(&Engine->DeviceRemoved, 0, 0) == 0) {
        (VOID)DsOrcaUsbSelectAltSettingLocked(Engine, Engine->Desc.pb_iface, 0u, 0u, NULL, NULL);
        (VOID)DsOrcaUsbSelectAltSettingLocked(Engine, Engine->Desc.cap_iface, 0u, 0u, NULL, NULL);
    }
    Engine->InterfacesSelected = FALSE;
    Engine->PbPipeHandle = NULL;
    Engine->CapPipeHandle = NULL;
}

NTSTATUS DsOrcaUsbEnsureStreamingLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    NTSTATUS status;
    ULONG pbMps = 0u;
    ULONG capMps = 0u;

    if (InterlockedCompareExchange(&Engine->DeviceRemoved, 0, 0) != 0) {
        return STATUS_DEVICE_REMOVED;
    }

    if (InterlockedCompareExchange(&Engine->IsochRunning, 0, 0) != 0) {
        return STATUS_SUCCESS;
    }

    if (!Engine->ClockConfigured) {
        status = DsOrcaUsbApplyClockRateLocked(Engine, Engine->ActiveSampleRate);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        Engine->ClockConfigured = TRUE;
    }

    status = DsOrcaUsbSelectAltSettingLocked(
        Engine,
        Engine->Desc.pb_iface,
        Engine->Desc.pb_alt24,
        Engine->Desc.pb_ep,
        &Engine->PbPipeHandle,
        &pbMps);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = DsOrcaUsbSelectAltSettingLocked(
        Engine,
        Engine->Desc.cap_iface,
        Engine->Desc.cap_alt24,
        Engine->Desc.cap_ep,
        &Engine->CapPipeHandle,
        &capMps);
    if (!NT_SUCCESS(status)) {
        Engine->InterfacesSelected = TRUE;
        DsOrcaUsbRevertAlt0Locked(Engine);
        return status;
    }

    Engine->InterfacesSelected = TRUE;
    Engine->PbMaxPacketSize = (pbMps > 0u) ? pbMps : Engine->Desc.pb_mps24;
    Engine->CapMaxPacketSize = (capMps > 0u) ? capMps : Engine->Desc.cap_mps24;

    if (Engine->PbMaxPacketSize > DSORCA_MAX_UFRAME_BYTES ||
        Engine->CapMaxPacketSize > DSORCA_MAX_UFRAME_BYTES) {
        DsOrcaUsbRevertAlt0Locked(Engine);
        return STATUS_BUFFER_OVERFLOW;
    }

    /* Isochronous endpoints do not always support ENDPOINT_HALT, so ignore non-disconnect reset failures. */
    status = DsOrcaUsbResetPipeLocked(Engine, Engine->PbPipeHandle);
    if (status == STATUS_DEVICE_NOT_CONNECTED) {
        InterlockedExchange(&Engine->DeviceRemoved, 1);
        DsOrcaUsbRevertAlt0Locked(Engine);
        return status;
    }

    status = DsOrcaUsbResetPipeLocked(Engine, Engine->CapPipeHandle);
    if (status == STATUS_DEVICE_NOT_CONNECTED) {
        InterlockedExchange(&Engine->DeviceRemoved, 1);
        DsOrcaUsbRevertAlt0Locked(Engine);
        return status;
    }

    status = DsOrcaIsochStartLocked(Engine);
    if (!NT_SUCCESS(status)) {
        DsOrcaUsbRevertAlt0Locked(Engine);
        return status;
    }

    return STATUS_SUCCESS;
}

static VOID DsOrcaUsbFetchStringDescriptor(
    _In_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR Index,
    _In_ USHORT LangId,
    _Out_writes_(OutChars) PWCHAR OutBuf,
    _In_ ULONG OutChars
    )
{
    PURB urb;
    PUCHAR rawBuf;
    PUSB_STRING_DESCRIPTOR strDesc;
    NTSTATUS status;

    if (Index == 0u || OutChars == 0u) {
        return;
    }

    urb = (PURB)DsOrcaAllocNonPaged(sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST));
    rawBuf = (PUCHAR)DsOrcaAllocNonPaged(MAXIMUM_USB_STRING_LENGTH);
    if (urb == NULL || rawBuf == NULL) {
        if (urb != NULL) ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
        if (rawBuf != NULL) ExFreePoolWithTag(rawBuf, DSORCA_POOL_TAG);
        return;
    }

    RtlZeroMemory(urb, sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST));
    RtlZeroMemory(rawBuf, MAXIMUM_USB_STRING_LENGTH);
    UsbBuildGetDescriptorRequest(
        urb,
        (USHORT)sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST),
        USB_STRING_DESCRIPTOR_TYPE,
        Index,
        LangId,
        rawBuf,
        NULL,
        MAXIMUM_USB_STRING_LENGTH,
        NULL);

    status = DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, 1000u);
    if (NT_SUCCESS(status)) {
        strDesc = (PUSB_STRING_DESCRIPTOR)rawBuf;
        if (strDesc->bDescriptorType == USB_STRING_DESCRIPTOR_TYPE && strDesc->bLength > 2u) {
            ULONG chars = (ULONG)(strDesc->bLength - 2u) / sizeof(WCHAR);
            if (chars >= OutChars) {
                chars = OutChars - 1u;
            }
            if (chars > 0u) {
                RtlCopyMemory(OutBuf, strDesc->bString, chars * sizeof(WCHAR));
                OutBuf[chars] = L'\0';
            }
        }
    }

    ExFreePoolWithTag(rawBuf, DSORCA_POOL_TAG);
    ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
}

static VOID DsOrcaUsbCacheDeviceAndStringDescriptors(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    PURB urb;
    PUSB_DEVICE_DESCRIPTOR devDesc;
    PUCHAR langBuf;
    USHORT langId = 0x0409u;
    NTSTATUS status;

    RtlCopyMemory(Engine->ManufacturerStr, L"Dolphin Sound", sizeof(L"Dolphin Sound"));
    RtlCopyMemory(Engine->ProductStr, L"DS-ORCA MK3", sizeof(L"DS-ORCA MK3"));
    Engine->SerialNumberStr[0] = L'\0';

    urb = (PURB)DsOrcaAllocNonPaged(sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST));
    devDesc = (PUSB_DEVICE_DESCRIPTOR)DsOrcaAllocNonPaged(sizeof(USB_DEVICE_DESCRIPTOR));
    if (urb == NULL || devDesc == NULL) {
        if (urb != NULL) ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
        if (devDesc != NULL) ExFreePoolWithTag(devDesc, DSORCA_POOL_TAG);
        return;
    }

    RtlZeroMemory(urb, sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST));
    RtlZeroMemory(devDesc, sizeof(USB_DEVICE_DESCRIPTOR));
    UsbBuildGetDescriptorRequest(
        urb,
        (USHORT)sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST),
        USB_DEVICE_DESCRIPTOR_TYPE,
        0u,
        0u,
        devDesc,
        NULL,
        sizeof(USB_DEVICE_DESCRIPTOR),
        NULL);

    status = DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, 1000u);
    if (NT_SUCCESS(status)) {
        Engine->VendorId = devDesc->idVendor;
        Engine->ProductId = devDesc->idProduct;
        Engine->BcdDevice = devDesc->bcdDevice;

        langBuf = (PUCHAR)DsOrcaAllocNonPaged(64u);
        if (langBuf != NULL) {
            RtlZeroMemory(urb, sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST));
            RtlZeroMemory(langBuf, 64u);
            UsbBuildGetDescriptorRequest(
                urb,
                (USHORT)sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST),
                USB_STRING_DESCRIPTOR_TYPE,
                0u,
                0u,
                langBuf,
                NULL,
                64u,
                NULL);
            if (NT_SUCCESS(DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, 1000u))) {
                PUSB_STRING_DESCRIPTOR langDesc = (PUSB_STRING_DESCRIPTOR)langBuf;
                if (langDesc->bDescriptorType == USB_STRING_DESCRIPTOR_TYPE && langDesc->bLength >= 4u) {
                    langId = (USHORT)langDesc->bString[0];
                }
            }
            ExFreePoolWithTag(langBuf, DSORCA_POOL_TAG);
        }

        DsOrcaUsbFetchStringDescriptor(
            Engine, devDesc->iManufacturer, langId,
            Engine->ManufacturerStr, RTL_NUMBER_OF(Engine->ManufacturerStr));
        DsOrcaUsbFetchStringDescriptor(
            Engine, devDesc->iProduct, langId,
            Engine->ProductStr, RTL_NUMBER_OF(Engine->ProductStr));
        DsOrcaUsbFetchStringDescriptor(
            Engine, devDesc->iSerialNumber, langId,
            Engine->SerialNumberStr, RTL_NUMBER_OF(Engine->SerialNumberStr));
    }

    ExFreePoolWithTag(devDesc, DSORCA_POOL_TAG);
    ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
}

NTSTATUS DsOrcaUsbInit(
    _In_ PDEVICE_OBJECT Pdo,
    _In_ PDEVICE_OBJECT LowerDo,
    _Out_ PDSORCA_USB_ENGINE Engine
    )
{
    NTSTATUS status;

    if (Engine == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(Engine, sizeof(*Engine));
    if (Pdo == NULL || LowerDo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    Engine->Pdo = Pdo;
    Engine->LowerDo = LowerDo;
    Engine->ActiveSampleRate = DSORCA_DEFAULT_SAMPLE_RATE;
    Engine->ActiveRingDepth = DSORCA_URB_RING_NORMAL_DEPTH;

    KeInitializeMutex(&Engine->ControlMutex, 0u);
    KeInitializeSpinLock(&Engine->OutCadenceLock);
    KeInitializeEvent(&Engine->AllUrbsCompletedEvent, NotificationEvent, TRUE);
    ExInitializeRundownProtection(&Engine->IsochRundown);

    status = DsOrcaUsbFetchConfigDescriptor(Engine);
    if (!NT_SUCCESS(status)) {
        DsOrcaUsbCleanup(Engine);
        return status;
    }

    if (!dsorca_parse_uac2_config(
            (const uint8_t*)Engine->ConfigDesc,
            (size_t)Engine->ConfigDescLength,
            &Engine->Desc)) {
        DsOrcaUsbCleanup(Engine);
        return STATUS_DEVICE_DATA_ERROR;
    }

    if (Engine->Desc.pb_alt24 == 0u || Engine->Desc.cap_alt24 == 0u ||
        Engine->Desc.pb_mps24 > DSORCA_MAX_UFRAME_BYTES ||
        Engine->Desc.cap_mps24 > DSORCA_MAX_UFRAME_BYTES) {
        DsOrcaUsbCleanup(Engine);
        return STATUS_DEVICE_DATA_ERROR;
    }

    status = DsOrcaUsbSelectConfigurationAlt0(Engine);
    if (!NT_SUCCESS(status)) {
        DsOrcaUsbCleanup(Engine);
        return status;
    }

    status = DsOrcaUsbQueryClockRanges(Engine);
    if (!NT_SUCCESS(status)) {
        DsOrcaUsbCleanup(Engine);
        return status;
    }

    DsOrcaUsbCacheDeviceAndStringDescriptors(Engine);

    return STATUS_SUCCESS;
}

VOID DsOrcaUsbCleanup(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    if (Engine == NULL) {
        return;
    }

    if (Engine->LowerDo != NULL) {
        DsOrcaUsbStopAndDrain(Engine);
    }

    if (Engine->ConfigDesc != NULL) {
        ExFreePoolWithTag(Engine->ConfigDesc, DSORCA_POOL_TAG);
        Engine->ConfigDesc = NULL;
    }
    Engine->ConfigDescLength = 0u;
    Engine->ConfigurationHandle = NULL;
}

NTSTATUS DsOrcaUsbStart(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_opt_ PFN_DSORCA_MIXER_PULL_OUT PullCb,
    _In_opt_ PFN_DSORCA_MIXER_PUSH_IN PushCb,
    _In_opt_ PVOID MixerContext
    )
{
    NTSTATUS status;

    if (Engine == NULL || Engine->LowerDo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    KeWaitForSingleObject(&Engine->ControlMutex, Executive, KernelMode, FALSE, NULL);
    Engine->PullCb = PullCb;
    Engine->PushCb = PushCb;
    Engine->MixerContext = MixerContext;
    status = DsOrcaUsbEnsureStreamingLocked(Engine);
    KeReleaseMutex(&Engine->ControlMutex, FALSE);

    return status;
}

VOID DsOrcaUsbStopAndDrain(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    if (Engine == NULL || Engine->LowerDo == NULL) {
        return;
    }

    KeWaitForSingleObject(&Engine->ControlMutex, Executive, KernelMode, FALSE, NULL);
    DsOrcaIsochStopAndDrainLocked(Engine);
    DsOrcaUsbRevertAlt0Locked(Engine);
    KeReleaseMutex(&Engine->ControlMutex, FALSE);
}

NTSTATUS DsOrcaUsbAcquireStream(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ ULONG RequestedRate,
    _In_ BOOLEAN IsAsio,
    _Out_opt_ PBOOLEAN BusRestarted
    )
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG targetRate;
    BOOLEAN wasRunning;
    BOOLEAN stoppedForRestart = FALSE;

    if (BusRestarted != NULL) {
        *BusRestarted = FALSE;
    }

    if (Engine == NULL || Engine->LowerDo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    KeWaitForSingleObject(&Engine->ControlMutex, Executive, KernelMode, FALSE, NULL);

    if (InterlockedCompareExchange(&Engine->DeviceRemoved, 0, 0) != 0) {
        KeReleaseMutex(&Engine->ControlMutex, FALSE);
        return STATUS_DEVICE_REMOVED;
    }

    wasRunning = (InterlockedCompareExchange(&Engine->IsochRunning, 0, 0) != 0);
    targetRate = (RequestedRate != 0u) ? RequestedRate : Engine->ActiveSampleRate;
    if (!DsOrcaIsRateSupported(Engine, targetRate)) {
        KeReleaseMutex(&Engine->ControlMutex, FALSE);
        return STATUS_NOT_SUPPORTED;
    }

    if (IsAsio) {
        if (!Engine->ClockConfigured || Engine->ActiveSampleRate != targetRate) {
            if (InterlockedCompareExchange(&Engine->IsochRunning, 0, 0) != 0) {
                DsOrcaIsochStopAndDrainLocked(Engine);
                DsOrcaUsbRevertAlt0Locked(Engine);
                stoppedForRestart = TRUE;
            }
            status = DsOrcaUsbApplyClockRateLocked(Engine, targetRate);
            if (!NT_SUCCESS(status)) {
                KeReleaseMutex(&Engine->ControlMutex, FALSE);
                return status;
            }
            Engine->ActiveSampleRate = targetRate;
            Engine->ClockConfigured = TRUE;
        }
        Engine->AsioActive = TRUE;
    } else {
        if (!Engine->AsioActive &&
            (!Engine->ClockConfigured || Engine->ActiveSampleRate != targetRate)) {
            if (InterlockedCompareExchange(&Engine->IsochRunning, 0, 0) != 0) {
                DsOrcaIsochStopAndDrainLocked(Engine);
                DsOrcaUsbRevertAlt0Locked(Engine);
                stoppedForRestart = TRUE;
            }
            status = DsOrcaUsbApplyClockRateLocked(Engine, targetRate);
            if (!NT_SUCCESS(status)) {
                KeReleaseMutex(&Engine->ControlMutex, FALSE);
                return status;
            }
            Engine->ActiveSampleRate = targetRate;
            Engine->ClockConfigured = TRUE;
        }
        Engine->WaveRtStreamCount++;
    }

    status = DsOrcaUsbEnsureStreamingLocked(Engine);
    if (!NT_SUCCESS(status)) {
        if (IsAsio) {
            Engine->AsioActive = FALSE;
        } else if (Engine->WaveRtStreamCount > 0u) {
            Engine->WaveRtStreamCount--;
        }
    } else if (BusRestarted != NULL) {
        *BusRestarted = (!wasRunning || stoppedForRestart) ? TRUE : FALSE;
    }

    KeReleaseMutex(&Engine->ControlMutex, FALSE);
    return status;
}

VOID DsOrcaUsbReleaseStream(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ BOOLEAN IsAsio
    )
{
    if (Engine == NULL || Engine->LowerDo == NULL) {
        return;
    }

    KeWaitForSingleObject(&Engine->ControlMutex, Executive, KernelMode, FALSE, NULL);

    if (IsAsio) {
        Engine->AsioActive = FALSE;
    } else if (Engine->WaveRtStreamCount > 0u) {
        Engine->WaveRtStreamCount--;
    }

    if (!Engine->AsioActive && Engine->WaveRtStreamCount == 0u) {
        DsOrcaIsochStopAndDrainLocked(Engine);
        DsOrcaUsbRevertAlt0Locked(Engine);
    }

    KeReleaseMutex(&Engine->ControlMutex, FALSE);
}

NTSTATUS DsOrcaUsbSetSampleRate(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ ULONG SampleRate
    )
{
    NTSTATUS status;
    BOOLEAN wasRunning;

    if (Engine == NULL || Engine->LowerDo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    KeWaitForSingleObject(&Engine->ControlMutex, Executive, KernelMode, FALSE, NULL);

    if (InterlockedCompareExchange(&Engine->DeviceRemoved, 0, 0) != 0) {
        KeReleaseMutex(&Engine->ControlMutex, FALSE);
        return STATUS_DEVICE_REMOVED;
    }

    if (!DsOrcaIsRateSupported(Engine, SampleRate)) {
        KeReleaseMutex(&Engine->ControlMutex, FALSE);
        return STATUS_NOT_SUPPORTED;
    }

    if (Engine->ClockConfigured && Engine->ActiveSampleRate == SampleRate) {
        KeReleaseMutex(&Engine->ControlMutex, FALSE);
        return STATUS_SUCCESS;
    }

    wasRunning = (InterlockedCompareExchange(&Engine->IsochRunning, 0, 0) != 0);
    if (wasRunning) {
        DsOrcaIsochStopAndDrainLocked(Engine);
        DsOrcaUsbRevertAlt0Locked(Engine);
    }

    status = DsOrcaUsbApplyClockRateLocked(Engine, SampleRate);
    if (NT_SUCCESS(status)) {
        Engine->ActiveSampleRate = SampleRate;
        Engine->ClockConfigured = TRUE;
    }

    if (wasRunning) {
        NTSTATUS restartStatus = DsOrcaUsbEnsureStreamingLocked(Engine);
        if (NT_SUCCESS(status)) {
            status = restartStatus;
        }
    }

    KeReleaseMutex(&Engine->ControlMutex, FALSE);
    return status;
}

NTSTATUS DsOrcaUsbControlRequest(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR Request,
    _In_ UCHAR UnitId,
    _In_ UCHAR ControlSelector,
    _In_ UCHAR Channel,
    _Inout_updates_bytes_(*Length) PVOID Buffer,
    _Inout_ PUSHORT Length,
    _In_ BOOLEAN Set
    )
{
    NTSTATUS status;

    if (Engine == NULL || Engine->LowerDo == NULL || Length == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    KeWaitForSingleObject(&Engine->ControlMutex, Executive, KernelMode, FALSE, NULL);
    if (InterlockedCompareExchange(&Engine->DeviceRemoved, 0, 0) != 0) {
        KeReleaseMutex(&Engine->ControlMutex, FALSE);
        return STATUS_DEVICE_REMOVED;
    }

    status = DsOrcaUsbControlTransferRaw(
        Engine,
        Request,
        (USHORT)(((USHORT)ControlSelector << 8u) | Channel),
        (USHORT)(((USHORT)UnitId << 8u) | Engine->Desc.ac_iface),
        Buffer,
        Length,
        Set);

    KeReleaseMutex(&Engine->ControlMutex, FALSE);
    return status;
}

NTSTATUS DsOrcaUsbSetFeatureControl(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR UnitId,
    _In_ UCHAR ControlSelector,
    _In_ UCHAR Channel,
    _Inout_updates_bytes_(Length) PVOID Buffer,
    _In_ USHORT Length,
    _In_ BOOLEAN Set
    )
{
    USHORT ioLen = Length;
    return DsOrcaUsbControlRequest(
        Engine,
        DSORCA_UAC2_REQ_CUR,
        UnitId,
        ControlSelector,
        Channel,
        Buffer,
        &ioLen,
        Set);
}
