#include <portcls.h>
#include "driver/driver.h"

static const ULONG g_DsOrcaQ15NegDbTable[46] = {
    32768u, 29205u, 26029u, 23198u, 20675u, 18427u, 16423u, 14637u,
    13045u, 11627u, 10362u,  9235u,  8231u,  7336u,  6538u,  5827u,
     5193u,  4629u,  4125u,  3677u,  3277u,  2920u,  2603u,  2320u,
     2068u,  1843u,  1642u,  1464u,  1305u,  1163u,  1036u,   924u,
      823u,   734u,   654u,   583u,   519u,   463u,   413u,   368u,
      328u,   292u,   260u,   232u,   207u,   184u
};

extern "C" ULONG DsOrcaTopologyDbKsToQ15(
    _In_ LONG DbKs
    )
{
    LONG negDbKs;
    ULONG wholeDb;
    ULONG frac;
    ULONG q0;
    ULONG q1;

    if (DbKs >= 0) {
        return 32768u;
    }
    if (DbKs <= (-60 * 65536)) {
        return 0u;
    }

    negDbKs = -DbKs;
    wholeDb = (ULONG)(negDbKs >> 16);
    if (wholeDb >= 45u) {
        return g_DsOrcaQ15NegDbTable[45];
    }

    frac = (ULONG)(negDbKs & 0xFFFF);
    q0 = g_DsOrcaQ15NegDbTable[wholeDb];
    q1 = g_DsOrcaQ15NegDbTable[wholeDb + 1u];
    return q0 - (((q0 - q1) * frac + 32768u) >> 16);
}

static VOID DsOrcaApplySoftGainS32(
    _Inout_updates_(Frames * 2) INT32* Interleaved,
    _In_ ULONG Frames,
    _In_ BOOLEAN ApplyMute,
    _In_ BOOLEAN Muted,
    _In_ BOOLEAN ApplyVol,
    _In_reads_(2) const ULONG GainQ15[2]
    )
{
    ULONG i;

    if (ApplyMute && Muted) {
        RtlZeroMemory(Interleaved, Frames * 2u * sizeof(INT32));
        return;
    }
    if (!ApplyVol || (GainQ15[0] >= 32768u && GainQ15[1] >= 32768u)) {
        return;
    }

    for (i = 0u; i < Frames; ++i) {
        LONGLONG l = ((LONGLONG)Interleaved[i * 2u + 0u] * (LONGLONG)GainQ15[0]) >> 15;
        LONGLONG r = ((LONGLONG)Interleaved[i * 2u + 1u] * (LONGLONG)GainQ15[1]) >> 15;
        Interleaved[i * 2u + 0u] = (INT32)l;
        Interleaved[i * 2u + 1u] = (INT32)r;
    }
}

static BOOLEAN DsOrcaWaveRtIsRateSupported(
    _In_ const DSORCA_USB_ENGINE* Engine,
    _In_ ULONG SampleRate
    )
{
    ULONG i;
    if (Engine == NULL || Engine->NumSupportedRates == 0u) {
        return (SampleRate == 44100u || SampleRate == 48000u ||
                SampleRate == 88200u || SampleRate == 96000u ||
                SampleRate == 176400u || SampleRate == 192000u)
            ? TRUE
            : FALSE;
    }
    for (i = 0u; i < Engine->NumSupportedRates; ++i) {
        if (Engine->SupportedRates[i] == SampleRate) {
            return TRUE;
        }
    }
    return FALSE;
}

static ULONG DsOrcaCalcCaptureFifoCapacity(
    _In_ ULONG SampleRate
    )
{
    ULONG ringDepthFrames = ((SampleRate * DSORCA_URB_RING_DEPTH) + 999u) / 1000u;
    ULONG cap = ringDepthFrames * 6u;
    if (cap < 2048u) {
        cap = 2048u;
    }
    if (cap > DSORCA_CAPTURE_FIFO_MAX_FRAMES) {
        cap = DSORCA_CAPTURE_FIFO_MAX_FRAMES;
    }
    return cap;
}

static VOID DsOrcaInitCaptureFifoWithPrefill(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer,
    _In_ ULONG SampleRate,
    _In_ BOOLEAN IsHotStart
    )
{
    ULONG cap;
    ULONG prefill;

    if (Mixer->CaptureFifoStorage == NULL) {
        return;
    }

    cap = DsOrcaCalcCaptureFifoCapacity(SampleRate);
    Mixer->CaptureFifoCapacity = cap;
    dsorca_fifo_init(&Mixer->CaptureFifo, Mixer->CaptureFifoStorage, (size_t)cap);

    prefill = IsHotStart ? (cap / 2u) : ((cap * 5u) / 8u);
    if (prefill > cap) {
        prefill = cap;
    }
    RtlZeroMemory(Mixer->CaptureFifoStorage, (SIZE_T)prefill * 2u * sizeof(INT32));
    Mixer->CaptureFifo.write_pos = (size_t)(prefill % cap);
    Mixer->CaptureFifo.fill_frames = (size_t)prefill;
}

extern "C" NTSTATUS DsOrcaMixerInit(
    _Out_ PDSORCA_ENGINE_MIXER Mixer,
    _In_ PDSORCA_USB_ENGINE Engine
    )
{
    SIZE_T fifoBytes;

    if (Mixer == NULL || Engine == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(Mixer, sizeof(*Mixer));
    KeInitializeSpinLock(&Mixer->Lock);
    Mixer->Engine = Engine;

    fifoBytes = (SIZE_T)DSORCA_CAPTURE_FIFO_MAX_FRAMES * 2u * sizeof(INT32);
    Mixer->CaptureFifoStorage = (INT32*)DsOrcaAllocNonPaged(fifoBytes);
    if (Mixer->CaptureFifoStorage == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Mixer->CaptureFifoStorage, fifoBytes);

    DsOrcaInitCaptureFifoWithPrefill(
        Mixer,
        (Engine->ActiveSampleRate != 0u) ? Engine->ActiveSampleRate : DSORCA_DEFAULT_SAMPLE_RATE,
        FALSE);

    dsorca_src_init(&Mixer->RenderSrc, DSORCA_DEFAULT_SAMPLE_RATE, DSORCA_DEFAULT_SAMPLE_RATE);
    dsorca_src_init(&Mixer->CaptureSrc, DSORCA_DEFAULT_SAMPLE_RATE, DSORCA_DEFAULT_SAMPLE_RATE);

    Mixer->Topology.PlaybackMinKs = -45 * 65536;
    Mixer->Topology.PlaybackMaxKs = 0;
    Mixer->Topology.PlaybackStepKs = 65536;
    Mixer->Topology.CaptureMinKs = -15 * 65536;
    Mixer->Topology.CaptureMaxKs = 0;
    Mixer->Topology.CaptureStepKs = 65536;
    Mixer->Topology.PlaybackSoftGainQ15[0] = 32768u;
    Mixer->Topology.PlaybackSoftGainQ15[1] = 32768u;
    Mixer->Topology.CaptureSoftGainQ15[0] = 32768u;
    Mixer->Topology.CaptureSoftGainQ15[1] = 32768u;

    Mixer->WaveRtRender.IsCapture = FALSE;
    Mixer->WaveRtCapture.IsCapture = TRUE;

    return STATUS_SUCCESS;
}

extern "C" VOID DsOrcaMixerCleanup(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer
    )
{
    if (Mixer == NULL) {
        return;
    }
    if (Mixer->CaptureFifoStorage != NULL) {
        ExFreePoolWithTag(Mixer->CaptureFifoStorage, DSORCA_POOL_TAG);
        Mixer->CaptureFifoStorage = NULL;
    }
    Mixer->CaptureFifo.storage = NULL;
    Mixer->CaptureFifo.capacity_frames = 0u;
    Mixer->CaptureFifo.fill_frames = 0u;
}

extern "C" VOID DsOrcaMixerResetCaptureFifoForAsio(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer,
    _In_ BOOLEAN IsHotStart
    )
{
    KIRQL oldIrql;
    ULONG rate;

    if (Mixer == NULL || Mixer->Engine == NULL) {
        return;
    }

    KeAcquireSpinLock(&Mixer->Lock, &oldIrql);
    rate = (Mixer->Engine->ActiveSampleRate != 0u)
        ? Mixer->Engine->ActiveSampleRate
        : DSORCA_DEFAULT_SAMPLE_RATE;
    DsOrcaInitCaptureFifoWithPrefill(Mixer, rate, IsHotStart);
    KeReleaseSpinLock(&Mixer->Lock, oldIrql);
}

extern "C" VOID DsOrcaMixerOnHardwareRateChanged(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer,
    _In_ ULONG NewHwRate
    )
{
    KIRQL oldIrql;

    if (Mixer == NULL || NewHwRate == 0u) {
        return;
    }

    KeAcquireSpinLock(&Mixer->Lock, &oldIrql);
    if (Mixer->WaveRtRender.Active && Mixer->WaveRtRender.SampleRate != 0u) {
        if (Mixer->RenderSrc.in_rate != Mixer->WaveRtRender.SampleRate ||
            Mixer->RenderSrc.out_rate != NewHwRate) {
            INT32 pl = Mixer->RenderSrc.prev_l;
            INT32 pr = Mixer->RenderSrc.prev_r;
            dsorca_src_init(&Mixer->RenderSrc, Mixer->WaveRtRender.SampleRate, NewHwRate);
            Mixer->RenderSrc.prev_l = pl;
            Mixer->RenderSrc.prev_r = pr;
        }
    }
    if (Mixer->WaveRtCapture.Active && Mixer->WaveRtCapture.SampleRate != 0u) {
        if (Mixer->CaptureSrc.in_rate != NewHwRate ||
            Mixer->CaptureSrc.out_rate != Mixer->WaveRtCapture.SampleRate) {
            INT32 pl = Mixer->CaptureSrc.prev_l;
            INT32 pr = Mixer->CaptureSrc.prev_r;
            dsorca_src_init(&Mixer->CaptureSrc, NewHwRate, Mixer->WaveRtCapture.SampleRate);
            Mixer->CaptureSrc.prev_l = pl;
            Mixer->CaptureSrc.prev_r = pr;
        }
    }
    KeReleaseSpinLock(&Mixer->Lock, oldIrql);
}

extern "C" VOID DsOrcaMixerOnBusRestart(
    _In_ PVOID Context
    )
{
    PDSORCA_ENGINE_MIXER mixer = (PDSORCA_ENGINE_MIXER)Context;
    KIRQL oldIrql;

    if (mixer == NULL || mixer->Engine == NULL) {
        return;
    }

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    mixer->LastObservedPlaybackFrames =
        InterlockedCompareExchange64(&mixer->Engine->PlaybackFrames, 0, 0);

    if (mixer->WaveRtRender.Active != 0 && mixer->WaveRtRender.BufferBytes > 0u) {
        PDSORCA_WAVERT_SLOT slot = &mixer->WaveRtRender;
        ULONG i;

        slot->TotalPlayedBytes = slot->TotalConsumedBytes;
        slot->PendingHead = 0u;
        slot->PendingTail = 0u;
        slot->PendingCount = 0u;
        slot->PreRollSkipHwFrames = 0u;

        if (slot->NotificationCount > 0u && slot->EventCount > 0u) {
            ULONG periodBytes = slot->BufferBytes / slot->NotificationCount;
            if (periodBytes > 0u) {
                ULONG64 curPeriod = slot->TotalPlayedBytes / (ULONG64)periodBytes;
                if (curPeriod > slot->LastNotifiedPeriod) {
                    slot->LastNotifiedPeriod = curPeriod;
                    for (i = 0u; i < slot->EventCount; ++i) {
                        if (slot->NotificationEvents[i] != NULL) {
                            KeSetEvent(slot->NotificationEvents[i], IO_NO_INCREMENT, FALSE);
                        }
                    }
                }
            }
        }
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);
}

static VOID DsOrcaWaveRtNotifyPositionLocked(
    _Inout_ PDSORCA_WAVERT_SLOT Slot,
    _In_ ULONG HwFramesCompleted
    )
{
    ULONG remHw = HwFramesCompleted;
    ULONG i;

    if (!Slot->Active || Slot->BufferBytes == 0u) {
        return;
    }

    if (!Slot->IsCapture) {
        if (Slot->PreRollSkipHwFrames > 0u && remHw > 0u) {
            ULONG skip = (remHw < Slot->PreRollSkipHwFrames) ? remHw : Slot->PreRollSkipHwFrames;
            Slot->PreRollSkipHwFrames -= skip;
            remHw -= skip;
        }

        while (remHw > 0u && Slot->PendingCount > 0u) {
            PDSORCA_WAVERT_PENDING head = &Slot->Pending[Slot->PendingHead];
            if (remHw >= head->HwFrames) {
                Slot->TotalPlayedBytes += (ULONG64)head->WdmBytes;
                remHw -= head->HwFrames;
                Slot->PendingHead = (Slot->PendingHead + 1u) % DSORCA_WAVERT_PENDING_CAP;
                Slot->PendingCount--;
            } else {
                ULONG advBytes = (ULONG)(((ULONGLONG)head->WdmBytes * (ULONGLONG)remHw) / (ULONGLONG)head->HwFrames);
                if (Slot->BlockAlign > 0u) {
                    advBytes -= (advBytes % Slot->BlockAlign);
                }
                if (advBytes > head->WdmBytes) {
                    advBytes = head->WdmBytes;
                }
                Slot->TotalPlayedBytes += (ULONG64)advBytes;
                head->WdmBytes -= advBytes;
                head->HwFrames -= remHw;
                remHw = 0u;
            }
        }

        if (Slot->TotalPlayedBytes > Slot->TotalConsumedBytes) {
            Slot->TotalPlayedBytes = Slot->TotalConsumedBytes;
        }
    }

    if (Slot->NotificationCount > 0u && Slot->EventCount > 0u) {
        ULONG periodBytes = Slot->BufferBytes / Slot->NotificationCount;
        if (periodBytes > 0u) {
            ULONG64 curPeriod = Slot->TotalPlayedBytes / (ULONG64)periodBytes;
            if (curPeriod > Slot->LastNotifiedPeriod) {
                Slot->LastNotifiedPeriod = curPeriod;
                for (i = 0u; i < Slot->EventCount; ++i) {
                    if (Slot->NotificationEvents[i] != NULL) {
                        KeSetEvent(Slot->NotificationEvents[i], IO_NO_INCREMENT, FALSE);
                    }
                }
            }
        }
    }
}

extern "C" VOID DsOrcaWaveRtNotifyPosition(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer,
    _In_ BOOLEAN IsCapture,
    _In_ ULONG HwFramesCompleted
    )
{
    KIRQL oldIrql;

    if (Mixer == NULL) {
        return;
    }

    KeAcquireSpinLock(&Mixer->Lock, &oldIrql);
    DsOrcaWaveRtNotifyPositionLocked(
        IsCapture ? &Mixer->WaveRtCapture : &Mixer->WaveRtRender,
        HwFramesCompleted);
    KeReleaseSpinLock(&Mixer->Lock, oldIrql);
}

static VOID DsOrcaSyncRenderCompletionLocked(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer
    )
{
    LONG64 curPb;

    if (Mixer->Engine == NULL) {
        return;
    }

    curPb = InterlockedCompareExchange64(&Mixer->Engine->PlaybackFrames, 0, 0);
    if (curPb > Mixer->LastObservedPlaybackFrames) {
        ULONG delta = (ULONG)(curPb - Mixer->LastObservedPlaybackFrames);
        Mixer->LastObservedPlaybackFrames = curPb;
        if (Mixer->WaveRtRender.Active) {
            DsOrcaWaveRtNotifyPositionLocked(&Mixer->WaveRtRender, delta);
        }
    } else if (curPb < Mixer->LastObservedPlaybackFrames) {
        Mixer->LastObservedPlaybackFrames = curPb;
    }
}

static VOID DsOrcaReadCyclicWaveRtFrames(
    _In_ const DSORCA_WAVERT_SLOT* Slot,
    _In_ ULONG StartByteOffset,
    _In_ ULONG Frames,
    _Out_writes_(Frames * 2) INT32* DstInterleaved
    )
{
    const PUCHAR base = (const PUCHAR)Slot->BufferVirt;
    ULONG byteOffset = StartByteOffset % Slot->BufferBytes;
    ULONG remainingFrames = Frames;
    ULONG dstIdx = 0u;

    while (remainingFrames > 0u) {
        ULONG bytesAvail = Slot->BufferBytes - byteOffset;
        ULONG framesAvail = bytesAvail / Slot->BlockAlign;
        ULONG chunkFrames = (remainingFrames < framesAvail) ? remainingFrames : framesAvail;

        if (chunkFrames == 0u) {
            /* BufferBytes is always aligned to BlockAlign; zero-fill defensive fallback */
            RtlZeroMemory(DstInterleaved + dstIdx * 2u, (SIZE_T)remainingFrames * 2u * sizeof(INT32));
            break;
        }

        if (Slot->BlockAlign == 6u) {
            dsorca_unpack_interleaved_s24_to_s32(
                (const uint8_t*)(base + byteOffset),
                (size_t)chunkFrames,
                (int32_t*)(DstInterleaved + dstIdx * 2u));
        } else {
            RtlCopyMemory(
                DstInterleaved + dstIdx * 2u,
                base + byteOffset,
                (SIZE_T)chunkFrames * 2u * sizeof(INT32));
        }

        byteOffset = (byteOffset + chunkFrames * Slot->BlockAlign) % Slot->BufferBytes;
        dstIdx += chunkFrames;
        remainingFrames -= chunkFrames;
    }
}

static VOID DsOrcaWriteCyclicWaveRtFrames(
    _Inout_ DSORCA_WAVERT_SLOT* Slot,
    _In_reads_(Frames * 2) const INT32* SrcInterleaved,
    _In_ ULONG Frames
    )
{
    PUCHAR base = (PUCHAR)Slot->BufferVirt;
    ULONG byteOffset = Slot->WriteOffsetBytes % Slot->BufferBytes;
    ULONG remainingFrames = Frames;
    ULONG srcIdx = 0u;

    while (remainingFrames > 0u) {
        ULONG bytesAvail = Slot->BufferBytes - byteOffset;
        ULONG framesAvail = bytesAvail / Slot->BlockAlign;
        ULONG chunkFrames = (remainingFrames < framesAvail) ? remainingFrames : framesAvail;

        if (chunkFrames == 0u) {
            break;
        }

        if (Slot->BlockAlign == 6u) {
            dsorca_pack_interleaved_s32_to_s24(
                (const int32_t*)(SrcInterleaved + srcIdx * 2u),
                (size_t)chunkFrames,
                (uint8_t*)(base + byteOffset));
        } else {
            RtlCopyMemory(
                base + byteOffset,
                SrcInterleaved + srcIdx * 2u,
                (SIZE_T)chunkFrames * 2u * sizeof(INT32));
        }

        byteOffset = (byteOffset + chunkFrames * Slot->BlockAlign) % Slot->BufferBytes;
        srcIdx += chunkFrames;
        remainingFrames -= chunkFrames;
    }

    Slot->WriteOffsetBytes = byteOffset;
    Slot->TotalConsumedBytes += (ULONG64)Frames * (ULONG64)Slot->BlockAlign;
    Slot->TotalPlayedBytes += (ULONG64)Frames * (ULONG64)Slot->BlockAlign;
}

static VOID DsOrcaRecordPendingWaveRtRender(
    _Inout_ DSORCA_WAVERT_SLOT* Slot,
    _In_ ULONG HwFrames,
    _In_ ULONG WdmBytes
    )
{
    if (Slot->PendingCount < DSORCA_WAVERT_PENDING_CAP) {
        Slot->Pending[Slot->PendingTail].HwFrames = HwFrames;
        Slot->Pending[Slot->PendingTail].WdmBytes = WdmBytes;
        Slot->PendingTail = (Slot->PendingTail + 1u) % DSORCA_WAVERT_PENDING_CAP;
        Slot->PendingCount++;
    } else {
        ULONG lastIdx = (Slot->PendingTail + DSORCA_WAVERT_PENDING_CAP - 1u) % DSORCA_WAVERT_PENDING_CAP;
        Slot->Pending[lastIdx].HwFrames += HwFrames;
        Slot->Pending[lastIdx].WdmBytes += WdmBytes;
    }
}

extern "C" VOID DsOrcaMixerPullRenderFrames(
    _In_ PVOID Context,
    _Out_writes_(Frames * 2) INT32* OutInterleavedFrames,
    _In_ ULONG Frames
    )
{
    PDSORCA_ENGINE_MIXER mixer = (PDSORCA_ENGINE_MIXER)Context;
    KIRQL oldIrql;
    ULONG hwRate;
    ULONG offset = 0u;

    if (OutInterleavedFrames == NULL || Frames == 0u) {
        return;
    }
    if (mixer == NULL || mixer->Engine == NULL) {
        RtlZeroMemory(OutInterleavedFrames, (SIZE_T)Frames * 2u * sizeof(INT32));
        return;
    }

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);

    DsOrcaSyncRenderCompletionLocked(mixer);
    hwRate = (mixer->Engine->ActiveSampleRate != 0u)
        ? mixer->Engine->ActiveSampleRate
        : DSORCA_DEFAULT_SAMPLE_RATE;

    while (offset < Frames) {
        ULONG chunk = Frames - offset;
        BOOLEAN renderActive = (mixer->WaveRtRender.Active != 0 &&
                                mixer->WaveRtRender.BufferVirt != NULL &&
                                mixer->WaveRtRender.BlockAlign >= 6u &&
                                mixer->WaveRtRender.BufferBytes >= mixer->WaveRtRender.BlockAlign)
            ? TRUE
            : FALSE;
        BOOLEAN asioActive = (mixer->AsioSlot.Active != 0 &&
                              mixer->AsioSlot.SharedHeader != NULL &&
                              mixer->AsioSlot.BufferSamples > 0u)
            ? TRUE
            : FALSE;
        INT32* outPtr = OutInterleavedFrames + (offset * 2u);

        if (chunk > 64u) {
            chunk = 64u;
        }

        if (renderActive) {
            PDSORCA_WAVERT_SLOT rSlot = &mixer->WaveRtRender;
            ULONG inNeeded;
            size_t inConsumed = 0u;
            size_t outProduced = 0u;
            ULONG consumedBytes;

            if (mixer->RenderSrc.in_rate != rSlot->SampleRate ||
                mixer->RenderSrc.out_rate != hwRate) {
                INT32 pl = mixer->RenderSrc.prev_l;
                INT32 pr = mixer->RenderSrc.prev_r;
                dsorca_src_init(&mixer->RenderSrc, rSlot->SampleRate, hwRate);
                mixer->RenderSrc.prev_l = pl;
                mixer->RenderSrc.prev_r = pr;
            }

            if (rSlot->SampleRate == hwRate && mixer->RenderSrc.frac_q32 == 0ULL) {
                inNeeded = chunk;
            } else {
                inNeeded = (ULONG)(((ULONGLONG)chunk * (ULONGLONG)rSlot->SampleRate + (ULONGLONG)hwRate - 1ULL) /
                                   (ULONGLONG)hwRate) +
                           (rSlot->SampleRate / hwRate) + 4u;
                if (inNeeded > DSORCA_MIXER_SCRATCH_FRAMES) {
                    inNeeded = DSORCA_MIXER_SCRATCH_FRAMES;
                }
            }

            DsOrcaReadCyclicWaveRtFrames(rSlot, rSlot->ReadOffsetBytes, inNeeded, mixer->RenderWdmInScratch);
            outProduced = dsorca_src_process_interleaved_s32(
                &mixer->RenderSrc,
                (const int32_t*)mixer->RenderWdmInScratch,
                (size_t)inNeeded,
                &inConsumed,
                (int32_t*)mixer->RenderWdmOutScratch,
                (size_t)chunk);

            if (outProduced < (size_t)chunk) {
                RtlZeroMemory(
                    mixer->RenderWdmOutScratch + (outProduced * 2u),
                    ((SIZE_T)chunk - outProduced) * 2u * sizeof(INT32));
            }

            consumedBytes = (ULONG)inConsumed * rSlot->BlockAlign;
            rSlot->ReadOffsetBytes = (rSlot->ReadOffsetBytes + consumedBytes) % rSlot->BufferBytes;
            rSlot->TotalConsumedBytes += (ULONG64)consumedBytes;
            DsOrcaRecordPendingWaveRtRender(rSlot, chunk, consumedBytes);

            if (mixer->Topology.UseSoftPlaybackVol || mixer->Topology.UseSoftPlaybackMute) {
                DsOrcaApplySoftGainS32(
                    mixer->RenderWdmOutScratch,
                    chunk,
                    mixer->Topology.UseSoftPlaybackMute,
                    mixer->Topology.PlaybackMuted,
                    mixer->Topology.UseSoftPlaybackVol,
                    mixer->Topology.PlaybackSoftGainQ15);
            }
        }

        if (asioActive) {
            PDSORCA_ASIO_SLOT asio = &mixer->AsioSlot;
            ULONG asioRem = chunk;
            ULONG asioOff = 0u;

            while (asioRem > 0u) {
                ULONG availInHalf = asio->BufferSamples - asio->FrameCursor;
                ULONG step = (asioRem < availInHalf) ? asioRem : availInHalf;
                ULONG kh = asio->KernelHalf & 1u;
                ULONG cur = asio->FrameCursor;
                const INT32* asioL = asio->OutCh[0][kh];
                const INT32* asioR = asio->OutCh[1][kh];
                INT32* inL = asio->InCh[0][kh];
                INT32* inR = asio->InCh[1][kh];
                size_t popped;
                ULONG f;

                dsorca_mix_render_planes(
                    (asioL != NULL) ? (const int32_t*)(asioL + cur) : NULL,
                    (asioR != NULL) ? (const int32_t*)(asioR + cur) : NULL,
                    renderActive ? (const int32_t*)(mixer->RenderWdmOutScratch + (asioOff * 2u)) : NULL,
                    (size_t)step,
                    (int32_t*)(outPtr + (asioOff * 2u)));

                popped = dsorca_fifo_pop_resampled(
                    &mixer->CaptureFifo,
                    (int32_t*)mixer->AsioPopScratch,
                    (size_t)step);
                if (popped < (size_t)step) {
                    RtlZeroMemory(
                        mixer->AsioPopScratch + (popped * 2u),
                        ((SIZE_T)step - popped) * 2u * sizeof(INT32));
                }

                if (inL != NULL && inR != NULL) {
                    for (f = 0u; f < step; ++f) {
                        inL[cur + f] = mixer->AsioPopScratch[f * 2u + 0u];
                        inR[cur + f] = mixer->AsioPopScratch[f * 2u + 1u];
                    }
                }

                asio->FrameCursor += step;
                if (asio->FrameCursor >= asio->BufferSamples) {
                    ULONG userHalf = kh;
                    LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);

                    asio->FrameCursor = 0u;
                    asio->KernelHalf = kh ^ 1u;
                    asio->SamplePosition += (ULONG64)asio->BufferSamples;

                    asio->SharedHeader->sample_position = asio->SamplePosition;
                    asio->SharedHeader->qpc_timestamp = (uint64_t)qpc.QuadPart;
                    asio->SharedHeader->xrun_count =
                        (uint32_t)InterlockedCompareExchange(&mixer->Engine->XrunCount, 0, 0);
                    KeMemoryBarrier();
                    asio->SharedHeader->active_buffer_index = (uint32_t)userHalf;
                    KeMemoryBarrier();

                    if (asio->SwitchEvent != NULL) {
                        KeSetEvent(asio->SwitchEvent, IO_NO_INCREMENT, FALSE);
                    }
                }

                asioOff += step;
                asioRem -= step;
            }
        } else if (renderActive) {
            RtlCopyMemory(outPtr, mixer->RenderWdmOutScratch, (SIZE_T)chunk * 2u * sizeof(INT32));
        } else {
            RtlZeroMemory(outPtr, (SIZE_T)chunk * 2u * sizeof(INT32));
        }

        offset += chunk;
    }

    KeReleaseSpinLock(&mixer->Lock, oldIrql);
}

extern "C" VOID DsOrcaMixerPushCaptureFrames(
    _In_ PVOID Context,
    _In_reads_(Frames * 2) const INT32* InInterleavedFrames,
    _In_ ULONG Frames
    )
{
    PDSORCA_ENGINE_MIXER mixer = (PDSORCA_ENGINE_MIXER)Context;
    KIRQL oldIrql;
    ULONG hwRate;

    if (mixer == NULL || mixer->Engine == NULL || InInterleavedFrames == NULL || Frames == 0u) {
        return;
    }

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);

    if (mixer->AsioSlot.Active != 0) {
        dsorca_fifo_push(&mixer->CaptureFifo, (const int32_t*)InInterleavedFrames, (size_t)Frames);
    }

    if (mixer->WaveRtCapture.Active != 0 &&
        mixer->WaveRtCapture.BufferVirt != NULL &&
        mixer->WaveRtCapture.BlockAlign >= 6u &&
        mixer->WaveRtCapture.BufferBytes >= mixer->WaveRtCapture.BlockAlign) {
        PDSORCA_WAVERT_SLOT cSlot = &mixer->WaveRtCapture;
        ULONG inOffset = 0u;

        hwRate = (mixer->Engine->ActiveSampleRate != 0u)
            ? mixer->Engine->ActiveSampleRate
            : DSORCA_DEFAULT_SAMPLE_RATE;

        if (mixer->CaptureSrc.in_rate != hwRate ||
            mixer->CaptureSrc.out_rate != cSlot->SampleRate) {
            INT32 pl = mixer->CaptureSrc.prev_l;
            INT32 pr = mixer->CaptureSrc.prev_r;
            dsorca_src_init(&mixer->CaptureSrc, hwRate, cSlot->SampleRate);
            mixer->CaptureSrc.prev_l = pl;
            mixer->CaptureSrc.prev_r = pr;
        }

        while (inOffset < Frames) {
            size_t consumed = 0u;
            size_t produced = dsorca_src_process_interleaved_s32(
                &mixer->CaptureSrc,
                (const int32_t*)(InInterleavedFrames + (inOffset * 2u)),
                (size_t)(Frames - inOffset),
                &consumed,
                (int32_t*)mixer->CaptureWdmOutScratch,
                DSORCA_MIXER_SCRATCH_FRAMES);

            if (produced > 0u) {
                if (mixer->Topology.UseSoftCaptureVol || mixer->Topology.UseSoftCaptureMute) {
                    DsOrcaApplySoftGainS32(
                        mixer->CaptureWdmOutScratch,
                        (ULONG)produced,
                        mixer->Topology.UseSoftCaptureMute,
                        mixer->Topology.CaptureMuted,
                        mixer->Topology.UseSoftCaptureVol,
                        mixer->Topology.CaptureSoftGainQ15);
                }
                DsOrcaWriteCyclicWaveRtFrames(cSlot, mixer->CaptureWdmOutScratch, (ULONG)produced);
            }

            if (consumed == 0u && produced == 0u) {
                break;
            }
            inOffset += (ULONG)consumed;
        }

        DsOrcaWaveRtNotifyPositionLocked(cSlot, 0u);
    }

    KeReleaseSpinLock(&mixer->Lock, oldIrql);
}

/* =========================================================================
 * PortCls IMiniportWaveRT & IMiniportWaveRTStreamNotification
 * ========================================================================= */

#define DSORCA_MAKE_AUDIORANGE(freq, bits) \
    { \
        { \
            sizeof(KSDATARANGE_AUDIO), \
            0u, \
            (ULONG)(2u * (bits / 8u)), \
            0u, \
            STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO), \
            STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM), \
            STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) \
        }, \
        2u, \
        (bits), \
        (bits), \
        (freq), \
        (freq) \
    }

static KSDATARANGE_AUDIO g_DsOrcaWavePinDataRanges[] = {
    DSORCA_MAKE_AUDIORANGE(48000u, 32u),
    DSORCA_MAKE_AUDIORANGE(48000u, 24u),
    DSORCA_MAKE_AUDIORANGE(44100u, 32u),
    DSORCA_MAKE_AUDIORANGE(44100u, 24u),
    DSORCA_MAKE_AUDIORANGE(88200u, 32u),
    DSORCA_MAKE_AUDIORANGE(88200u, 24u),
    DSORCA_MAKE_AUDIORANGE(96000u, 32u),
    DSORCA_MAKE_AUDIORANGE(96000u, 24u),
    DSORCA_MAKE_AUDIORANGE(176400u, 32u),
    DSORCA_MAKE_AUDIORANGE(176400u, 24u),
    DSORCA_MAKE_AUDIORANGE(192000u, 32u),
    DSORCA_MAKE_AUDIORANGE(192000u, 24u)
};

static PKSDATARANGE g_DsOrcaWavePinDataRangePtrs[] = {
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[0],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[1],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[2],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[3],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[4],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[5],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[6],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[7],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[8],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[9],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[10],
    (PKSDATARANGE)&g_DsOrcaWavePinDataRanges[11]
};

static KSDATARANGE g_DsOrcaBridgeDataRange = {
    sizeof(KSDATARANGE),
    0u,
    0u,
    0u,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
};

static PKSDATARANGE g_DsOrcaBridgeDataRangePtrs[] = {
    &g_DsOrcaBridgeDataRange
};

static PCPIN_DESCRIPTOR g_DsOrcaWavePins[] = {
    /* Pin 0: DSORCA_WAVE_PIN_RENDER_HOST */
    {
        1u,
        1u,
        0u,
        NULL,
        {
            0u,
            NULL,
            0u,
            NULL,
            SIZEOF_ARRAY(g_DsOrcaWavePinDataRangePtrs),
            g_DsOrcaWavePinDataRangePtrs,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    /* Pin 1: DSORCA_WAVE_PIN_RENDER_BRIDGE */
    {
        0u,
        0u,
        0u,
        NULL,
        {
            0u,
            NULL,
            0u,
            NULL,
            SIZEOF_ARRAY(g_DsOrcaBridgeDataRangePtrs),
            g_DsOrcaBridgeDataRangePtrs,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    /* Pin 2: DSORCA_WAVE_PIN_CAPTURE_HOST */
    {
        1u,
        1u,
        0u,
        NULL,
        {
            0u,
            NULL,
            0u,
            NULL,
            SIZEOF_ARRAY(g_DsOrcaWavePinDataRangePtrs),
            g_DsOrcaWavePinDataRangePtrs,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    /* Pin 3: DSORCA_WAVE_PIN_CAPTURE_BRIDGE */
    {
        0u,
        0u,
        0u,
        NULL,
        {
            0u,
            NULL,
            0u,
            NULL,
            SIZEOF_ARRAY(g_DsOrcaBridgeDataRangePtrs),
            g_DsOrcaBridgeDataRangePtrs,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    }
};

static PCNODE_DESCRIPTOR g_DsOrcaWaveNodes[] = {
    { 0u, NULL, &KSNODETYPE_DAC, NULL },
    { 0u, NULL, &KSNODETYPE_ADC, NULL }
};

static PCCONNECTION_DESCRIPTOR g_DsOrcaWaveConnections[] = {
    { PCFILTER_NODE, DSORCA_WAVE_PIN_RENDER_HOST, 0u, 1u },
    { 0u, 0u, PCFILTER_NODE, DSORCA_WAVE_PIN_RENDER_BRIDGE },
    { PCFILTER_NODE, DSORCA_WAVE_PIN_CAPTURE_BRIDGE, 1u, 1u },
    { 1u, 0u, PCFILTER_NODE, DSORCA_WAVE_PIN_CAPTURE_HOST }
};

static GUID g_DsOrcaWaveCategories[] = {
    STATICGUIDOF(KSCATEGORY_AUDIO),
    STATICGUIDOF(KSCATEGORY_RENDER),
    STATICGUIDOF(KSCATEGORY_CAPTURE),
    STATICGUIDOF(KSCATEGORY_REALTIME)
};

static PCFILTER_DESCRIPTOR g_DsOrcaWaveFilterDescriptor = {
    0u,
    NULL,
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(g_DsOrcaWavePins),
    g_DsOrcaWavePins,
    sizeof(PCNODE_DESCRIPTOR),
    SIZEOF_ARRAY(g_DsOrcaWaveNodes),
    g_DsOrcaWaveNodes,
    SIZEOF_ARRAY(g_DsOrcaWaveConnections),
    g_DsOrcaWaveConnections,
    SIZEOF_ARRAY(g_DsOrcaWaveCategories),
    g_DsOrcaWaveCategories
};

static BOOLEAN DsOrcaParseWaveFormat(
    _In_ const DSORCA_USB_ENGINE* Engine,
    _In_ PKSDATAFORMAT DataFormat,
    _Out_ PULONG OutRate,
    _Out_ PULONG OutBits,
    _Out_ PULONG OutValidBits,
    _Out_ PULONG OutBlockAlign
    )
{
    const WAVEFORMATEX* wfx = NULL;

    if (DataFormat == NULL) {
        return FALSE;
    }

    if (!IsEqualGUIDAligned(DataFormat->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(DataFormat->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
        return FALSE;
    }

    if (IsEqualGUIDAligned(DataFormat->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)) {
        if (DataFormat->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEX)) {
            return FALSE;
        }
        wfx = &((PKSDATAFORMAT_WAVEFORMATEX)DataFormat)->WaveFormatEx;
    } else if (IsEqualGUIDAligned(DataFormat->Specifier, KSDATAFORMAT_SPECIFIER_DSOUND)) {
        if (DataFormat->FormatSize < sizeof(KSDATAFORMAT_DSOUND)) {
            return FALSE;
        }
        wfx = &((PKSDATAFORMAT_DSOUND)DataFormat)->BufferDesc.WaveFormatEx;
    } else {
        return FALSE;
    }

    if (wfx->nChannels != 2u) {
        return FALSE;
    }

    if (wfx->wBitsPerSample != 24u && wfx->wBitsPerSample != 32u) {
        return FALSE;
    }

    if (wfx->nBlockAlign != (WORD)(wfx->nChannels * (wfx->wBitsPerSample / 8u))) {
        return FALSE;
    }

    if (!DsOrcaWaveRtIsRateSupported(Engine, wfx->nSamplesPerSec)) {
        return FALSE;
    }

    if (wfx->wFormatTag == WAVE_FORMAT_PCM) {
        *OutValidBits = wfx->wBitsPerSample;
    } else if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE* wfxt;
        ULONG_PTR wfxOffset = (ULONG_PTR)((const UCHAR*)wfx - (const UCHAR*)DataFormat);
        if (wfxOffset > DataFormat->FormatSize ||
            (DataFormat->FormatSize - wfxOffset) < sizeof(WAVEFORMATEXTENSIBLE) ||
            wfx->cbSize < (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
            return FALSE;
        }
        wfxt = (const WAVEFORMATEXTENSIBLE*)wfx;
        if (!IsEqualGUIDAligned(wfxt->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            return FALSE;
        }
        if (wfxt->Samples.wValidBitsPerSample != 24u &&
            wfxt->Samples.wValidBitsPerSample != 32u) {
            return FALSE;
        }
        if (wfxt->Samples.wValidBitsPerSample > wfx->wBitsPerSample) {
            return FALSE;
        }
        *OutValidBits = wfxt->Samples.wValidBitsPerSample;
    } else {
        return FALSE;
    }

    *OutRate = wfx->nSamplesPerSec;
    *OutBits = wfx->wBitsPerSample;
    *OutBlockAlign = wfx->nBlockAlign;
    return TRUE;
}

class CDsOrcaWaveRtStream : public IMiniportWaveRTStreamNotification
{
private:
    volatile LONG      m_RefCount;
    PDSORCA_DEVICE_EXT m_DevExt;
    PPORTWAVERTSTREAM  m_PortStream;
    BOOLEAN            m_IsCapture;
    ULONG              m_SampleRate;
    ULONG              m_BitsPerSample;
    ULONG              m_ValidBits;
    ULONG              m_BlockAlign;
    KSSTATE            m_State;
    BOOLEAN            m_UsbAcquired;
    PMDL               m_OwnedMdl;
    PVOID              m_OwnedVirt;
    ULONG              m_OwnedBytes;

    NTSTATUS AllocateBufferInternal(
        _In_ ULONG NotificationCount,
        _In_ ULONG RequestedSize,
        _Out_ PMDL* AudioBufferMdl,
        _Out_ ULONG* ActualSize,
        _Out_ ULONG* OffsetFromFirstPage,
        _Out_ MEMORY_CACHING_TYPE* CacheType
        );

    VOID FreeBufferInternal(
        _In_opt_ PMDL AudioBufferMdl,
        _In_ ULONG BufferSize
        );

public:
    CDsOrcaWaveRtStream(
        _In_ PDSORCA_DEVICE_EXT DevExt,
        _In_ PPORTWAVERTSTREAM PortStream,
        _In_ BOOLEAN IsCapture,
        _In_ ULONG SampleRate,
        _In_ ULONG BitsPerSample,
        _In_ ULONG ValidBits,
        _In_ ULONG BlockAlign
        )
        : m_RefCount(1)
        , m_DevExt(DevExt)
        , m_PortStream(PortStream)
        , m_IsCapture(IsCapture)
        , m_SampleRate(SampleRate)
        , m_BitsPerSample(BitsPerSample)
        , m_ValidBits(ValidBits)
        , m_BlockAlign(BlockAlign)
        , m_State(KSSTATE_STOP)
        , m_UsbAcquired(FALSE)
        , m_OwnedMdl(NULL)
        , m_OwnedVirt(NULL)
        , m_OwnedBytes(0u)
    {
        DsOrcaDevExtAddRef(m_DevExt);
        if (m_PortStream != NULL) {
            m_PortStream->AddRef();
        }
    }

    virtual ~CDsOrcaWaveRtStream()
    {
        PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
        PDSORCA_WAVERT_SLOT slot = m_IsCapture ? &mixer->WaveRtCapture : &mixer->WaveRtRender;
        KIRQL oldIrql;
        BOOLEAN needUsbRelease = FALSE;

        KeAcquireSpinLock(&mixer->Lock, &oldIrql);
        if (slot->StreamObject == this) {
            slot->Active = 0;
            slot->EventCount = 0u;
            RtlZeroMemory(slot->NotificationEvents, sizeof(slot->NotificationEvents));
            slot->BufferVirt = NULL;
            slot->BufferMdl = NULL;
            slot->BufferBytes = 0u;
            slot->StreamObject = NULL;
        }
        if (m_UsbAcquired) {
            m_UsbAcquired = FALSE;
            needUsbRelease = TRUE;
        }
        KeReleaseSpinLock(&mixer->Lock, oldIrql);

        if (needUsbRelease) {
            DsOrcaUsbReleaseStream(&m_DevExt->UsbEngine, FALSE);
        }

        if (m_OwnedMdl != NULL && m_PortStream != NULL) {
            if (m_OwnedVirt != NULL) {
                m_PortStream->UnmapAllocatedPages(m_OwnedVirt, m_OwnedMdl);
                m_OwnedVirt = NULL;
            }
            m_PortStream->FreePagesFromMdl(m_OwnedMdl);
            m_OwnedMdl = NULL;
        }

        if (m_PortStream != NULL) {
            m_PortStream->Release();
            m_PortStream = NULL;
        }
        DsOrcaDevExtRelease(m_DevExt);
    }

    STDMETHODIMP_(NTSTATUS) QueryInterface(
        _In_ REFIID InterfaceId,
        _COM_Outptr_ PVOID* Interface
        )
    {
        if (Interface == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        *Interface = NULL;

        if (IsEqualGUIDAligned(InterfaceId, IID_IUnknown) ||
            IsEqualGUIDAligned(InterfaceId, IID_IMiniportWaveRTStream) ||
            IsEqualGUIDAligned(InterfaceId, IID_IMiniportWaveRTStreamNotification)) {
            *Interface = static_cast<PMINIPORTWAVERTSTREAMNOTIFICATION>(this);
            AddRef();
            return STATUS_SUCCESS;
        }
        return STATUS_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef()
    {
        return (ULONG)InterlockedIncrement(&m_RefCount);
    }

    STDMETHODIMP_(ULONG) Release()
    {
        LONG ref = InterlockedDecrement(&m_RefCount);
        if (ref == 0) {
            delete this;
            return 0u;
        }
        return (ULONG)ref;
    }

    IMP_IMiniportWaveRTStream;
    IMP_IMiniportWaveRTStreamNotification;
};

#define DSORCA_MAX_WAVERT_BUFFER_BYTES (16u * 1024u * 1024u)

NTSTATUS CDsOrcaWaveRtStream::AllocateBufferInternal(
    _In_ ULONG NotificationCount,
    _In_ ULONG RequestedSize,
    _Out_ PMDL* AudioBufferMdl,
    _Out_ ULONG* ActualSize,
    _Out_ ULONG* OffsetFromFirstPage,
    _Out_ MEMORY_CACHING_TYPE* CacheType
    )
{
    PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
    PDSORCA_WAVERT_SLOT slot = m_IsCapture ? &mixer->WaveRtCapture : &mixer->WaveRtRender;
    ULONGLONG align64;
    ULONGLONG actual64;
    ULONG actual;
    PHYSICAL_ADDRESS highAddr;
    PMDL mdl;
    PVOID virt;
    KIRQL oldIrql;

    if (AudioBufferMdl == NULL || ActualSize == NULL ||
        OffsetFromFirstPage == NULL || CacheType == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *AudioBufferMdl = NULL;
    *ActualSize = 0u;
    *OffsetFromFirstPage = 0u;
    *CacheType = MmCached;

    if (m_PortStream == NULL || m_OwnedMdl != NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    if (RequestedSize == 0u || RequestedSize > DSORCA_MAX_WAVERT_BUFFER_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }

    align64 = (ULONGLONG)m_BlockAlign * (ULONGLONG)((NotificationCount > 0u) ? NotificationCount : 1u);
    if (align64 == 0ULL) {
        align64 = 8ULL;
    }
    if (align64 > (ULONGLONG)DSORCA_MAX_WAVERT_BUFFER_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }

    actual64 = (((ULONGLONG)RequestedSize + align64 - 1ULL) / align64) * align64;
    if (actual64 == 0ULL || actual64 > (ULONGLONG)DSORCA_MAX_WAVERT_BUFFER_BYTES) {
        return STATUS_INVALID_PARAMETER;
    }
    actual = (ULONG)actual64;

    highAddr.QuadPart = -1LL;
    mdl = m_PortStream->AllocatePagesForMdl(highAddr, (SIZE_T)actual);
    if (mdl == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    virt = m_PortStream->MapAllocatedPages(mdl, MmCached);
    if (virt == NULL) {
        m_PortStream->FreePagesFromMdl(mdl);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(virt, actual);

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (slot->StreamObject != NULL && slot->StreamObject != this) {
        KeReleaseSpinLock(&mixer->Lock, oldIrql);
        m_PortStream->UnmapAllocatedPages(virt, mdl);
        m_PortStream->FreePagesFromMdl(mdl);
        return STATUS_DEVICE_BUSY;
    }

    m_OwnedMdl = mdl;
    m_OwnedVirt = virt;
    m_OwnedBytes = actual;

    slot->StreamObject = this;
    slot->IsCapture = m_IsCapture;
    slot->BufferMdl = mdl;
    slot->BufferVirt = virt;
    slot->BufferBytes = actual;
    slot->SampleRate = m_SampleRate;
    slot->BitsPerSample = m_BitsPerSample;
    slot->ValidBits = m_ValidBits;
    slot->BlockAlign = m_BlockAlign;
    slot->NotificationCount = NotificationCount;
    slot->ReadOffsetBytes = 0u;
    slot->WriteOffsetBytes = 0u;
    slot->TotalConsumedBytes = 0ULL;
    slot->TotalPlayedBytes = 0ULL;
    slot->LastNotifiedPeriod = 0ULL;
    slot->PreRollSkipHwFrames = 0u;
    slot->PendingHead = 0u;
    slot->PendingTail = 0u;
    slot->PendingCount = 0u;
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    *AudioBufferMdl = mdl;
    *ActualSize = actual;
    *OffsetFromFirstPage = 0u;
    *CacheType = MmCached;
    return STATUS_SUCCESS;
}

VOID CDsOrcaWaveRtStream::FreeBufferInternal(
    _In_opt_ PMDL AudioBufferMdl,
    _In_ ULONG BufferSize
    )
{
    PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
    PDSORCA_WAVERT_SLOT slot = m_IsCapture ? &mixer->WaveRtCapture : &mixer->WaveRtRender;
    PMDL mdlToFree = NULL;
    PVOID virtToUnmap = NULL;
    KIRQL oldIrql;

    UNREFERENCED_PARAMETER(BufferSize);

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (slot->StreamObject == this) {
        slot->Active = 0;
        slot->BufferVirt = NULL;
        slot->BufferMdl = NULL;
        slot->BufferBytes = 0u;
        slot->NotificationCount = 0u;
        slot->ReadOffsetBytes = 0u;
        slot->WriteOffsetBytes = 0u;
        slot->TotalConsumedBytes = 0ULL;
        slot->TotalPlayedBytes = 0ULL;
        slot->LastNotifiedPeriod = 0ULL;
        slot->PendingHead = 0u;
        slot->PendingTail = 0u;
        slot->PendingCount = 0u;
    }
    if (m_OwnedMdl != NULL && (AudioBufferMdl == NULL || AudioBufferMdl == m_OwnedMdl)) {
        mdlToFree = m_OwnedMdl;
        virtToUnmap = m_OwnedVirt;
        m_OwnedMdl = NULL;
        m_OwnedVirt = NULL;
        m_OwnedBytes = 0u;
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    if (mdlToFree != NULL && m_PortStream != NULL) {
        if (virtToUnmap != NULL) {
            m_PortStream->UnmapAllocatedPages(virtToUnmap, mdlToFree);
        }
        m_PortStream->FreePagesFromMdl(mdlToFree);
    }
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtStream::SetFormat(
    _In_ PKSDATAFORMAT DataFormat
    )
{
    ULONG rate = 0u;
    ULONG bits = 0u;
    ULONG validBits = 0u;
    ULONG blockAlign = 0u;
    PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
    PDSORCA_WAVERT_SLOT slot = m_IsCapture ? &mixer->WaveRtCapture : &mixer->WaveRtRender;
    KIRQL oldIrql;

    if (!DsOrcaParseWaveFormat(&m_DevExt->UsbEngine, DataFormat, &rate, &bits, &validBits, &blockAlign)) {
        return STATUS_NOT_SUPPORTED;
    }

    if (rate == m_SampleRate && bits == m_BitsPerSample &&
        validBits == m_ValidBits && blockAlign == m_BlockAlign) {
        return STATUS_SUCCESS;
    }

    if (m_State != KSSTATE_STOP || m_OwnedMdl != NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    m_SampleRate = rate;
    m_BitsPerSample = bits;
    m_ValidBits = validBits;
    m_BlockAlign = blockAlign;

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (slot->StreamObject == this) {
        slot->SampleRate = rate;
        slot->BitsPerSample = bits;
        slot->ValidBits = validBits;
        slot->BlockAlign = blockAlign;
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtStream::SetState(
    _In_ KSSTATE State
    )
{
    PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
    PDSORCA_WAVERT_SLOT slot = m_IsCapture ? &mixer->WaveRtCapture : &mixer->WaveRtRender;
    KIRQL oldIrql;
    NTSTATUS status = STATUS_SUCCESS;

    if (State == m_State) {
        return STATUS_SUCCESS;
    }

    if (State == KSSTATE_RUN) {
        BOOLEAN wasAlreadyRunningOnBus;
        BOOLEAN busRestarted = FALSE;
        ULONG hwRate;

        if (m_OwnedVirt == NULL || m_OwnedBytes == 0u) {
            return STATUS_INVALID_DEVICE_STATE;
        }

        KeAcquireSpinLock(&mixer->Lock, &oldIrql);
        wasAlreadyRunningOnBus = (InterlockedCompareExchange(&m_DevExt->UsbEngine.IsochRunning, 0, 0) != 0);
        hwRate = (m_DevExt->UsbEngine.ActiveSampleRate != 0u)
            ? m_DevExt->UsbEngine.ActiveSampleRate
            : DSORCA_DEFAULT_SAMPLE_RATE;

        slot->StreamObject = this;
        slot->SampleRate = m_SampleRate;
        slot->BitsPerSample = m_BitsPerSample;
        slot->ValidBits = m_ValidBits;
        slot->BlockAlign = m_BlockAlign;

        if (m_State == KSSTATE_STOP) {
            slot->ReadOffsetBytes = 0u;
            slot->WriteOffsetBytes = 0u;
            slot->TotalConsumedBytes = 0ULL;
            slot->TotalPlayedBytes = 0ULL;
            slot->LastNotifiedPeriod = 0ULL;
            slot->PendingHead = 0u;
            slot->PendingTail = 0u;
            slot->PendingCount = 0u;
        }

        if (!m_IsCapture) {
            dsorca_src_init(&mixer->RenderSrc, m_SampleRate, hwRate);
            ULONG activeRingDepth = m_DevExt->UsbEngine.ActiveRingDepth;
            if (activeRingDepth == 0u) {
                activeRingDepth = DSORCA_URB_RING_NORMAL_DEPTH;
            }
            mixer->LastObservedPlaybackFrames =
                InterlockedCompareExchange64(&m_DevExt->UsbEngine.PlaybackFrames, 0, 0);
            slot->PreRollSkipHwFrames = wasAlreadyRunningOnBus
                ? ((hwRate * activeRingDepth) / 1000u)
                : 0u;
        } else {
            dsorca_src_init(&mixer->CaptureSrc, hwRate, m_SampleRate);
            slot->PreRollSkipHwFrames = 0u;
        }

        slot->Active = 1;
        KeReleaseSpinLock(&mixer->Lock, oldIrql);

        if (!m_UsbAcquired) {
            status = DsOrcaUsbAcquireStream(&m_DevExt->UsbEngine, m_SampleRate, FALSE, &busRestarted);
            if (!NT_SUCCESS(status)) {
                KeAcquireSpinLock(&mixer->Lock, &oldIrql);
                if (slot->StreamObject == this) {
                    slot->Active = 0;
                    slot->PendingHead = 0u;
                    slot->PendingTail = 0u;
                    slot->PendingCount = 0u;
                    slot->PreRollSkipHwFrames = 0u;
                    slot->TotalPlayedBytes = slot->TotalConsumedBytes;
                }
                KeReleaseSpinLock(&mixer->Lock, oldIrql);
                return status;
            }
            m_UsbAcquired = TRUE;
        }

        /* Re-sync SRC rates in case ASIO holds a different hardware sample rate */
        KeAcquireSpinLock(&mixer->Lock, &oldIrql);
        hwRate = (m_DevExt->UsbEngine.ActiveSampleRate != 0u)
            ? m_DevExt->UsbEngine.ActiveSampleRate
            : DSORCA_DEFAULT_SAMPLE_RATE;
        if (!m_IsCapture) {
            if (busRestarted) {
                slot->PreRollSkipHwFrames = 0u;
            }
            if (mixer->RenderSrc.out_rate != hwRate) {
                INT32 pl = mixer->RenderSrc.prev_l;
                INT32 pr = mixer->RenderSrc.prev_r;
                dsorca_src_init(&mixer->RenderSrc, m_SampleRate, hwRate);
                mixer->RenderSrc.prev_l = pl;
                mixer->RenderSrc.prev_r = pr;
            }
        } else {
            if (mixer->CaptureSrc.in_rate != hwRate) {
                INT32 pl = mixer->CaptureSrc.prev_l;
                INT32 pr = mixer->CaptureSrc.prev_r;
                dsorca_src_init(&mixer->CaptureSrc, hwRate, m_SampleRate);
                mixer->CaptureSrc.prev_l = pl;
                mixer->CaptureSrc.prev_r = pr;
            }
        }
        KeReleaseSpinLock(&mixer->Lock, oldIrql);

        m_State = KSSTATE_RUN;
        return STATUS_SUCCESS;
    }

    /* Transition to PAUSE, ACQUIRE, or STOP */
    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (slot->StreamObject == this) {
        slot->Active = 0;
        slot->PendingHead = 0u;
        slot->PendingTail = 0u;
        slot->PendingCount = 0u;
        slot->PreRollSkipHwFrames = 0u;
        if (State == KSSTATE_STOP) {
            slot->ReadOffsetBytes = 0u;
            slot->WriteOffsetBytes = 0u;
            slot->TotalConsumedBytes = 0ULL;
            slot->TotalPlayedBytes = 0ULL;
            slot->LastNotifiedPeriod = 0ULL;
        } else {
            slot->TotalPlayedBytes = slot->TotalConsumedBytes;
        }
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    if (m_UsbAcquired) {
        m_UsbAcquired = FALSE;
        DsOrcaUsbReleaseStream(&m_DevExt->UsbEngine, FALSE);
    }

    m_State = State;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtStream::GetPosition(
    _Out_ PKSAUDIO_POSITION Position
    )
{
    PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
    PDSORCA_WAVERT_SLOT slot = m_IsCapture ? &mixer->WaveRtCapture : &mixer->WaveRtRender;
    KIRQL oldIrql;

    if (Position == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (!m_IsCapture) {
        DsOrcaSyncRenderCompletionLocked(mixer);
    }

    if (slot->StreamObject == this && slot->BufferBytes > 0u) {
        if (!m_IsCapture) {
            Position->PlayOffset = slot->TotalPlayedBytes % (ULONG64)slot->BufferBytes;
            Position->WriteOffset = slot->TotalConsumedBytes % (ULONG64)slot->BufferBytes;
        } else {
            Position->PlayOffset = slot->TotalPlayedBytes % (ULONG64)slot->BufferBytes;
            Position->WriteOffset = slot->TotalPlayedBytes % (ULONG64)slot->BufferBytes;
        }
    } else {
        Position->PlayOffset = 0ULL;
        Position->WriteOffset = 0ULL;
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtStream::AllocateAudioBuffer(
    _In_ ULONG RequestedSize,
    _Out_ PMDL* AudioBufferMdl,
    _Out_ ULONG* ActualSize,
    _Out_ ULONG* OffsetFromFirstPage,
    _Out_ MEMORY_CACHING_TYPE* CacheType
    )
{
    return AllocateBufferInternal(
        0u,
        RequestedSize,
        AudioBufferMdl,
        ActualSize,
        OffsetFromFirstPage,
        CacheType);
}

STDMETHODIMP_(VOID) CDsOrcaWaveRtStream::FreeAudioBuffer(
    _In_opt_ PMDL AudioBufferMdl,
    _In_ ULONG BufferSize
    )
{
    FreeBufferInternal(AudioBufferMdl, BufferSize);
}

STDMETHODIMP_(VOID) CDsOrcaWaveRtStream::GetHWLatency(
    _Out_ KSRTAUDIO_HWLATENCY* hwLatency
    )
{
    if (hwLatency == NULL) {
        return;
    }
    ULONG ringDepth = (InterlockedCompareExchange(&m_DevExt->UsbEngine.SafeModeEnabled, 0, 0) != 0)
        ? DSORCA_URB_RING_MAX_DEPTH
        : DSORCA_URB_RING_NORMAL_DEPTH;
    hwLatency->FifoSize = ((m_SampleRate * ringDepth) / 1000u) * m_BlockAlign;
    hwLatency->ChipsetDelay = 0u;
    hwLatency->CodecDelay = 0u;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtStream::GetPositionRegister(
    _Out_ KSRTAUDIO_HWREGISTER* Register
    )
{
    UNREFERENCED_PARAMETER(Register);
    return STATUS_NOT_SUPPORTED;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtStream::GetClockRegister(
    _Out_ KSRTAUDIO_HWREGISTER* Register
    )
{
    UNREFERENCED_PARAMETER(Register);
    return STATUS_NOT_SUPPORTED;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtStream::AllocateBufferWithNotification(
    _In_ ULONG NotificationCount,
    _In_ ULONG RequestedSize,
    _Out_ PMDL* AudioBufferMdl,
    _Out_ ULONG* ActualSize,
    _Out_ ULONG* OffsetFromFirstPage,
    _Out_ MEMORY_CACHING_TYPE* CacheType
    )
{
    if (NotificationCount == 0u) {
        return STATUS_INVALID_PARAMETER;
    }
    return AllocateBufferInternal(
        NotificationCount,
        RequestedSize,
        AudioBufferMdl,
        ActualSize,
        OffsetFromFirstPage,
        CacheType);
}

STDMETHODIMP_(VOID) CDsOrcaWaveRtStream::FreeBufferWithNotification(
    _In_ PMDL AudioBufferMdl,
    _In_ ULONG BufferSize
    )
{
    FreeBufferInternal(AudioBufferMdl, BufferSize);
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtStream::RegisterNotificationEvent(
    _In_ PKEVENT NotificationEvent
    )
{
    PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
    PDSORCA_WAVERT_SLOT slot = m_IsCapture ? &mixer->WaveRtCapture : &mixer->WaveRtRender;
    KIRQL oldIrql;
    ULONG i;
    NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;

    if (NotificationEvent == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (slot->StreamObject != this) {
        KeReleaseSpinLock(&mixer->Lock, oldIrql);
        return STATUS_INVALID_DEVICE_STATE;
    }

    for (i = 0u; i < slot->EventCount; ++i) {
        if (slot->NotificationEvents[i] == NotificationEvent) {
            KeReleaseSpinLock(&mixer->Lock, oldIrql);
            return STATUS_SUCCESS;
        }
    }

    if (slot->EventCount < DSORCA_WAVERT_MAX_EVENTS) {
        slot->NotificationEvents[slot->EventCount++] = NotificationEvent;
        status = STATUS_SUCCESS;
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    return status;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtStream::UnregisterNotificationEvent(
    _In_ PKEVENT NotificationEvent
    )
{
    PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
    PDSORCA_WAVERT_SLOT slot = m_IsCapture ? &mixer->WaveRtCapture : &mixer->WaveRtRender;
    KIRQL oldIrql;
    ULONG i;
    NTSTATUS status = STATUS_NOT_FOUND;

    if (NotificationEvent == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    for (i = 0u; i < slot->EventCount; ++i) {
        if (slot->NotificationEvents[i] == NotificationEvent) {
            ULONG j;
            for (j = i; (j + 1u) < slot->EventCount; ++j) {
                slot->NotificationEvents[j] = slot->NotificationEvents[j + 1u];
            }
            slot->NotificationEvents[slot->EventCount - 1u] = NULL;
            slot->EventCount--;
            status = STATUS_SUCCESS;
            break;
        }
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    return status;
}

class CDsOrcaWaveRtMiniport : public IMiniportWaveRT
{
private:
    volatile LONG      m_RefCount;
    PDSORCA_DEVICE_EXT m_DevExt;
    PPORTWAVERT        m_Port;

public:
    explicit CDsOrcaWaveRtMiniport(_In_ PDSORCA_DEVICE_EXT DevExt)
        : m_RefCount(1)
        , m_DevExt(DevExt)
        , m_Port(NULL)
    {
        DsOrcaDevExtAddRef(m_DevExt);
    }

    virtual ~CDsOrcaWaveRtMiniport()
    {
        if (m_Port != NULL) {
            m_Port->Release();
            m_Port = NULL;
        }
        DsOrcaDevExtRelease(m_DevExt);
    }

    STDMETHODIMP_(NTSTATUS) QueryInterface(
        _In_ REFIID InterfaceId,
        _COM_Outptr_ PVOID* Interface
        )
    {
        if (Interface == NULL) {
            return STATUS_INVALID_PARAMETER;
        }
        *Interface = NULL;

        if (IsEqualGUIDAligned(InterfaceId, IID_IUnknown) ||
            IsEqualGUIDAligned(InterfaceId, IID_IMiniport) ||
            IsEqualGUIDAligned(InterfaceId, IID_IMiniportWaveRT)) {
            *Interface = static_cast<PMINIPORTWAVERT>(this);
            AddRef();
            return STATUS_SUCCESS;
        }
        return STATUS_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef()
    {
        return (ULONG)InterlockedIncrement(&m_RefCount);
    }

    STDMETHODIMP_(ULONG) Release()
    {
        LONG ref = InterlockedDecrement(&m_RefCount);
        if (ref == 0) {
            delete this;
            return 0u;
        }
        return (ULONG)ref;
    }

    IMP_IMiniportWaveRT;
};

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtMiniport::GetDescription(
    _Out_ PPCFILTER_DESCRIPTOR* Description
    )
{
    if (Description == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *Description = &g_DsOrcaWaveFilterDescriptor;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtMiniport::DataRangeIntersection(
    _In_ ULONG PinId,
    _In_ PKSDATARANGE DataRange,
    _In_ PKSDATARANGE MatchingDataRange,
    _In_ ULONG OutputBufferLength,
    _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID ResultantFormat,
    _Out_ PULONG ResultantFormatLength
    )
{
    PKSDATARANGE_AUDIO reqAudio;
    PKSDATARANGE_AUDIO matchAudio;
    ULONG freq;
    ULONG bits;
    ULONG blockAlign;
    PKSDATAFORMAT_WAVEFORMATEXTENSIBLE fmt;

    if (ResultantFormatLength == NULL || DataRange == NULL || MatchingDataRange == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *ResultantFormatLength = 0u;

    if (PinId != DSORCA_WAVE_PIN_RENDER_HOST && PinId != DSORCA_WAVE_PIN_CAPTURE_HOST) {
        return STATUS_NO_MATCH;
    }

    if (MatchingDataRange->FormatSize < sizeof(KSDATARANGE_AUDIO)) {
        return STATUS_NO_MATCH;
    }

    if ((!IsEqualGUIDAligned(DataRange->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) &&
         !IsEqualGUIDAligned(DataRange->MajorFormat, KSDATAFORMAT_TYPE_WILDCARD)) ||
        (!IsEqualGUIDAligned(DataRange->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) &&
         !IsEqualGUIDAligned(DataRange->SubFormat, KSDATAFORMAT_SUBTYPE_WILDCARD)) ||
        (!IsEqualGUIDAligned(DataRange->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX) &&
         !IsEqualGUIDAligned(DataRange->Specifier, KSDATAFORMAT_SPECIFIER_WILDCARD))) {
        return STATUS_NO_MATCH;
    }

    matchAudio = (PKSDATARANGE_AUDIO)MatchingDataRange;
    freq = matchAudio->MaximumSampleFrequency;
    if (!DsOrcaWaveRtIsRateSupported(&m_DevExt->UsbEngine, freq)) {
        return STATUS_NO_MATCH;
    }

    bits = matchAudio->MaximumBitsPerSample;
    if (bits != 24u && bits != 32u) {
        return STATUS_NO_MATCH;
    }

    if (DataRange->FormatSize >= sizeof(KSDATARANGE_AUDIO)) {
        reqAudio = (PKSDATARANGE_AUDIO)DataRange;
        if (reqAudio->MaximumChannels < 2u ||
            freq < reqAudio->MinimumSampleFrequency ||
            freq > reqAudio->MaximumSampleFrequency ||
            bits < reqAudio->MinimumBitsPerSample ||
            bits > reqAudio->MaximumBitsPerSample) {
            return STATUS_NO_MATCH;
        }
    } else if (DataRange->FormatSize < sizeof(KSDATARANGE) ||
               !IsEqualGUIDAligned(DataRange->Specifier, KSDATAFORMAT_SPECIFIER_WILDCARD)) {
        return STATUS_NO_MATCH;
    }

    *ResultantFormatLength = sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE);
    if (OutputBufferLength == 0u) {
        return STATUS_BUFFER_OVERFLOW;
    }
    if (OutputBufferLength < sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE) || ResultantFormat == NULL) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    blockAlign = 2u * (bits / 8u);
    fmt = (PKSDATAFORMAT_WAVEFORMATEXTENSIBLE)ResultantFormat;
    RtlZeroMemory(fmt, sizeof(*fmt));

    fmt->DataFormat.FormatSize = sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE);
    fmt->DataFormat.Flags = 0u;
    fmt->DataFormat.SampleSize = blockAlign;
    fmt->DataFormat.Reserved = 0u;
    fmt->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    fmt->DataFormat.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
    fmt->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;

    fmt->WaveFormatExt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    fmt->WaveFormatExt.Format.nChannels = 2u;
    fmt->WaveFormatExt.Format.nSamplesPerSec = freq;
    fmt->WaveFormatExt.Format.nAvgBytesPerSec = freq * blockAlign;
    fmt->WaveFormatExt.Format.nBlockAlign = (WORD)blockAlign;
    fmt->WaveFormatExt.Format.wBitsPerSample = (WORD)bits;
    fmt->WaveFormatExt.Format.cbSize = (WORD)(sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX));
    fmt->WaveFormatExt.Samples.wValidBitsPerSample = (bits == 24u) ? 24u : 32u;
    fmt->WaveFormatExt.dwChannelMask = KSAUDIO_SPEAKER_STEREO;
    fmt->WaveFormatExt.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;

    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtMiniport::Init(
    _In_ PUNKNOWN UnknownAdapter,
    _In_ PRESOURCELIST ResourceList,
    _In_ PPORTWAVERT Port
    )
{
    UNREFERENCED_PARAMETER(UnknownAdapter);
    UNREFERENCED_PARAMETER(ResourceList);

    if (Port == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    m_Port = Port;
    m_Port->AddRef();
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtMiniport::NewStream(
    _Out_ PMINIPORTWAVERTSTREAM* Stream,
    _In_ PPORTWAVERTSTREAM PortStream,
    _In_ ULONG Pin,
    _In_ BOOLEAN Capture,
    _In_ PKSDATAFORMAT DataFormat
    )
{
    ULONG rate = 0u;
    ULONG bits = 0u;
    ULONG validBits = 0u;
    ULONG blockAlign = 0u;
    PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
    PDSORCA_WAVERT_SLOT slot;
    KIRQL oldIrql;
    CDsOrcaWaveRtStream* streamObj;

    if (Stream == NULL || PortStream == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *Stream = NULL;

    if ((Capture && Pin != DSORCA_WAVE_PIN_CAPTURE_HOST) ||
        (!Capture && Pin != DSORCA_WAVE_PIN_RENDER_HOST)) {
        return STATUS_INVALID_PARAMETER;
    }

    if (!DsOrcaParseWaveFormat(&m_DevExt->UsbEngine, DataFormat, &rate, &bits, &validBits, &blockAlign)) {
        return STATUS_NOT_SUPPORTED;
    }

    slot = Capture ? &mixer->WaveRtCapture : &mixer->WaveRtRender;
    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (slot->StreamObject != NULL) {
        KeReleaseSpinLock(&mixer->Lock, oldIrql);
        return STATUS_DEVICE_BUSY;
    }
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    streamObj = new (NonPagedPool, DSORCA_POOL_TAG) CDsOrcaWaveRtStream(
        m_DevExt,
        PortStream,
        Capture,
        rate,
        bits,
        validBits,
        blockAlign);
    if (streamObj == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    if (slot->StreamObject != NULL) {
        KeReleaseSpinLock(&mixer->Lock, oldIrql);
        streamObj->Release();
        return STATUS_DEVICE_BUSY;
    }
    slot->StreamObject = streamObj;
    slot->IsCapture = Capture;
    slot->SampleRate = rate;
    slot->BitsPerSample = bits;
    slot->ValidBits = validBits;
    slot->BlockAlign = blockAlign;
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    *Stream = static_cast<PMINIPORTWAVERTSTREAM>(streamObj);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaWaveRtMiniport::GetDeviceDescription(
    _Out_ PDEVICE_DESCRIPTION DeviceDescription
    )
{
    if (DeviceDescription == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(DeviceDescription, sizeof(*DeviceDescription));
    DeviceDescription->Version = DEVICE_DESCRIPTION_VERSION;
    DeviceDescription->Master = TRUE;
    DeviceDescription->ScatterGather = TRUE;
    DeviceDescription->Dma32BitAddresses = FALSE;
    DeviceDescription->Dma64BitAddresses = TRUE;
    DeviceDescription->InterfaceType = Internal;
    DeviceDescription->MaximumLength = 0xFFFFFFFFu;
    return STATUS_SUCCESS;
}

extern "C" NTSTATUS CreateMiniportWaveRT_DsOrca(
    _Out_ PUNKNOWN* UnknownMiniport,
    _In_opt_ PUNKNOWN UnknownOuter,
    _In_ POOL_TYPE PoolType,
    _In_ PDSORCA_DEVICE_EXT DevExt
    )
{
    CDsOrcaWaveRtMiniport* miniport;

    UNREFERENCED_PARAMETER(UnknownOuter);
    UNREFERENCED_PARAMETER(PoolType);

    if (UnknownMiniport == NULL || DevExt == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *UnknownMiniport = NULL;

    miniport = new (NonPagedPool, DSORCA_POOL_TAG) CDsOrcaWaveRtMiniport(DevExt);
    if (miniport == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *UnknownMiniport = static_cast<PUNKNOWN>(static_cast<PMINIPORTWAVERT>(miniport));
    return STATUS_SUCCESS;
}
