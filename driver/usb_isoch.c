#include "driver/driver.h"

static NTSTATUS DsOrcaIsochUrbCompletion(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context
    );

static NTSTATUS DsOrcaIsochSubmitSlot(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _Inout_ PDSORCA_ISOCH_URB_CTX Ctx
    );

static KDEFERRED_ROUTINE DsOrcaIsochResubmitDpc;

static VOID DsOrcaIsochFillOutUrb(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _Inout_ PDSORCA_ISOCH_URB_CTX Ctx
    )
{
    ULONG uframeFrames[DSORCA_UFRAMES_PER_URB];
    ULONG maxFramesPerPkt;
    ULONG totalFrames = 0u;
    ULONG byteOff = 0u;
    ULONG i;
    KIRQL oldIrql;
    PFN_DSORCA_MIXER_PULL_OUT pullCb;
    PVOID mixerCtx;

    maxFramesPerPkt = Engine->PbMaxPacketSize / 6u;
    if (maxFramesPerPkt > DSORCA_MAX_FRAMES_PER_UFRAME) {
        maxFramesPerPkt = DSORCA_MAX_FRAMES_PER_UFRAME;
    }

    KeAcquireSpinLock(&Engine->OutCadenceLock, &oldIrql);
    for (i = 0u; i < DSORCA_UFRAMES_PER_URB; ++i) {
        ULONG f = (ULONG)dsorca_cadence_next_uframe_frames(&Engine->OutCadence);
        if (f > maxFramesPerPkt) {
            f = maxFramesPerPkt;
        }
        uframeFrames[i] = f;
        totalFrames += f;
    }
    KeReleaseSpinLock(&Engine->OutCadenceLock, oldIrql);

    pullCb = Engine->PullCb;
    mixerCtx = Engine->MixerContext;
    if (totalFrames > 0u) {
        if (pullCb != NULL) {
            pullCb(mixerCtx, Ctx->ScratchFrames, totalFrames);
        } else {
            RtlZeroMemory(Ctx->ScratchFrames, totalFrames * 2u * sizeof(INT32));
        }
        dsorca_pack_interleaved_s32_to_s24(
            (const int32_t*)Ctx->ScratchFrames,
            (size_t)totalFrames,
            (uint8_t*)Ctx->Buffer);
    }

    RtlZeroMemory(Ctx->Urb, Ctx->UrbSize);
    Ctx->Urb->UrbHeader.Length = (USHORT)Ctx->UrbSize;
    Ctx->Urb->UrbHeader.Function = URB_FUNCTION_ISOCH_TRANSFER;
    Ctx->Urb->UrbIsochronousTransfer.PipeHandle = Engine->PbPipeHandle;
    Ctx->Urb->UrbIsochronousTransfer.TransferFlags =
        USBD_TRANSFER_DIRECTION_OUT | USBD_START_ISO_TRANSFER_ASAP;
    Ctx->Urb->UrbIsochronousTransfer.TransferBuffer = Ctx->Buffer;
    Ctx->Urb->UrbIsochronousTransfer.TransferBufferMDL = NULL;
    Ctx->Urb->UrbIsochronousTransfer.UrbLink = NULL;
    Ctx->Urb->UrbIsochronousTransfer.StartFrame = 0u;
    Ctx->Urb->UrbIsochronousTransfer.NumberOfPackets = DSORCA_UFRAMES_PER_URB;
    Ctx->Urb->UrbIsochronousTransfer.ErrorCount = 0u;

    for (i = 0u; i < DSORCA_UFRAMES_PER_URB; ++i) {
        ULONG pktBytes = uframeFrames[i] * 6u;
        Ctx->Urb->UrbIsochronousTransfer.IsoPacket[i].Offset = byteOff;
        Ctx->Urb->UrbIsochronousTransfer.IsoPacket[i].Length = pktBytes;
        Ctx->Urb->UrbIsochronousTransfer.IsoPacket[i].Status = 0u;
        byteOff += pktBytes;
    }
    Ctx->Urb->UrbIsochronousTransfer.TransferBufferLength = byteOff;
}

static VOID DsOrcaIsochFillInUrb(
    _In_ PDSORCA_USB_ENGINE Engine,
    _Inout_ PDSORCA_ISOCH_URB_CTX Ctx
    )
{
    ULONG i;

    RtlZeroMemory(Ctx->Urb, Ctx->UrbSize);
    Ctx->Urb->UrbHeader.Length = (USHORT)Ctx->UrbSize;
    Ctx->Urb->UrbHeader.Function = URB_FUNCTION_ISOCH_TRANSFER;
    Ctx->Urb->UrbIsochronousTransfer.PipeHandle = Engine->CapPipeHandle;
    Ctx->Urb->UrbIsochronousTransfer.TransferFlags =
        USBD_TRANSFER_DIRECTION_IN | USBD_START_ISO_TRANSFER_ASAP;
    Ctx->Urb->UrbIsochronousTransfer.TransferBufferLength = Ctx->BufferBytes;
    Ctx->Urb->UrbIsochronousTransfer.TransferBuffer = Ctx->Buffer;
    Ctx->Urb->UrbIsochronousTransfer.TransferBufferMDL = NULL;
    Ctx->Urb->UrbIsochronousTransfer.UrbLink = NULL;
    Ctx->Urb->UrbIsochronousTransfer.StartFrame = 0u;
    Ctx->Urb->UrbIsochronousTransfer.NumberOfPackets = DSORCA_UFRAMES_PER_URB;
    Ctx->Urb->UrbIsochronousTransfer.ErrorCount = 0u;

    for (i = 0u; i < DSORCA_UFRAMES_PER_URB; ++i) {
        Ctx->Urb->UrbIsochronousTransfer.IsoPacket[i].Offset = i * Engine->CapMaxPacketSize;
        Ctx->Urb->UrbIsochronousTransfer.IsoPacket[i].Length = 0u;
        Ctx->Urb->UrbIsochronousTransfer.IsoPacket[i].Status = 0u;
    }
}

static VOID DsOrcaIsochProcessCompletedOutUrb(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ PDSORCA_ISOCH_URB_CTX Ctx,
    _In_ NTSTATUS IrpStatus
    )
{
    ULONG i;

    if (IrpStatus != STATUS_CANCELLED &&
        InterlockedCompareExchange(&Engine->Stopping, 0, 0) == 0) {
        ULONG frames = Ctx->Urb->UrbIsochronousTransfer.TransferBufferLength / 6u;
        if (frames > 0u) {
            InterlockedAdd64(&Engine->PlaybackFrames, (LONG64)frames);
        }

        if (NT_SUCCESS(IrpStatus) && USBD_SUCCESS(Ctx->Urb->UrbHeader.Status)) {
            for (i = 0u; i < Ctx->Urb->UrbIsochronousTransfer.NumberOfPackets; ++i) {
                if (!USBD_SUCCESS(Ctx->Urb->UrbIsochronousTransfer.IsoPacket[i].Status)) {
                    InterlockedIncrement(&Engine->XrunCount);
                }
            }
        } else {
            InterlockedIncrement(&Engine->XrunCount);
        }
    }
}

static VOID DsOrcaIsochProcessCompletedInUrb(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _Inout_ PDSORCA_ISOCH_URB_CTX Ctx,
    _In_ NTSTATUS IrpStatus
    )
{
    ULONG totalInFrames = 0u;
    ULONG maxTotalFrames = DSORCA_UFRAMES_PER_URB * DSORCA_MAX_FRAMES_PER_UFRAME;
    ULONG i;
    PFN_DSORCA_MIXER_PUSH_IN pushCb;
    PVOID mixerCtx;

    if (NT_SUCCESS(IrpStatus)) {
        ULONG numPkts = Ctx->Urb->UrbIsochronousTransfer.NumberOfPackets;
        BOOLEAN pktErr = FALSE;
        if (numPkts > DSORCA_UFRAMES_PER_URB) {
            numPkts = DSORCA_UFRAMES_PER_URB;
        }

        for (i = 0u; i < numPkts; ++i) {
            PUSBD_ISO_PACKET_DESCRIPTOR pkt = &Ctx->Urb->UrbIsochronousTransfer.IsoPacket[i];

            if (!USBD_SUCCESS(pkt->Status)) {
                pktErr = TRUE;
                if (InterlockedCompareExchange(&Engine->Stopping, 0, 0) == 0) {
                    InterlockedIncrement(&Engine->XrunCount);
                }
                continue;
            }

            /* Async IN EP 0x81 legitimately emits 0-length microframes; skip without error. */
            if (pkt->Length == 0u) {
                continue;
            }

            if (pkt->Length >= 6u &&
                pkt->Offset < Ctx->BufferBytes &&
                pkt->Length <= (Ctx->BufferBytes - pkt->Offset)) {
                ULONG frames = pkt->Length / 6u;
                if (frames > (maxTotalFrames - totalInFrames)) {
                    frames = maxTotalFrames - totalInFrames;
                }
                if (frames > 0u) {
                    dsorca_unpack_interleaved_s24_to_s32(
                        (const uint8_t*)(Ctx->Buffer + pkt->Offset),
                        (size_t)frames,
                        (int32_t*)(Ctx->ScratchFrames + (totalInFrames * 2u)));
                    totalInFrames += frames;
                }
            }
        }
        if (!pktErr && !USBD_SUCCESS(Ctx->Urb->UrbHeader.Status) &&
            InterlockedCompareExchange(&Engine->Stopping, 0, 0) == 0) {
            InterlockedIncrement(&Engine->XrunCount);
        }
    } else if (IrpStatus != STATUS_CANCELLED &&
               InterlockedCompareExchange(&Engine->Stopping, 0, 0) == 0) {
        InterlockedIncrement(&Engine->XrunCount);
    }

    if (totalInFrames > 0u) {
        InterlockedAdd64(&Engine->CaptureFrames, (LONG64)totalInFrames);
        pushCb = Engine->PushCb;
        mixerCtx = Engine->MixerContext;
        if (pushCb != NULL) {
            pushCb(mixerCtx, Ctx->ScratchFrames, totalInFrames);
        }
    }
}

static NTSTATUS DsOrcaIsochSubmitSlot(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _Inout_ PDSORCA_ISOCH_URB_CTX Ctx
    )
{
    KIRQL oldIrql;
    PIO_STACK_LOCATION nextStack;

    if (!ExAcquireRundownProtection(&Engine->IsochRundown)) {
        return STATUS_CANCELLED;
    }

    if (InterlockedCompareExchange(&Engine->Stopping, 0, 0) != 0 ||
        InterlockedCompareExchange(&Engine->DeviceRemoved, 0, 0) != 0) {
        ExReleaseRundownProtection(&Engine->IsochRundown);
        return STATUS_CANCELLED;
    }

    if (Ctx->IsIn) {
        DsOrcaIsochFillInUrb(Engine, Ctx);
    } else {
        DsOrcaIsochFillOutUrb(Engine, Ctx);
    }

    KeAcquireSpinLock(&Ctx->Lock, &oldIrql);
    if (InterlockedCompareExchange(&Engine->Stopping, 0, 0) != 0 ||
        InterlockedCompareExchange(&Engine->DeviceRemoved, 0, 0) != 0) {
        KeReleaseSpinLock(&Ctx->Lock, oldIrql);
        ExReleaseRundownProtection(&Engine->IsochRundown);
        return STATUS_CANCELLED;
    }

    IoReuseIrp(Ctx->Irp, STATUS_SUCCESS);
    nextStack = IoGetNextIrpStackLocation(Ctx->Irp);
    nextStack->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    nextStack->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    nextStack->Parameters.Others.Argument1 = Ctx->Urb;

    IoSetCompletionRoutine(
        Ctx->Irp,
        DsOrcaIsochUrbCompletion,
        Ctx,
        TRUE,
        TRUE,
        TRUE);

    InterlockedIncrement(&Engine->PendingUrbCount);
    InterlockedExchange(&Ctx->InFlight, 1);
    KeReleaseSpinLock(&Ctx->Lock, oldIrql);

    (VOID)IoCallDriver(Engine->LowerDo, Ctx->Irp);
    return STATUS_SUCCESS;
}

static VOID DsOrcaIsochResubmitDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2
    )
{
    PDSORCA_ISOCH_URB_CTX ctx = (PDSORCA_ISOCH_URB_CTX)DeferredContext;
    PDSORCA_USB_ENGINE engine;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (ctx == NULL || ctx->Engine == NULL) {
        return;
    }

    engine = ctx->Engine;
    ctx->SyncChainCount = 0u;

    if (InterlockedCompareExchange(&engine->Stopping, 0, 0) == 0 &&
        InterlockedCompareExchange(&engine->DeviceRemoved, 0, 0) == 0) {
        NTSTATUS subStatus = DsOrcaIsochSubmitSlot(engine, ctx);
        if (!NT_SUCCESS(subStatus) &&
            InterlockedCompareExchange(&engine->Stopping, 0, 0) == 0 &&
            InterlockedCompareExchange(&engine->DeviceRemoved, 0, 0) == 0) {
            InterlockedIncrement(&engine->XrunCount);
        }
    }

    if (InterlockedDecrement(&engine->PendingUrbCount) == 0) {
        KeSetEvent(&engine->AllUrbsCompletedEvent, IO_NO_INCREMENT, FALSE);
    }
    ExReleaseRundownProtection(&engine->IsochRundown);
}

static NTSTATUS DsOrcaIsochUrbCompletion(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context
    )
{
    PDSORCA_ISOCH_URB_CTX ctx = (PDSORCA_ISOCH_URB_CTX)Context;
    PDSORCA_USB_ENGINE engine = ctx->Engine;
    NTSTATUS irpStatus = Irp->IoStatus.Status;
    KIRQL oldIrql;
    BOOLEAN canResubmit = TRUE;
    BOOLEAN deferToDpc = FALSE;

    UNREFERENCED_PARAMETER(DeviceObject);

    KeAcquireSpinLock(&ctx->Lock, &oldIrql);
    InterlockedExchange(&ctx->InFlight, 0);
    KeReleaseSpinLock(&ctx->Lock, oldIrql);

    if (irpStatus == STATUS_DEVICE_NOT_CONNECTED ||
        irpStatus == STATUS_NO_SUCH_DEVICE ||
        irpStatus == STATUS_DEVICE_REMOVED) {
        InterlockedExchange(&engine->DeviceRemoved, 1);
        canResubmit = FALSE;
    } else if (irpStatus == STATUS_CANCELLED) {
        canResubmit = FALSE;
    } else if (!Irp->PendingReturned) {
        if (!NT_SUCCESS(irpStatus) || ctx->SyncChainCount >= 4u) {
            deferToDpc = TRUE;
        } else {
            ctx->SyncChainCount++;
        }
    } else {
        ctx->SyncChainCount = 0u;
        if (!NT_SUCCESS(irpStatus)) {
            deferToDpc = TRUE;
        }
    }

    if (ctx->IsIn) {
        DsOrcaIsochProcessCompletedInUrb(engine, ctx, irpStatus);
    } else {
        DsOrcaIsochProcessCompletedOutUrb(engine, ctx, irpStatus);
    }

    if (canResubmit &&
        InterlockedCompareExchange(&engine->Stopping, 0, 0) == 0 &&
        InterlockedCompareExchange(&engine->DeviceRemoved, 0, 0) == 0) {
        if (deferToDpc) {
            if (KeInsertQueueDpc(&ctx->ResubmitDpc, NULL, NULL)) {
                return STATUS_MORE_PROCESSING_REQUIRED;
            }
            if (InterlockedCompareExchange(&engine->Stopping, 0, 0) == 0 &&
                InterlockedCompareExchange(&engine->DeviceRemoved, 0, 0) == 0) {
                InterlockedIncrement(&engine->XrunCount);
            }
        } else if (NT_SUCCESS(DsOrcaIsochSubmitSlot(engine, ctx))) {
            if (InterlockedDecrement(&engine->PendingUrbCount) == 0) {
                KeSetEvent(&engine->AllUrbsCompletedEvent, IO_NO_INCREMENT, FALSE);
            }
            ExReleaseRundownProtection(&engine->IsochRundown);
            return STATUS_MORE_PROCESSING_REQUIRED;
        }
    }

    if (InterlockedDecrement(&engine->PendingUrbCount) == 0) {
        KeSetEvent(&engine->AllUrbsCompletedEvent, IO_NO_INCREMENT, FALSE);
    }
    ExReleaseRundownProtection(&engine->IsochRundown);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static VOID DsOrcaIsochFreeRing(
    _Inout_updates_(DSORCA_URB_RING_MAX_DEPTH) PDSORCA_ISOCH_URB_CTX Ring
    )
{
    ULONG i;

    for (i = 0u; i < DSORCA_URB_RING_MAX_DEPTH; ++i) {
        PDSORCA_ISOCH_URB_CTX ctx = &Ring[i];
        if (ctx->Irp != NULL) {
            IoFreeIrp(ctx->Irp);
            ctx->Irp = NULL;
        }
        if (ctx->Urb != NULL) {
            ExFreePoolWithTag(ctx->Urb, DSORCA_POOL_TAG);
            ctx->Urb = NULL;
        }
        if (ctx->Buffer != NULL) {
            ExFreePoolWithTag(ctx->Buffer, DSORCA_POOL_TAG);
            ctx->Buffer = NULL;
        }
        ctx->BufferBytes = 0u;
        ctx->UrbSize = 0u;
        ctx->InFlight = 0;
    }
}

static VOID DsOrcaIsochFreeRings(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    DsOrcaIsochFreeRing(Engine->OutRing);
    DsOrcaIsochFreeRing(Engine->InRing);
}

static NTSTATUS DsOrcaIsochAllocateRing(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _Out_writes_(DSORCA_URB_RING_MAX_DEPTH) PDSORCA_ISOCH_URB_CTX Ring,
    _In_ ULONG PacketSizeBytes,
    _In_ BOOLEAN IsIn
    )
{
    ULONG i;
    ULONG urbSize = (ULONG)GET_ISO_URB_SIZE(DSORCA_UFRAMES_PER_URB);
    ULONG bufBytes = DSORCA_UFRAMES_PER_URB * PacketSizeBytes;

    if (PacketSizeBytes == 0u || Engine->LowerDo == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    for (i = 0u; i < DSORCA_URB_RING_MAX_DEPTH; ++i) {
        PDSORCA_ISOCH_URB_CTX ctx = &Ring[i];
        RtlZeroMemory(ctx, sizeof(*ctx));
        ctx->Engine = Engine;
        ctx->SlotIndex = i;
        ctx->IsIn = IsIn;
        ctx->BufferBytes = bufBytes;
        ctx->UrbSize = urbSize;
        KeInitializeSpinLock(&ctx->Lock);
        KeInitializeDpc(&ctx->ResubmitDpc, DsOrcaIsochResubmitDpc, ctx);

        ctx->Buffer = (PUCHAR)DsOrcaAllocNonPaged(bufBytes);
        if (ctx->Buffer == NULL) {
            DsOrcaIsochFreeRing(Ring);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(ctx->Buffer, bufBytes);

        ctx->Urb = (PURB)DsOrcaAllocNonPaged(urbSize);
        if (ctx->Urb == NULL) {
            DsOrcaIsochFreeRing(Ring);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        RtlZeroMemory(ctx->Urb, urbSize);

        ctx->Irp = IoAllocateIrp(Engine->LowerDo->StackSize, FALSE);
        if (ctx->Irp == NULL) {
            DsOrcaIsochFreeRing(Ring);
            return STATUS_INSUFFICIENT_RESOURCES;
        }
    }

    return STATUS_SUCCESS;
}

static VOID DsOrcaIsochAbortPipeSafe(
    _In_ PDSORCA_USB_ENGINE Engine,
    _In_opt_ USBD_PIPE_HANDLE PipeHandle
    )
{
    PURB urb;

    if (PipeHandle == NULL || Engine->LowerDo == NULL ||
        InterlockedCompareExchange(&Engine->DeviceRemoved, 0, 0) != 0) {
        return;
    }

    urb = (PURB)DsOrcaAllocNonPaged(sizeof(struct _URB_PIPE_REQUEST));
    if (urb == NULL) {
        return;
    }

    RtlZeroMemory(urb, sizeof(struct _URB_PIPE_REQUEST));
    urb->UrbHeader.Length = (USHORT)sizeof(struct _URB_PIPE_REQUEST);
    urb->UrbHeader.Function = URB_FUNCTION_ABORT_PIPE;
    urb->UrbPipeRequest.PipeHandle = PipeHandle;
    (VOID)DsOrcaUsbSubmitUrbSync(Engine->LowerDo, urb, 500u);
    ExFreePoolWithTag(urb, DSORCA_POOL_TAG);
}

static VOID DsOrcaIsochCancelRingIrps(
    _Inout_updates_(DSORCA_URB_RING_MAX_DEPTH) PDSORCA_ISOCH_URB_CTX Ring
    )
{
    ULONG i;

    for (i = 0u; i < DSORCA_URB_RING_MAX_DEPTH; ++i) {
        PDSORCA_ISOCH_URB_CTX ctx = &Ring[i];
        KIRQL oldIrql;

        /* Barrier with SubmitSlot so IoReuseIrp cannot race with IoCancelIrp. */
        KeAcquireSpinLock(&ctx->Lock, &oldIrql);
        KeReleaseSpinLock(&ctx->Lock, oldIrql);

        if (ctx->Irp != NULL && InterlockedCompareExchange(&ctx->InFlight, 1, 1) == 1) {
            IoCancelIrp(ctx->Irp);
        }
    }
}

NTSTATUS DsOrcaIsochStartLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    NTSTATUS status;
    ULONG i;
    KIRQL oldIrql;

    if (InterlockedCompareExchange(&Engine->IsochRunning, 0, 0) != 0) {
        return STATUS_SUCCESS;
    }

    if (Engine->PbPipeHandle == NULL || Engine->CapPipeHandle == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    status = DsOrcaIsochAllocateRing(Engine, Engine->OutRing, Engine->PbMaxPacketSize, FALSE);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = DsOrcaIsochAllocateRing(Engine, Engine->InRing, Engine->CapMaxPacketSize, TRUE);
    if (!NT_SUCCESS(status)) {
        DsOrcaIsochFreeRings(Engine);
        return status;
    }

    KeAcquireSpinLock(&Engine->OutCadenceLock, &oldIrql);
    dsorca_cadence_init(&Engine->OutCadence, (uint32_t)Engine->ActiveSampleRate);
    KeReleaseSpinLock(&Engine->OutCadenceLock, oldIrql);

    ExReInitializeRundownProtection(&Engine->IsochRundown);
    InterlockedExchange(&Engine->Stopping, 0);
    KeClearEvent(&Engine->AllUrbsCompletedEvent);

    /* Hold a temporary launch reference so early completions cannot drop PendingUrbCount to 0 mid-loop. */
    if (!ExAcquireRundownProtection(&Engine->IsochRundown)) {
        DsOrcaIsochFreeRings(Engine);
        return STATUS_UNSUCCESSFUL;
    }
    InterlockedIncrement(&Engine->PendingUrbCount);
    InterlockedExchange(&Engine->IsochRunning, 1);

    Engine->ActiveRingDepth = (InterlockedCompareExchange(&Engine->SafeModeEnabled, 0, 0) != 0)
        ? DSORCA_URB_RING_MAX_DEPTH
        : DSORCA_URB_RING_NORMAL_DEPTH;

    for (i = 0u; i < Engine->ActiveRingDepth; ++i) {
        status = DsOrcaIsochSubmitSlot(Engine, &Engine->InRing[i]);
        if (!NT_SUCCESS(status)) {
            break;
        }
        status = DsOrcaIsochSubmitSlot(Engine, &Engine->OutRing[i]);
        if (!NT_SUCCESS(status)) {
            break;
        }
    }

    if (InterlockedDecrement(&Engine->PendingUrbCount) == 0) {
        KeSetEvent(&Engine->AllUrbsCompletedEvent, IO_NO_INCREMENT, FALSE);
    }
    ExReleaseRundownProtection(&Engine->IsochRundown);

    if (!NT_SUCCESS(status) ||
        InterlockedCompareExchange(&Engine->PendingUrbCount, 0, 0) == 0) {
        DsOrcaIsochStopAndDrainLocked(Engine);
        return NT_SUCCESS(status) ? STATUS_UNSUCCESSFUL : status;
    }

    return STATUS_SUCCESS;
}

VOID DsOrcaIsochStopAndDrainLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine
    )
{
    ULONG retry;
    LARGE_INTEGER waitSlice;
    BOOLEAN hadActivity;

    if (Engine == NULL) {
        return;
    }

    hadActivity = (InterlockedCompareExchange(&Engine->IsochRunning, 0, 0) != 0);
    InterlockedExchange(&Engine->Stopping, 1);

    if (InterlockedCompareExchange(&Engine->PendingUrbCount, 0, 0) > 0) {
        DsOrcaIsochCancelRingIrps(Engine->OutRing);
        DsOrcaIsochCancelRingIrps(Engine->InRing);

        waitSlice.QuadPart = -10000LL * 50LL;
        for (retry = 0u; retry < 4u; ++retry) {
            if (KeWaitForSingleObject(
                    &Engine->AllUrbsCompletedEvent,
                    Executive,
                    KernelMode,
                    FALSE,
                    &waitSlice) != STATUS_TIMEOUT) {
                break;
            }
            DsOrcaIsochCancelRingIrps(Engine->OutRing);
            DsOrcaIsochCancelRingIrps(Engine->InRing);
        }

        if (InterlockedCompareExchange(&Engine->PendingUrbCount, 0, 0) > 0) {
            DsOrcaIsochAbortPipeSafe(Engine, Engine->PbPipeHandle);
            DsOrcaIsochAbortPipeSafe(Engine, Engine->CapPipeHandle);
            DsOrcaIsochCancelRingIrps(Engine->OutRing);
            DsOrcaIsochCancelRingIrps(Engine->InRing);
            KeWaitForSingleObject(
                &Engine->AllUrbsCompletedEvent,
                Executive,
                KernelMode,
                FALSE,
                NULL);
        }
    }

    KeFlushQueuedDpcs();
    ExWaitForRundownProtectionRelease(&Engine->IsochRundown);
    InterlockedExchange(&Engine->IsochRunning, 0);
    DsOrcaIsochFreeRings(Engine);

    if (hadActivity && Engine->BusRestartCb != NULL && Engine->MixerContext != NULL) {
        Engine->BusRestartCb(Engine->MixerContext);
    }
}
