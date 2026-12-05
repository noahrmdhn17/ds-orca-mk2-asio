#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <ntddk.h>
#include <usb.h>
#include <usbioctl.h>
#include <usbdlib.h>

#include "shared/dsorca_ioctl.h"
#include "core/uac2_desc.h"
#include "core/cadence.h"
#include "core/pcm24.h"
#include "core/mixer_src.h"

#define DSORCA_POOL_TAG              'acrO'

static __inline PVOID DsOrcaAllocNonPaged(
    _In_ SIZE_T NumberOfBytes
    )
{
#pragma warning(push)
#pragma warning(disable : 4996)
    return ExAllocatePoolWithTag(NonPagedPool, NumberOfBytes, DSORCA_POOL_TAG);
#pragma warning(pop)
}

#define DSORCA_URB_RING_NORMAL_DEPTH 6u
#define DSORCA_URB_RING_MAX_DEPTH    8u
#define DSORCA_URB_RING_DEPTH        DSORCA_URB_RING_NORMAL_DEPTH
#define DSORCA_UFRAMES_PER_URB       8u
#define DSORCA_MAX_UFRAME_BYTES      156u
#define DSORCA_MAX_FRAMES_PER_UFRAME 26u
#define DSORCA_MAX_SUPPORTED_RATES   8u
#define DSORCA_DEFAULT_SAMPLE_RATE   48000u

#define DSORCA_UAC2_REQ_CUR                  0x01u
#define DSORCA_UAC2_REQ_RANGE                0x02u
#define DSORCA_UAC2_CS_SAM_FREQ_CONTROL      0x01u
#define DSORCA_UAC2_CS_CLOCK_VALID_CONTROL   0x02u
#define DSORCA_UAC2_FU_MUTE_CONTROL          0x01u
#define DSORCA_UAC2_FU_VOLUME_CONTROL        0x02u

typedef VOID (*PFN_DSORCA_MIXER_PULL_OUT)(
    _In_ PVOID Context,
    _Out_writes_(Frames * 2) INT32* OutInterleavedFrames,
    _In_ ULONG Frames
    );

typedef VOID (*PFN_DSORCA_MIXER_PUSH_IN)(
    _In_ PVOID Context,
    _In_reads_(Frames * 2) const INT32* InInterleavedFrames,
    _In_ ULONG Frames
    );

typedef VOID (*PFN_DSORCA_MIXER_BUS_RESTART)(
    _In_ PVOID Context
    );

typedef struct _DSORCA_USB_ENGINE DSORCA_USB_ENGINE, *PDSORCA_USB_ENGINE;

typedef struct _DSORCA_ISOCH_URB_CTX {
    PDSORCA_USB_ENGINE Engine;
    PIRP               Irp;
    PURB               Urb;
    PUCHAR             Buffer;
    ULONG              BufferBytes;
    ULONG              UrbSize;
    ULONG              SlotIndex;
    BOOLEAN            IsIn;
    ULONG              SyncChainCount;
    KDPC               ResubmitDpc;
    KSPIN_LOCK         Lock;
    volatile LONG      InFlight;
    INT32              ScratchFrames[DSORCA_UFRAMES_PER_URB * DSORCA_MAX_FRAMES_PER_UFRAME * 2u];
} DSORCA_ISOCH_URB_CTX, *PDSORCA_ISOCH_URB_CTX;

struct _DSORCA_USB_ENGINE {
    PDEVICE_OBJECT                Pdo;
    PDEVICE_OBJECT                LowerDo;

    PUSB_CONFIGURATION_DESCRIPTOR ConfigDesc;
    ULONG                         ConfigDescLength;
    USBD_CONFIGURATION_HANDLE     ConfigurationHandle;

    DSORCA_UAC2_DESC              Desc;
    ULONG                         SupportedRates[DSORCA_MAX_SUPPORTED_RATES];
    ULONG                         NumSupportedRates;
    ULONG                         ActiveSampleRate;
    BOOLEAN                       ClockConfigured;

    USBD_PIPE_HANDLE              PbPipeHandle;
    ULONG                         PbMaxPacketSize;
    USBD_PIPE_HANDLE              CapPipeHandle;
    ULONG                         CapMaxPacketSize;
    BOOLEAN                       InterfacesSelected;

    KMUTEX                        ControlMutex;
    KSPIN_LOCK                    OutCadenceLock;
    DSORCA_CADENCE                OutCadence;

    EX_RUNDOWN_REF                IsochRundown;
    KEVENT                        AllUrbsCompletedEvent;
    volatile LONG                 Stopping;
    volatile LONG                 IsochRunning;
    volatile LONG                 DeviceRemoved;
    volatile LONG                 PendingUrbCount;

    BOOLEAN                       AsioActive;
    ULONG                         WaveRtStreamCount;

    PFN_DSORCA_MIXER_PULL_OUT     PullCb;
    PFN_DSORCA_MIXER_PUSH_IN      PushCb;
    PFN_DSORCA_MIXER_BUS_RESTART  BusRestartCb;
    PVOID                         MixerContext;

    volatile LONG64               PlaybackFrames;
    volatile LONG64               CaptureFrames;
    volatile LONG                 XrunCount;

    volatile LONG                 SafeModeEnabled;
    ULONG                         ActiveRingDepth;

    USHORT                        VendorId;
    USHORT                        ProductId;
    USHORT                        BcdDevice;
    WCHAR                         ManufacturerStr[64];
    WCHAR                         ProductStr[64];
    WCHAR                         SerialNumberStr[64];

    DSORCA_ISOCH_URB_CTX          OutRing[DSORCA_URB_RING_MAX_DEPTH];
    DSORCA_ISOCH_URB_CTX          InRing[DSORCA_URB_RING_MAX_DEPTH];
};

NTSTATUS DsOrcaUsbInit(
    _In_ PDEVICE_OBJECT Pdo,
    _In_ PDEVICE_OBJECT LowerDo,
    _Out_ PDSORCA_USB_ENGINE Engine
    );

VOID DsOrcaUsbCleanup(
    _Inout_ PDSORCA_USB_ENGINE Engine
    );

NTSTATUS DsOrcaUsbStart(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_opt_ PFN_DSORCA_MIXER_PULL_OUT PullCb,
    _In_opt_ PFN_DSORCA_MIXER_PUSH_IN PushCb,
    _In_opt_ PVOID MixerContext
    );

VOID DsOrcaUsbStopAndDrain(
    _Inout_ PDSORCA_USB_ENGINE Engine
    );

NTSTATUS DsOrcaUsbAcquireStream(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ ULONG RequestedRate,
    _In_ BOOLEAN IsAsio,
    _Out_opt_ PBOOLEAN BusRestarted
    );

VOID DsOrcaUsbReleaseStream(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ BOOLEAN IsAsio
    );

NTSTATUS DsOrcaUsbSetSampleRate(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ ULONG SampleRate
    );

NTSTATUS DsOrcaUsbSetFeatureControl(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR UnitId,
    _In_ UCHAR ControlSelector,
    _In_ UCHAR Channel,
    _Inout_updates_bytes_(Length) PVOID Buffer,
    _In_ USHORT Length,
    _In_ BOOLEAN Set
    );

NTSTATUS DsOrcaUsbControlRequest(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR Request,
    _In_ UCHAR UnitId,
    _In_ UCHAR ControlSelector,
    _In_ UCHAR Channel,
    _Inout_updates_bytes_(*Length) PVOID Buffer,
    _Inout_ PUSHORT Length,
    _In_ BOOLEAN Set
    );

/* Internal shared helpers between usb_uac2.c and usb_isoch.c */
NTSTATUS DsOrcaUsbSubmitUrbSync(
    _In_ PDEVICE_OBJECT LowerDo,
    _Inout_ PURB Urb,
    _In_ ULONG TimeoutMs
    );

NTSTATUS DsOrcaUsbSelectAltSettingLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ UCHAR InterfaceNumber,
    _In_ UCHAR AlternateSetting,
    _In_ UCHAR ExpectedEndpoint,
    _Out_opt_ USBD_PIPE_HANDLE* OutPipeHandle,
    _Out_opt_ PULONG OutMaxPacketSize
    );

NTSTATUS DsOrcaUsbResetPipeLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine,
    _In_ USBD_PIPE_HANDLE PipeHandle
    );

NTSTATUS DsOrcaUsbEnsureStreamingLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine
    );

NTSTATUS DsOrcaIsochStartLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine
    );

VOID DsOrcaIsochStopAndDrainLocked(
    _Inout_ PDSORCA_USB_ENGINE Engine
    );

#ifdef _WIN64
#define DSORCA_ASIO_FILE_MAGIC         0x4153494F4D4B3301ULL
#define DSORCA_CTRL_FILE_MAGIC         0x4354524C4D4B3302ULL
#else
#define DSORCA_ASIO_FILE_MAGIC         0x4D4B3301u
#define DSORCA_CTRL_FILE_MAGIC         0x4D4B3302u
#endif
#define DSORCA_CAPTURE_FIFO_MAX_FRAMES 8192u
#define DSORCA_MIXER_SCRATCH_FRAMES    512u
#define DSORCA_WAVERT_MAX_EVENTS       4u
#define DSORCA_WAVERT_PENDING_CAP      32u

#define DSORCA_WAVE_PIN_RENDER_HOST    0u
#define DSORCA_WAVE_PIN_RENDER_BRIDGE  1u
#define DSORCA_WAVE_PIN_CAPTURE_HOST   2u
#define DSORCA_WAVE_PIN_CAPTURE_BRIDGE 3u

#define DSORCA_TOPO_PIN_RENDER_IN      0u
#define DSORCA_TOPO_PIN_RENDER_OUT     1u
#define DSORCA_TOPO_PIN_CAPTURE_IN     2u
#define DSORCA_TOPO_PIN_CAPTURE_OUT    3u

#define DSORCA_TOPO_NODE_PB_VOLUME     0u
#define DSORCA_TOPO_NODE_PB_MUTE       1u
#define DSORCA_TOPO_NODE_CAP_VOLUME    2u
#define DSORCA_TOPO_NODE_CAP_MUTE      3u

typedef struct _DSORCA_ASIO_SLOT {
    volatile LONG         Active;
    volatile LONG         BuffersPrepared;
    volatile LONG         ClientOpen;
    volatile LONG         SurpriseRemoved;
    BOOLEAN               Initialized;
    BOOLEAN               StreamAcquired;
    KMUTEX                Mutex;
    PFILE_OBJECT          OwningFileObject;
    ULONG                 BufferSamples;
    ULONG                 FrameCursor;
    ULONG                 KernelHalf;
    ULONG64               SamplePosition;
    DSORCA_SHARED_HEADER* SharedHeader;
    PVOID                 SharedBlock;
    SIZE_T                SharedBlockBytes;
    PMDL                  SharedMdl;
    PVOID                 UserMappedAddress;
    PEPROCESS             OwningProcess;
    PKEVENT               SwitchEvent;
    INT32*                InCh[DSORCA_NUM_IN_CHANNELS][DSORCA_NUM_HALF_BUFFERS];
    INT32*                OutCh[DSORCA_NUM_OUT_CHANNELS][DSORCA_NUM_HALF_BUFFERS];
    ULONG                 ClientPid;
    ULONG                 ClientBits;
    WCHAR                 ClientName[64];
} DSORCA_ASIO_SLOT, *PDSORCA_ASIO_SLOT;

typedef struct _DSORCA_WAVERT_PENDING {
    ULONG HwFrames;
    ULONG WdmBytes;
} DSORCA_WAVERT_PENDING, *PDSORCA_WAVERT_PENDING;

typedef struct _DSORCA_WAVERT_SLOT {
    volatile LONG         Active;
    BOOLEAN               IsCapture;
    PVOID                 BufferVirt;
    PMDL                  BufferMdl;
    ULONG                 BufferBytes;
    ULONG                 SampleRate;
    ULONG                 BitsPerSample;
    ULONG                 ValidBits;
    ULONG                 BlockAlign;
    ULONG                 NotificationCount;
    ULONG                 EventCount;
    PKEVENT               NotificationEvents[DSORCA_WAVERT_MAX_EVENTS];
    ULONG                 ReadOffsetBytes;
    ULONG                 WriteOffsetBytes;
    ULONG64               TotalConsumedBytes;
    ULONG64               TotalPlayedBytes;
    ULONG64               LastNotifiedPeriod;
    ULONG                 PreRollSkipHwFrames;
    DSORCA_WAVERT_PENDING Pending[DSORCA_WAVERT_PENDING_CAP];
    ULONG                 PendingHead;
    ULONG                 PendingTail;
    ULONG                 PendingCount;
    PVOID                 StreamObject;
} DSORCA_WAVERT_SLOT, *PDSORCA_WAVERT_SLOT;

typedef struct _DSORCA_TOPOLOGY_STATE {
    BOOLEAN UseSoftPlaybackVol;
    BOOLEAN UseSoftPlaybackMute;
    BOOLEAN UseSoftCaptureVol;
    BOOLEAN UseSoftCaptureMute;
    BOOLEAN PlaybackMuted;
    BOOLEAN CaptureMuted;
    LONG    PlaybackVolKs[2];
    LONG    CaptureVolKs[2];
    LONG    PlaybackMinKs;
    LONG    PlaybackMaxKs;
    LONG    PlaybackStepKs;
    LONG    CaptureMinKs;
    LONG    CaptureMaxKs;
    LONG    CaptureStepKs;
    ULONG   PlaybackSoftGainQ15[2];
    ULONG   CaptureSoftGainQ15[2];
} DSORCA_TOPOLOGY_STATE, *PDSORCA_TOPOLOGY_STATE;

typedef struct _DSORCA_ENGINE_MIXER {
    KSPIN_LOCK            Lock;
    PDSORCA_USB_ENGINE    Engine;
    DSORCA_ASIO_SLOT      AsioSlot;
    DSORCA_WAVERT_SLOT    WaveRtRender;
    DSORCA_WAVERT_SLOT    WaveRtCapture;
    DSORCA_SRC_STATE      RenderSrc;
    DSORCA_SRC_STATE      CaptureSrc;
    DSORCA_DRIFT_FIFO     CaptureFifo;
    INT32*                CaptureFifoStorage;
    ULONG                 CaptureFifoCapacity;
    LONG64                LastObservedPlaybackFrames;
    DSORCA_TOPOLOGY_STATE Topology;
    INT32                 RenderWdmInScratch[DSORCA_MIXER_SCRATCH_FRAMES * 2u];
    INT32                 RenderWdmOutScratch[DSORCA_MIXER_SCRATCH_FRAMES * 2u];
    INT32                 CaptureInScratch[DSORCA_MIXER_SCRATCH_FRAMES * 2u];
    INT32                 CaptureWdmOutScratch[DSORCA_MIXER_SCRATCH_FRAMES * 2u];
    INT32                 AsioPopScratch[DSORCA_MIXER_SCRATCH_FRAMES * 2u];
} DSORCA_ENGINE_MIXER, *PDSORCA_ENGINE_MIXER;

typedef struct _DSORCA_DEVICE_EXT {
    volatile LONG         RefCount;
    PDEVICE_OBJECT        Fdo;
    PDEVICE_OBJECT        Pdo;
    PDEVICE_OBJECT        LowerDo;
    PDEVICE_OBJECT        LowerDoRef;
    UNICODE_STRING        AsioInterfaceSymLink;
    BOOLEAN               AsioInterfaceEnabled;
    UNICODE_STRING        CtrlInterfaceSymLink;
    BOOLEAN               CtrlInterfaceEnabled;
    volatile LONG         CtrlOpenCount;
    BOOLEAN               UsbInitialized;
    BOOLEAN               SubdevicesRegistered;
    DSORCA_USB_ENGINE     UsbEngine;
    DSORCA_ENGINE_MIXER   Mixer;
} DSORCA_DEVICE_EXT, *PDSORCA_DEVICE_EXT;

VOID DsOrcaDevExtAddRef(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    );

VOID DsOrcaDevExtRelease(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    );

NTSTATUS DsOrcaMixerInit(
    _Out_ PDSORCA_ENGINE_MIXER Mixer,
    _In_ PDSORCA_USB_ENGINE Engine
    );

VOID DsOrcaMixerCleanup(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer
    );

VOID DsOrcaMixerResetCaptureFifoForAsio(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer,
    _In_ BOOLEAN IsHotStart
    );

VOID DsOrcaMixerOnHardwareRateChanged(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer,
    _In_ ULONG NewHwRate
    );

VOID DsOrcaMixerOnBusRestart(
    _In_ PVOID Context
    );

VOID DsOrcaMixerPullRenderFrames(
    _In_ PVOID Context,
    _Out_writes_(Frames * 2) INT32* OutInterleavedFrames,
    _In_ ULONG Frames
    );

VOID DsOrcaMixerPushCaptureFrames(
    _In_ PVOID Context,
    _In_reads_(Frames * 2) const INT32* InInterleavedFrames,
    _In_ ULONG Frames
    );

VOID DsOrcaWaveRtNotifyPosition(
    _Inout_ PDSORCA_ENGINE_MIXER Mixer,
    _In_ BOOLEAN IsCapture,
    _In_ ULONG HwFramesCompleted
    );

ULONG DsOrcaTopologyDbKsToQ15(
    _In_ LONG DbKs
    );

NTSTATUS DsOrcaAsioInit(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    );

NTSTATUS DsOrcaAsioHandleCreate(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    );

NTSTATUS DsOrcaAsioHandleCleanup(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    );

NTSTATUS DsOrcaAsioHandleIoctl(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    );

NTSTATUS DsOrcaCtrlHandleCreate(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    );

NTSTATUS DsOrcaCtrlHandleCleanup(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    );

NTSTATUS DsOrcaCtrlHandleIoctl(
    _Inout_ PDSORCA_DEVICE_EXT DevExt,
    _In_ PIRP Irp
    );

VOID DsOrcaAsioNotifySurpriseRemoval(
    _Inout_ PDSORCA_DEVICE_EXT DevExt
    );

NTSTATUS DsOrcaAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject
    );

#ifdef _PORTCLS_H_
NTSTATUS DsOrcaStartDevice(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PRESOURCELIST ResourceList
    );

NTSTATUS CreateMiniportWaveRT_DsOrca(
    _Out_ PUNKNOWN* UnknownMiniport,
    _In_opt_ PUNKNOWN UnknownOuter,
    _In_ POOL_TYPE PoolType,
    _In_ PDSORCA_DEVICE_EXT DevExt
    );

NTSTATUS CreateMiniportTopology_DsOrca(
    _Out_ PUNKNOWN* UnknownMiniport,
    _In_opt_ PUNKNOWN UnknownOuter,
    _In_ POOL_TYPE PoolType,
    _In_ PDSORCA_DEVICE_EXT DevExt
    );
#endif

#ifdef __cplusplus
}

void* __cdecl operator new(size_t size, POOL_TYPE poolType, ULONG tag) noexcept;
void* __cdecl operator new(size_t size, void* ptr) noexcept;
void __cdecl operator delete(void* ptr) noexcept;
void __cdecl operator delete(void* ptr, size_t size) noexcept;
void __cdecl operator delete(void* ptr, POOL_TYPE poolType, ULONG tag) noexcept;
#endif
