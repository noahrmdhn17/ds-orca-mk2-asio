#include <portcls.h>
#include "driver/driver.h"

class CDsOrcaTopologyMiniport : public IMiniportTopology
{
private:
    volatile LONG      m_RefCount;
    PDSORCA_DEVICE_EXT m_DevExt;
    PPORTTOPOLOGY      m_Port;

    static NTSTATUS PropertyHandler_Volume(
        _In_ PPCPROPERTY_REQUEST PropertyRequest
        );

    static NTSTATUS PropertyHandler_Mute(
        _In_ PPCPROPERTY_REQUEST PropertyRequest
        );

    static NTSTATUS PropertyHandler_CpuResources(
        _In_ PPCPROPERTY_REQUEST PropertyRequest
        );

    VOID QueryInitialFeatureUnitRanges();

public:
    explicit CDsOrcaTopologyMiniport(_In_ PDSORCA_DEVICE_EXT DevExt)
        : m_RefCount(1)
        , m_DevExt(DevExt)
        , m_Port(NULL)
    {
        DsOrcaDevExtAddRef(m_DevExt);
    }

    virtual ~CDsOrcaTopologyMiniport()
    {
        if (m_Port != NULL) {
            m_Port->Release();
            m_Port = NULL;
        }
        DsOrcaDevExtRelease(m_DevExt);
    }

    PDSORCA_DEVICE_EXT GetDevExt() const
    {
        return m_DevExt;
    }

    static CDsOrcaTopologyMiniport* FromPropertyRequest(
        _In_ PPCPROPERTY_REQUEST PropertyRequest
        )
    {
        if (PropertyRequest == NULL || PropertyRequest->MajorTarget == NULL) {
            return NULL;
        }
        return static_cast<CDsOrcaTopologyMiniport*>(
            static_cast<PMINIPORTTOPOLOGY>(PropertyRequest->MajorTarget));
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
            IsEqualGUIDAligned(InterfaceId, IID_IMiniportTopology)) {
            *Interface = static_cast<PMINIPORTTOPOLOGY>(this);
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

    IMP_IMiniportTopology;

    friend NTSTATUS DsOrcaTopoVolumeHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);
    friend NTSTATUS DsOrcaTopoMuteHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);
    friend NTSTATUS DsOrcaTopoCpuHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest);
};

static NTSTATUS DsOrcaValidateValueBuffer(
    _Inout_ PPCPROPERTY_REQUEST Req,
    _In_ ULONG RequiredBytes
    )
{
    if (Req->ValueSize == 0u) {
        Req->ValueSize = RequiredBytes;
        return STATUS_BUFFER_OVERFLOW;
    }
    if (Req->Value == NULL || Req->ValueSize < RequiredBytes) {
        Req->ValueSize = RequiredBytes;
        return STATUS_BUFFER_TOO_SMALL;
    }
    return STATUS_SUCCESS;
}

static BOOLEAN DsOrcaIsDeviceDisconnectStatus(
    _In_ NTSTATUS Status
    )
{
    return (Status == STATUS_DEVICE_NOT_CONNECTED ||
            Status == STATUS_NO_SUCH_DEVICE ||
            Status == STATUS_DEVICE_REMOVED)
        ? TRUE
        : FALSE;
}

static LONG DsOrcaClampLong(
    _In_ LONG Val,
    _In_ LONG MinVal,
    _In_ LONG MaxVal
    )
{
    if (Val < MinVal) {
        return MinVal;
    }
    if (Val > MaxVal) {
        return MaxVal;
    }
    return Val;
}

static NTSTATUS DsOrcaQueryUac2VolRange(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR UnitId,
    _In_ UCHAR Channel,
    _Out_ PLONG OutMinKs,
    _Out_ PLONG OutMaxKs,
    _Out_ PLONG OutStepKs
    )
{
    UCHAR buf[64];
    USHORT len = sizeof(buf);
    NTSTATUS status;
    USHORT numSub;
    INT16 min16;
    INT16 max16;
    USHORT res16;

    if (UnitId == 0u) {
        return STATUS_NOT_FOUND;
    }

    RtlZeroMemory(buf, sizeof(buf));
    status = DsOrcaUsbControlRequest(
        Engine,
        DSORCA_UAC2_REQ_RANGE,
        UnitId,
        DSORCA_UAC2_FU_VOLUME_CONTROL,
        Channel,
        buf,
        &len,
        FALSE);
    if (!NT_SUCCESS(status) || len < 8u) {
        return NT_SUCCESS(status) ? STATUS_DEVICE_DATA_ERROR : status;
    }

    numSub = (USHORT)buf[0] | ((USHORT)buf[1] << 8u);
    if (numSub == 0u) {
        return STATUS_DEVICE_DATA_ERROR;
    }

    min16 = (INT16)((USHORT)buf[2] | ((USHORT)buf[3] << 8u));
    max16 = (INT16)((USHORT)buf[4] | ((USHORT)buf[5] << 8u));
    res16 = (USHORT)buf[6] | ((USHORT)buf[7] << 8u);
    if (min16 > max16 || res16 == 0u) {
        return STATUS_DEVICE_DATA_ERROR;
    }

    *OutMinKs = ((LONG)min16) * 256L;
    *OutMaxKs = ((LONG)max16) * 256L;
    *OutStepKs = ((LONG)res16) * 256L;
    return STATUS_SUCCESS;
}

VOID CDsOrcaTopologyMiniport::QueryInitialFeatureUnitRanges()
{
    PDSORCA_USB_ENGINE engine = &m_DevExt->UsbEngine;
    PDSORCA_ENGINE_MIXER mixer = &m_DevExt->Mixer;
    LONG minKs = 0;
    LONG maxKs = 0;
    LONG stepKs = 0;
    INT16 curVol = 0;
    UCHAR curMute = 0u;
    NTSTATUS status;
    KIRQL oldIrql;

    /* Playback FU (0x09): master mute on ch 0, volume on ch 1 & ch 2 */
    if (engine->Desc.fu_playback_id != 0u) {
        status = DsOrcaQueryUac2VolRange(engine, engine->Desc.fu_playback_id, 1u, &minKs, &maxKs, &stepKs);
        if (!NT_SUCCESS(status)) {
            status = DsOrcaQueryUac2VolRange(engine, engine->Desc.fu_playback_id, 0u, &minKs, &maxKs, &stepKs);
        }
        if (NT_SUCCESS(status)) {
            KeAcquireSpinLock(&mixer->Lock, &oldIrql);
            mixer->Topology.PlaybackMinKs = minKs;
            mixer->Topology.PlaybackMaxKs = maxKs;
            mixer->Topology.PlaybackStepKs = stepKs;
            KeReleaseSpinLock(&mixer->Lock, oldIrql);
        }

        BOOLEAN gotL = FALSE;
        BOOLEAN gotR = FALSE;
        INT16 curVolL = 0;
        INT16 curVolR = 0;

        if (NT_SUCCESS(DsOrcaUsbSetFeatureControl(
                engine, engine->Desc.fu_playback_id, DSORCA_UAC2_FU_VOLUME_CONTROL,
                1u, &curVolL, sizeof(curVolL), FALSE))) {
            gotL = TRUE;
        }
        if (NT_SUCCESS(DsOrcaUsbSetFeatureControl(
                engine, engine->Desc.fu_playback_id, DSORCA_UAC2_FU_VOLUME_CONTROL,
                2u, &curVolR, sizeof(curVolR), FALSE))) {
            gotR = TRUE;
        }
        if (gotL && gotR && curVolL != curVolR) {
            INT16 eqVol = (curVolL > curVolR) ? curVolL : curVolR;
            INT16 vL = eqVol;
            INT16 vR = eqVol;
            if (curVolL != eqVol && NT_SUCCESS(DsOrcaUsbSetFeatureControl(
                    engine, engine->Desc.fu_playback_id, DSORCA_UAC2_FU_VOLUME_CONTROL,
                    1u, &vL, sizeof(vL), TRUE))) {
                curVolL = eqVol;
            }
            if (curVolR != eqVol && NT_SUCCESS(DsOrcaUsbSetFeatureControl(
                    engine, engine->Desc.fu_playback_id, DSORCA_UAC2_FU_VOLUME_CONTROL,
                    2u, &vR, sizeof(vR), TRUE))) {
                curVolR = eqVol;
            }
        }
        if (gotL || gotR) {
            KeAcquireSpinLock(&mixer->Lock, &oldIrql);
            if (gotL) {
                mixer->Topology.PlaybackVolKs[0] = ((LONG)curVolL) * 256L;
            }
            if (gotR) {
                mixer->Topology.PlaybackVolKs[1] = ((LONG)curVolR) * 256L;
            }
            KeReleaseSpinLock(&mixer->Lock, oldIrql);
        }
        if (NT_SUCCESS(DsOrcaUsbSetFeatureControl(
                engine, engine->Desc.fu_playback_id, DSORCA_UAC2_FU_MUTE_CONTROL,
                0u, &curMute, sizeof(curMute), FALSE))) {
            KeAcquireSpinLock(&mixer->Lock, &oldIrql);
            mixer->Topology.PlaybackMuted = (curMute != 0u) ? TRUE : FALSE;
            KeReleaseSpinLock(&mixer->Lock, oldIrql);
        }
    }

    /* Capture FU (0x0B): master mute + master volume on ch 0 */
    if (engine->Desc.fu_capture_id != 0u) {
        status = DsOrcaQueryUac2VolRange(engine, engine->Desc.fu_capture_id, 0u, &minKs, &maxKs, &stepKs);
        if (!NT_SUCCESS(status)) {
            status = DsOrcaQueryUac2VolRange(engine, engine->Desc.fu_capture_id, 1u, &minKs, &maxKs, &stepKs);
        }
        if (NT_SUCCESS(status)) {
            KeAcquireSpinLock(&mixer->Lock, &oldIrql);
            mixer->Topology.CaptureMinKs = minKs;
            mixer->Topology.CaptureMaxKs = maxKs;
            mixer->Topology.CaptureStepKs = stepKs;
            KeReleaseSpinLock(&mixer->Lock, oldIrql);
        }

        if (NT_SUCCESS(DsOrcaUsbSetFeatureControl(
                engine, engine->Desc.fu_capture_id, DSORCA_UAC2_FU_VOLUME_CONTROL,
                0u, &curVol, sizeof(curVol), FALSE))) {
            KeAcquireSpinLock(&mixer->Lock, &oldIrql);
            mixer->Topology.CaptureVolKs[0] = ((LONG)curVol) * 256L;
            mixer->Topology.CaptureVolKs[1] = ((LONG)curVol) * 256L;
            KeReleaseSpinLock(&mixer->Lock, oldIrql);
        }
        if (NT_SUCCESS(DsOrcaUsbSetFeatureControl(
                engine, engine->Desc.fu_capture_id, DSORCA_UAC2_FU_MUTE_CONTROL,
                0u, &curMute, sizeof(curMute), FALSE))) {
            KeAcquireSpinLock(&mixer->Lock, &oldIrql);
            mixer->Topology.CaptureMuted = (curMute != 0u) ? TRUE : FALSE;
            KeReleaseSpinLock(&mixer->Lock, oldIrql);
        }
    }
}

NTSTATUS CDsOrcaTopologyMiniport::PropertyHandler_Volume(
    _In_ PPCPROPERTY_REQUEST PropertyRequest
    )
{
    CDsOrcaTopologyMiniport* miniport = FromPropertyRequest(PropertyRequest);
    PDSORCA_DEVICE_EXT devExt;
    PDSORCA_ENGINE_MIXER mixer;
    PDSORCA_USB_ENGINE engine;
    BOOLEAN isCapture;
    UCHAR fuId;
    LONG channel = 0;
    LONG minKs;
    LONG maxKs;
    LONG stepKs;
    KIRQL oldIrql;
    NTSTATUS status;

    if (miniport == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    devExt = miniport->GetDevExt();
    mixer = &devExt->Mixer;
    engine = &devExt->UsbEngine;

    if (PropertyRequest->Node == DSORCA_TOPO_NODE_PB_VOLUME) {
        isCapture = FALSE;
        fuId = engine->Desc.fu_playback_id;
    } else if (PropertyRequest->Node == DSORCA_TOPO_NODE_CAP_VOLUME) {
        isCapture = TRUE;
        fuId = engine->Desc.fu_capture_id;
    } else {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&mixer->Lock, &oldIrql);
    minKs  = isCapture ? mixer->Topology.CaptureMinKs  : mixer->Topology.PlaybackMinKs;
    maxKs  = isCapture ? mixer->Topology.CaptureMaxKs  : mixer->Topology.PlaybackMaxKs;
    stepKs = isCapture ? mixer->Topology.CaptureStepKs : mixer->Topology.PlaybackStepKs;
    KeReleaseSpinLock(&mixer->Lock, oldIrql);

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        typedef struct _DSORCA_VOL_BASICSUPPORT {
            KSPROPERTY_DESCRIPTION   Desc;
            KSPROPERTY_MEMBERSHEADER Header;
            KSPROPERTY_STEPPING_LONG Step;
        } DSORCA_VOL_BASICSUPPORT;

        if (PropertyRequest->ValueSize == sizeof(ULONG)) {
            status = DsOrcaValidateValueBuffer(PropertyRequest, sizeof(ULONG));
            if (NT_SUCCESS(status)) {
                *(PULONG)PropertyRequest->Value =
                    KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT;
                PropertyRequest->ValueSize = sizeof(ULONG);
            }
            return status;
        }

        if (PropertyRequest->ValueSize == sizeof(KSPROPERTY_DESCRIPTION)) {
            PKSPROPERTY_DESCRIPTION desc = (PKSPROPERTY_DESCRIPTION)PropertyRequest->Value;
            if (desc == NULL) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            RtlZeroMemory(desc, sizeof(*desc));
            desc->AccessFlags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT;
            desc->DescriptionSize = sizeof(DSORCA_VOL_BASICSUPPORT);
            desc->PropTypeSet.Set = KSPROPTYPESETID_General;
            desc->PropTypeSet.Id = VT_I4;
            desc->MembersListCount = 1u;
            PropertyRequest->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
            return STATUS_SUCCESS;
        }

        status = DsOrcaValidateValueBuffer(PropertyRequest, sizeof(DSORCA_VOL_BASICSUPPORT));
        if (!NT_SUCCESS(status)) {
            return status;
        }

        {
            DSORCA_VOL_BASICSUPPORT* bs = (DSORCA_VOL_BASICSUPPORT*)PropertyRequest->Value;
            RtlZeroMemory(bs, sizeof(*bs));
            bs->Desc.AccessFlags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT;
            bs->Desc.DescriptionSize = sizeof(*bs);
            bs->Desc.PropTypeSet.Set = KSPROPTYPESETID_General;
            bs->Desc.PropTypeSet.Id = VT_I4;
            bs->Desc.MembersListCount = 1u;

            bs->Header.MembersFlags = KSPROPERTY_MEMBER_STEPPEDRANGES;
            bs->Header.MembersSize = sizeof(KSPROPERTY_STEPPING_LONG);
            bs->Header.MembersCount = 1u;
            bs->Header.Flags = KSPROPERTY_MEMBER_FLAG_BASICSUPPORT_UNIFORM;

            bs->Step.SteppingDelta = (ULONG)stepKs;
            bs->Step.Bounds.SignedMinimum = minKs;
            bs->Step.Bounds.SignedMaximum = maxKs;
            PropertyRequest->ValueSize = sizeof(*bs);
        }
        return STATUS_SUCCESS;
    }

    if (PropertyRequest->Instance != NULL && PropertyRequest->InstanceSize >= sizeof(LONG)) {
        channel = *(PLONG)PropertyRequest->Instance;
    }

    status = DsOrcaValidateValueBuffer(PropertyRequest, sizeof(LONG));
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_GET) {
        if (channel != 0) {
            return STATUS_INVALID_PARAMETER;
        }
        ULONG chIdx = 0u;
        BOOLEAN useSoft;
        LONG cachedKs;

        KeAcquireSpinLock(&mixer->Lock, &oldIrql);
        useSoft = isCapture ? mixer->Topology.UseSoftCaptureVol : mixer->Topology.UseSoftPlaybackVol;
        cachedKs = isCapture ? mixer->Topology.CaptureVolKs[chIdx] : mixer->Topology.PlaybackVolKs[chIdx];
        KeReleaseSpinLock(&mixer->Lock, oldIrql);

        if (!useSoft && fuId != 0u) {
            INT16 vol16 = 0;
            UCHAR uacCh = isCapture ? 0u : (UCHAR)(chIdx + 1u);
            status = DsOrcaUsbSetFeatureControl(
                engine, fuId, DSORCA_UAC2_FU_VOLUME_CONTROL, uacCh, &vol16, sizeof(vol16), FALSE);
            if (!NT_SUCCESS(status) && !DsOrcaIsDeviceDisconnectStatus(status) && uacCh != 0u) {
                status = DsOrcaUsbSetFeatureControl(
                    engine, fuId, DSORCA_UAC2_FU_VOLUME_CONTROL, 0u, &vol16, sizeof(vol16), FALSE);
            }
            if (NT_SUCCESS(status)) {
                cachedKs = ((LONG)vol16) * 256L;
                KeAcquireSpinLock(&mixer->Lock, &oldIrql);
                if (isCapture) {
                    mixer->Topology.CaptureVolKs[0] = cachedKs;
                    mixer->Topology.CaptureVolKs[1] = cachedKs;
                } else {
                    mixer->Topology.PlaybackVolKs[chIdx] = cachedKs;
                }
                KeReleaseSpinLock(&mixer->Lock, oldIrql);
            } else if (!DsOrcaIsDeviceDisconnectStatus(status)) {
                KeAcquireSpinLock(&mixer->Lock, &oldIrql);
                if (isCapture) {
                    mixer->Topology.UseSoftCaptureVol = TRUE;
                    mixer->Topology.CaptureSoftGainQ15[0] = DsOrcaTopologyDbKsToQ15(mixer->Topology.CaptureVolKs[0]);
                    mixer->Topology.CaptureSoftGainQ15[1] = DsOrcaTopologyDbKsToQ15(mixer->Topology.CaptureVolKs[1]);
                } else {
                    mixer->Topology.UseSoftPlaybackVol = TRUE;
                    mixer->Topology.PlaybackSoftGainQ15[0] = DsOrcaTopologyDbKsToQ15(mixer->Topology.PlaybackVolKs[0]);
                    mixer->Topology.PlaybackSoftGainQ15[1] = DsOrcaTopologyDbKsToQ15(mixer->Topology.PlaybackVolKs[1]);
                }
                KeReleaseSpinLock(&mixer->Lock, oldIrql);
            } else {
                return status;
            }
        }

        *(PLONG)PropertyRequest->Value = cachedKs;
        PropertyRequest->ValueSize = sizeof(LONG);
        return STATUS_SUCCESS;
    }

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_SET) {
        if (channel != 0 && channel != -1) {
            return STATUS_INVALID_PARAMETER;
        }
        LONG reqKs = DsOrcaClampLong(*(PLONG)PropertyRequest->Value, minKs, maxKs);
        INT16 vol16 = (INT16)(reqKs / 256L);
        ULONG q15 = DsOrcaTopologyDbKsToQ15(reqKs);
        NTSTATUS hwStatus = STATUS_UNSUCCESSFUL;

        if (fuId != 0u) {
            if (isCapture) {
                hwStatus = DsOrcaUsbSetFeatureControl(
                    engine, fuId, DSORCA_UAC2_FU_VOLUME_CONTROL, 0u, &vol16, sizeof(vol16), TRUE);
            } else {
                /* Always write both Left (ch 1) and Right (ch 2) on FU 0x09 together so L/R stay locked in balance */
                INT16 vL = vol16;
                INT16 vR = vol16;
                NTSTATUS stL = DsOrcaUsbSetFeatureControl(
                    engine, fuId, DSORCA_UAC2_FU_VOLUME_CONTROL, 1u, &vL, sizeof(vL), TRUE);
                NTSTATUS stR = DsOrcaUsbSetFeatureControl(
                    engine, fuId, DSORCA_UAC2_FU_VOLUME_CONTROL, 2u, &vR, sizeof(vR), TRUE);
                if (DsOrcaIsDeviceDisconnectStatus(stL)) {
                    hwStatus = stL;
                } else if (DsOrcaIsDeviceDisconnectStatus(stR)) {
                    hwStatus = stR;
                } else if (NT_SUCCESS(stL) && NT_SUCCESS(stR)) {
                    hwStatus = STATUS_SUCCESS;
                } else {
                    hwStatus = !NT_SUCCESS(stL) ? stL : stR;
                }
            }

            if (DsOrcaIsDeviceDisconnectStatus(hwStatus)) {
                return hwStatus;
            }
        }

        KeAcquireSpinLock(&mixer->Lock, &oldIrql);
        {
            BOOLEAN useSoftVol = NT_SUCCESS(hwStatus) ? FALSE : TRUE;
            ULONG effectiveQ15 = useSoftVol ? q15 : 32768u;
            if (isCapture) {
                mixer->Topology.CaptureVolKs[0] = reqKs;
                mixer->Topology.CaptureVolKs[1] = reqKs;
                mixer->Topology.CaptureSoftGainQ15[0] = effectiveQ15;
                mixer->Topology.CaptureSoftGainQ15[1] = effectiveQ15;
                mixer->Topology.UseSoftCaptureVol = useSoftVol;
            } else {
                mixer->Topology.PlaybackVolKs[0] = reqKs;
                mixer->Topology.PlaybackVolKs[1] = reqKs;
                mixer->Topology.PlaybackSoftGainQ15[0] = effectiveQ15;
                mixer->Topology.PlaybackSoftGainQ15[1] = effectiveQ15;
                mixer->Topology.UseSoftPlaybackVol = useSoftVol;
            }
        }
        KeReleaseSpinLock(&mixer->Lock, oldIrql);

        PropertyRequest->ValueSize = sizeof(LONG);
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_PARAMETER;
}

NTSTATUS CDsOrcaTopologyMiniport::PropertyHandler_Mute(
    _In_ PPCPROPERTY_REQUEST PropertyRequest
    )
{
    CDsOrcaTopologyMiniport* miniport = FromPropertyRequest(PropertyRequest);
    PDSORCA_DEVICE_EXT devExt;
    PDSORCA_ENGINE_MIXER mixer;
    PDSORCA_USB_ENGINE engine;
    BOOLEAN isCapture;
    UCHAR fuId;
    KIRQL oldIrql;
    NTSTATUS status;

    if (miniport == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    devExt = miniport->GetDevExt();
    mixer = &devExt->Mixer;
    engine = &devExt->UsbEngine;

    if (PropertyRequest->Node == DSORCA_TOPO_NODE_PB_MUTE) {
        isCapture = FALSE;
        fuId = engine->Desc.fu_playback_id;
    } else if (PropertyRequest->Node == DSORCA_TOPO_NODE_CAP_MUTE) {
        isCapture = TRUE;
        fuId = engine->Desc.fu_capture_id;
    } else {
        return STATUS_INVALID_PARAMETER;
    }

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        if (PropertyRequest->ValueSize == sizeof(ULONG)) {
            status = DsOrcaValidateValueBuffer(PropertyRequest, sizeof(ULONG));
            if (NT_SUCCESS(status)) {
                *(PULONG)PropertyRequest->Value =
                    KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT;
                PropertyRequest->ValueSize = sizeof(ULONG);
            }
            return status;
        }

        status = DsOrcaValidateValueBuffer(PropertyRequest, sizeof(KSPROPERTY_DESCRIPTION));
        if (!NT_SUCCESS(status)) {
            return status;
        }
        {
            PKSPROPERTY_DESCRIPTION desc = (PKSPROPERTY_DESCRIPTION)PropertyRequest->Value;
            RtlZeroMemory(desc, sizeof(*desc));
            desc->AccessFlags = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_SET | KSPROPERTY_TYPE_BASICSUPPORT;
            desc->DescriptionSize = sizeof(KSPROPERTY_DESCRIPTION);
            desc->PropTypeSet.Set = KSPROPTYPESETID_General;
            desc->PropTypeSet.Id = VT_BOOL;
            desc->MembersListCount = 0u;
            PropertyRequest->ValueSize = sizeof(KSPROPERTY_DESCRIPTION);
        }
        return STATUS_SUCCESS;
    }

    status = DsOrcaValidateValueBuffer(PropertyRequest, sizeof(BOOL));
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_GET) {
        BOOLEAN useSoft;
        BOOLEAN cachedMute;

        KeAcquireSpinLock(&mixer->Lock, &oldIrql);
        useSoft = isCapture ? mixer->Topology.UseSoftCaptureMute : mixer->Topology.UseSoftPlaybackMute;
        cachedMute = isCapture ? mixer->Topology.CaptureMuted : mixer->Topology.PlaybackMuted;
        KeReleaseSpinLock(&mixer->Lock, oldIrql);

        if (!useSoft && fuId != 0u) {
            UCHAR muteByte = 0u;
            status = DsOrcaUsbSetFeatureControl(
                engine, fuId, DSORCA_UAC2_FU_MUTE_CONTROL, 0u, &muteByte, sizeof(muteByte), FALSE);
            if (NT_SUCCESS(status)) {
                cachedMute = (muteByte != 0u) ? TRUE : FALSE;
                KeAcquireSpinLock(&mixer->Lock, &oldIrql);
                if (isCapture) {
                    mixer->Topology.CaptureMuted = cachedMute;
                } else {
                    mixer->Topology.PlaybackMuted = cachedMute;
                }
                KeReleaseSpinLock(&mixer->Lock, oldIrql);
            } else if (!DsOrcaIsDeviceDisconnectStatus(status)) {
                KeAcquireSpinLock(&mixer->Lock, &oldIrql);
                if (isCapture) {
                    mixer->Topology.UseSoftCaptureMute = TRUE;
                } else {
                    mixer->Topology.UseSoftPlaybackMute = TRUE;
                }
                KeReleaseSpinLock(&mixer->Lock, oldIrql);
            } else {
                return status;
            }
        }

        *(PBOOL)PropertyRequest->Value = cachedMute ? TRUE : FALSE;
        PropertyRequest->ValueSize = sizeof(BOOL);
        return STATUS_SUCCESS;
    }

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_SET) {
        BOOLEAN mute = (*(PBOOL)PropertyRequest->Value != FALSE) ? TRUE : FALSE;
        UCHAR muteByte = mute ? 1u : 0u;
        NTSTATUS hwStatus = STATUS_UNSUCCESSFUL;

        if (fuId != 0u) {
            hwStatus = DsOrcaUsbSetFeatureControl(
                engine, fuId, DSORCA_UAC2_FU_MUTE_CONTROL, 0u, &muteByte, sizeof(muteByte), TRUE);
            if (DsOrcaIsDeviceDisconnectStatus(hwStatus)) {
                return hwStatus;
            }
        }

        KeAcquireSpinLock(&mixer->Lock, &oldIrql);
        if (isCapture) {
            mixer->Topology.CaptureMuted = mute;
            mixer->Topology.UseSoftCaptureMute = NT_SUCCESS(hwStatus) ? FALSE : TRUE;
        } else {
            mixer->Topology.PlaybackMuted = mute;
            mixer->Topology.UseSoftPlaybackMute = NT_SUCCESS(hwStatus) ? FALSE : TRUE;
        }
        KeReleaseSpinLock(&mixer->Lock, oldIrql);

        PropertyRequest->ValueSize = sizeof(BOOL);
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_PARAMETER;
}

NTSTATUS CDsOrcaTopologyMiniport::PropertyHandler_CpuResources(
    _In_ PPCPROPERTY_REQUEST PropertyRequest
    )
{
    NTSTATUS status;

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_BASICSUPPORT) {
        status = DsOrcaValidateValueBuffer(PropertyRequest, sizeof(ULONG));
        if (NT_SUCCESS(status)) {
            *(PULONG)PropertyRequest->Value = KSPROPERTY_TYPE_GET | KSPROPERTY_TYPE_BASICSUPPORT;
            PropertyRequest->ValueSize = sizeof(ULONG);
        }
        return status;
    }

    if (PropertyRequest->Verb & KSPROPERTY_TYPE_GET) {
        status = DsOrcaValidateValueBuffer(PropertyRequest, sizeof(LONG));
        if (NT_SUCCESS(status)) {
            *(PLONG)PropertyRequest->Value = KSAUDIO_CPU_RESOURCES_NOT_HOST_CPU;
            PropertyRequest->ValueSize = sizeof(LONG);
        }
        return status;
    }

    return STATUS_INVALID_PARAMETER;
}

NTSTATUS DsOrcaTopoVolumeHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    return CDsOrcaTopologyMiniport::PropertyHandler_Volume(PropertyRequest);
}

NTSTATUS DsOrcaTopoMuteHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    return CDsOrcaTopologyMiniport::PropertyHandler_Mute(PropertyRequest);
}

NTSTATUS DsOrcaTopoCpuHandler(_In_ PPCPROPERTY_REQUEST PropertyRequest)
{
    return CDsOrcaTopologyMiniport::PropertyHandler_CpuResources(PropertyRequest);
}

static PCPROPERTY_ITEM g_DsOrcaVolumeProperties[] = {
    {
        &KSPROPSETID_Audio,
        KSPROPERTY_AUDIO_VOLUMELEVEL,
        PCPROPERTY_ITEM_FLAG_GET | PCPROPERTY_ITEM_FLAG_SET | PCPROPERTY_ITEM_FLAG_BASICSUPPORT,
        DsOrcaTopoVolumeHandler
    },
    {
        &KSPROPSETID_Audio,
        KSPROPERTY_AUDIO_CPU_RESOURCES,
        PCPROPERTY_ITEM_FLAG_GET | PCPROPERTY_ITEM_FLAG_BASICSUPPORT,
        DsOrcaTopoCpuHandler
    }
};

static DEFINE_PCAUTOMATION_TABLE_PROP(g_DsOrcaVolumeAutomation, g_DsOrcaVolumeProperties);

static PCPROPERTY_ITEM g_DsOrcaMuteProperties[] = {
    {
        &KSPROPSETID_Audio,
        KSPROPERTY_AUDIO_MUTE,
        PCPROPERTY_ITEM_FLAG_GET | PCPROPERTY_ITEM_FLAG_SET | PCPROPERTY_ITEM_FLAG_BASICSUPPORT,
        DsOrcaTopoMuteHandler
    },
    {
        &KSPROPSETID_Audio,
        KSPROPERTY_AUDIO_CPU_RESOURCES,
        PCPROPERTY_ITEM_FLAG_GET | PCPROPERTY_ITEM_FLAG_BASICSUPPORT,
        DsOrcaTopoCpuHandler
    }
};

static DEFINE_PCAUTOMATION_TABLE_PROP(g_DsOrcaMuteAutomation, g_DsOrcaMuteProperties);

static KSDATARANGE g_DsOrcaTopoPinRange = {
    sizeof(KSDATARANGE),
    0u,
    0u,
    0u,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
};

static PKSDATARANGE g_DsOrcaTopoPinRanges[] = {
    &g_DsOrcaTopoPinRange
};

static PCPIN_DESCRIPTOR g_DsOrcaTopoPins[] = {
    /* Pin 0: DSORCA_TOPO_PIN_RENDER_IN (Bridge from WaveRT Render) */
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
            SIZEOF_ARRAY(g_DsOrcaTopoPinRanges),
            g_DsOrcaTopoPinRanges,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    },
    /* Pin 1: DSORCA_TOPO_PIN_RENDER_OUT (Speakers endpoint) */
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
            SIZEOF_ARRAY(g_DsOrcaTopoPinRanges),
            g_DsOrcaTopoPinRanges,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSNODETYPE_SPEAKER,
            &KSNODETYPE_SPEAKER,
            0
        }
    },
    /* Pin 2: DSORCA_TOPO_PIN_CAPTURE_IN (Line endpoint) */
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
            SIZEOF_ARRAY(g_DsOrcaTopoPinRanges),
            g_DsOrcaTopoPinRanges,
            KSPIN_DATAFLOW_IN,
            KSPIN_COMMUNICATION_NONE,
            &KSNODETYPE_LINE_CONNECTOR,
            &KSNODETYPE_LINE_CONNECTOR,
            0
        }
    },
    /* Pin 3: DSORCA_TOPO_PIN_CAPTURE_OUT (Bridge to WaveRT Capture) */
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
            SIZEOF_ARRAY(g_DsOrcaTopoPinRanges),
            g_DsOrcaTopoPinRanges,
            KSPIN_DATAFLOW_OUT,
            KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO,
            NULL,
            0
        }
    }
};

static PCNODE_DESCRIPTOR g_DsOrcaTopoNodes[] = {
    { 0u, &g_DsOrcaVolumeAutomation, &KSNODETYPE_VOLUME, NULL },
    { 0u, &g_DsOrcaMuteAutomation,   &KSNODETYPE_MUTE,   NULL },
    { 0u, &g_DsOrcaVolumeAutomation, &KSNODETYPE_VOLUME, NULL },
    { 0u, &g_DsOrcaMuteAutomation,   &KSNODETYPE_MUTE,   NULL }
};

static PCCONNECTION_DESCRIPTOR g_DsOrcaTopoConnections[] = {
    { PCFILTER_NODE,                DSORCA_TOPO_PIN_RENDER_IN,   DSORCA_TOPO_NODE_PB_VOLUME,  1u },
    { DSORCA_TOPO_NODE_PB_VOLUME,   0u,                          DSORCA_TOPO_NODE_PB_MUTE,    1u },
    { DSORCA_TOPO_NODE_PB_MUTE,     0u,                          PCFILTER_NODE,               DSORCA_TOPO_PIN_RENDER_OUT },

    { PCFILTER_NODE,                DSORCA_TOPO_PIN_CAPTURE_IN,  DSORCA_TOPO_NODE_CAP_VOLUME, 1u },
    { DSORCA_TOPO_NODE_CAP_VOLUME,  0u,                          DSORCA_TOPO_NODE_CAP_MUTE,   1u },
    { DSORCA_TOPO_NODE_CAP_MUTE,    0u,                          PCFILTER_NODE,               DSORCA_TOPO_PIN_CAPTURE_OUT }
};

static GUID g_DsOrcaTopoCategories[] = {
    STATICGUIDOF(KSCATEGORY_AUDIO),
    STATICGUIDOF(KSCATEGORY_TOPOLOGY)
};

static PCFILTER_DESCRIPTOR g_DsOrcaTopoFilterDescriptor = {
    0u,
    NULL,
    sizeof(PCPIN_DESCRIPTOR),
    SIZEOF_ARRAY(g_DsOrcaTopoPins),
    g_DsOrcaTopoPins,
    sizeof(PCNODE_DESCRIPTOR),
    SIZEOF_ARRAY(g_DsOrcaTopoNodes),
    g_DsOrcaTopoNodes,
    SIZEOF_ARRAY(g_DsOrcaTopoConnections),
    g_DsOrcaTopoConnections,
    SIZEOF_ARRAY(g_DsOrcaTopoCategories),
    g_DsOrcaTopoCategories
};

STDMETHODIMP_(NTSTATUS) CDsOrcaTopologyMiniport::GetDescription(
    _Out_ PPCFILTER_DESCRIPTOR* Description
    )
{
    if (Description == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *Description = &g_DsOrcaTopoFilterDescriptor;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaTopologyMiniport::DataRangeIntersection(
    _In_ ULONG PinId,
    _In_ PKSDATARANGE DataRange,
    _In_ PKSDATARANGE MatchingDataRange,
    _In_ ULONG OutputBufferLength,
    _Out_writes_bytes_to_opt_(OutputBufferLength, *ResultantFormatLength) PVOID ResultantFormat,
    _Out_ PULONG ResultantFormatLength
    )
{
    UNREFERENCED_PARAMETER(PinId);
    UNREFERENCED_PARAMETER(DataRange);
    UNREFERENCED_PARAMETER(MatchingDataRange);
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(ResultantFormat);

    if (ResultantFormatLength != NULL) {
        *ResultantFormatLength = 0u;
    }
    return STATUS_NOT_IMPLEMENTED;
}

STDMETHODIMP_(NTSTATUS) CDsOrcaTopologyMiniport::Init(
    _In_ PUNKNOWN UnknownAdapter,
    _In_ PRESOURCELIST ResourceList,
    _In_ PPORTTOPOLOGY Port
    )
{
    UNREFERENCED_PARAMETER(UnknownAdapter);
    UNREFERENCED_PARAMETER(ResourceList);

    if (Port == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    m_Port = Port;
    m_Port->AddRef();

    QueryInitialFeatureUnitRanges();
    return STATUS_SUCCESS;
}

extern "C" NTSTATUS CreateMiniportTopology_DsOrca(
    _Out_ PUNKNOWN* UnknownMiniport,
    _In_opt_ PUNKNOWN UnknownOuter,
    _In_ POOL_TYPE PoolType,
    _In_ PDSORCA_DEVICE_EXT DevExt
    )
{
    CDsOrcaTopologyMiniport* miniport;

    UNREFERENCED_PARAMETER(UnknownOuter);
    UNREFERENCED_PARAMETER(PoolType);

    if (UnknownMiniport == NULL || DevExt == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    *UnknownMiniport = NULL;

    miniport = new (NonPagedPool, DSORCA_POOL_TAG) CDsOrcaTopologyMiniport(DevExt);
    if (miniport == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    *UnknownMiniport = static_cast<PUNKNOWN>(static_cast<PMINIPORTTOPOLOGY>(miniport));
    return STATUS_SUCCESS;
}
