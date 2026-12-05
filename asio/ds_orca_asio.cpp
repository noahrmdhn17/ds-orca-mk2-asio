#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include "shared/dsorca_ioctl.h"
#include "asio/iasio_clean.h"
#include "asio/control_panel.h"
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <setupapi.h>
#include <devpkey.h>
#include <objbase.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <new>
#include <vector>

namespace {

constexpr GUID CLSID_DsOrcaMk2Asio = { 0x8B2F9A41u, 0x3C18u, 0x4D90u, { 0xA7u, 0xE2u, 0x5Fu, 0x1Bu, 0x0Cu, 0x9Eu, 0x3Du, 0x84u } };
constexpr wchar_t kClsidString[] = L"{8B2F9A41-3C18-4D90-A7E2-5F1B0C9E3D84}";
constexpr wchar_t kAsioRegKey[] = L"SOFTWARE\\ASIO\\DS-ORCA MK2";
constexpr wchar_t kClsidRegKey[] = L"SOFTWARE\\Classes\\CLSID\\{8B2F9A41-3C18-4D90-A7E2-5F1B0C9E3D84}";
constexpr wchar_t kInprocRegKey[] = L"SOFTWARE\\Classes\\CLSID\\{8B2F9A41-3C18-4D90-A7E2-5F1B0C9E3D84}\\InprocServer32";
constexpr char kDriverName[] = "DS-ORCA MK2";
constexpr long kDriverVersion = 2L;
constexpr uint32_t kSupportedRates[] = { 44100u, 48000u };

HMODULE g_hModule = nullptr;
volatile LONG g_cDllRef = 0;

void CopyBoundedAscii(char* dst, size_t dstCap, const char* src) {
    if (!dst || dstCap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t i = 0;
    for (; i + 1 < dstCap && src[i] != '\0'; ++i) dst[i] = src[i];
    dst[i] = '\0';
}

uint64_t QpcToNanoseconds(uint64_t qpcTicks, uint64_t qpcFreq) {
    if (qpcFreq == 0ULL) return 0ULL;
    return ((qpcTicks / qpcFreq) * 1000000000ULL) + (((qpcTicks % qpcFreq) * 1000000000ULL) / qpcFreq);
}

template <typename T>
void U64ToAsio64(uint64_t v, T* out) {
    out->hi = static_cast<unsigned long>(v >> 32);
    out->lo = static_cast<unsigned long>(v & 0xFFFFFFFFULL);
}

HRESULT RegWriteString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, const wchar_t* data) {
    HKEY hKey = nullptr;
    LONG rc = RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr);
    if (rc != ERROR_SUCCESS) return HRESULT_FROM_WIN32(rc);
    DWORD bytes = static_cast<DWORD>((std::wcslen(data) + 1u) * sizeof(wchar_t));
    rc = RegSetValueExW(hKey, valueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(data), bytes);
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS) ? S_OK : HRESULT_FROM_WIN32(rc);
}

HRESULT RegDeleteSubtreeSafe(HKEY root, const wchar_t* subKey) {
    LONG rc = RegDeleteTreeW(root, subKey);
    return (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND) ? S_OK : HRESULT_FROM_WIN32(rc);
}
bool ContainsCaseInsensitive(const wchar_t* hay, const wchar_t* needle) {
    if (!hay || !needle) return false;
    size_t nLen = std::wcslen(needle);
    if (nLen == 0) return true;
    for (const wchar_t* p = hay; *p != L'\0'; ++p) {
        if (_wcsnicmp(p, needle, nLen) == 0) return true;
    }
    return false;
}

bool IsDsOrcaEndpoint(IMMDevice* pDev) {
    if (!pDev) return false;

    LPWSTR endpointId = nullptr;
    if (FAILED(pDev->GetId(&endpointId)) || !endpointId) return false;

    // The IMMDevice ID is a device-interface path, not a device instance ID.
    // Open it as an interface and let SetupAPI return the associated devnode.
    bool matches = false;
    HDEVINFO devices = SetupDiGetClassDevsW(
        nullptr, nullptr, nullptr,
        DIGCF_ALLCLASSES | DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);

    if (devices != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA interfaceData{};
        interfaceData.cbSize = sizeof(interfaceData);

        if (SetupDiOpenDeviceInterfaceW(devices, endpointId, 0, &interfaceData)) {
            DWORD requiredSize = 0;
            SP_DEVINFO_DATA deviceInfo{};
            deviceInfo.cbSize = sizeof(deviceInfo);

            SetupDiGetDeviceInterfaceDetailW(
                devices, &interfaceData, nullptr, 0, &requiredSize, nullptr);

            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && requiredSize > 0) {
                std::vector<BYTE> detailBuffer(requiredSize);
                auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detailBuffer.data());
                detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                deviceInfo.cbSize = sizeof(deviceInfo);

                if (SetupDiGetDeviceInterfaceDetailW(
                        devices, &interfaceData, detail, requiredSize, nullptr, &deviceInfo)) {
                    wchar_t currentId[512] = {};
                    if (SetupDiGetDeviceInstanceIdW(
                            devices, &deviceInfo, currentId,
                            static_cast<DWORD>(_countof(currentId)), nullptr)) {
                        // Walk up the devnode tree: the USB VID/PID may be an
                        // ancestor rather than the endpoint's immediate parent.
                        for (unsigned depth = 0; depth < 8 && currentId[0] != L'\\0'; ++depth) {
                            if (ContainsCaseInsensitive(currentId, L"VID_320C") &&
                                ContainsCaseInsensitive(currentId, L"PID_1B0A")) {
                                matches = true;
                                break;
                            }

                            SP_DEVINFO_DATA currentInfo{};
                            currentInfo.cbSize = sizeof(currentInfo);
                            if (!SetupDiOpenDeviceInfoW(devices, currentId, nullptr, 0, &currentInfo))
                                break;

                            wchar_t parentId[512] = {};
                            DEVPROPTYPE propertyType = 0;
                            DWORD requiredParentSize = 0;
                            if (!SetupDiGetDevicePropertyW(
                                    devices, &currentInfo, &DEVPKEY_Device_Parent, &propertyType,
                                    reinterpret_cast<PBYTE>(parentId), sizeof(parentId),
                                    &requiredParentSize, 0) ||
                                propertyType != DEVPROP_TYPE_STRING || parentId[0] == L'\\0')
                                break;

                            wcsncpy_s(currentId, _countof(currentId), parentId, _TRUNCATE);
                        }
                    }
                }
            }
        }
        SetupDiDestroyDeviceInfoList(devices);
    }

    CoTaskMemFree(endpointId);
    return matches;
}

IMMDevice* FindDsOrcaDevice(IMMDeviceEnumerator* pEnum, EDataFlow flow) {
    IMMDeviceCollection* pCol = nullptr;
    if (FAILED(pEnum->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &pCol)) || !pCol) return nullptr;

    UINT count = 0;
    pCol->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        IMMDevice* pDev = nullptr;
        if (FAILED(pCol->Item(i, &pDev)) || !pDev) continue;

        if (IsDsOrcaEndpoint(pDev)) {
            pCol->Release();
            return pDev;
        }
        pDev->Release();
    }

    pCol->Release();
    return nullptr;
}

void BuildWaveFormat(WAVEFORMATEXTENSIBLE* wf, uint32_t sampleRate, uint16_t bitsPerSample) {
    std::memset(wf, 0, sizeof(*wf));
    wf->Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf->Format.nChannels = 2;
    wf->Format.nSamplesPerSec = sampleRate;
    wf->Format.wBitsPerSample = bitsPerSample;
    wf->Format.nBlockAlign = static_cast<WORD>(2 * (bitsPerSample / 8));
    wf->Format.nAvgBytesPerSec = sampleRate * wf->Format.nBlockAlign;
    wf->Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf->Samples.wValidBitsPerSample = bitsPerSample;
    wf->dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    wf->SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
}
class CDsOrcaMk2Asio final : public IASIO {
public:
    CDsOrcaMk2Asio()
        : m_refCount(1), m_sysHandle(nullptr), m_initialized(false), m_buffersCreated(false), m_running(false)
        , m_useTimeInfo(true), m_stopRequested(false), m_currentSampleRate(48000.0)
        , m_preferredBufferSamples(DSORCA_DEFAULT_BUFFER_SAMPLES), m_bufferSamples(DSORCA_DEFAULT_BUFFER_SAMPLES)
        , m_qpcFreq(10000000ULL), m_samplePos(0ULL), m_xrunCount(0u), m_pRenderDev(nullptr), m_pCaptureDev(nullptr)
        , m_pRenderClient(nullptr), m_pCaptureClient(nullptr), m_pRenderService(nullptr), m_pCaptureService(nullptr)
        , m_bitsPerSample(16), m_hasCapture(false), m_callbacks{}, m_audioEvent(nullptr), m_stopEvent(nullptr)
        , m_workerThread(nullptr), m_workerThreadId(0), m_inChannelActive{}, m_outChannelActive{}, m_errorMessage{} {
        InitializeCriticalSection(&m_cs);
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) m_qpcFreq = static_cast<uint64_t>(freq.QuadPart);
        InterlockedIncrement(&g_cDllRef);
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        *ppvObject = nullptr;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, CLSID_DsOrcaMk2Asio)) {
            *ppvObject = static_cast<IASIO*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_refCount)); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&m_refCount);
        if (r == 0) { delete this; return 0; }
        return static_cast<ULONG>(r);
    }

    ASIOBool init(void* sysHandle) override {
        EnterCriticalSection(&m_cs);
        m_sysHandle = reinterpret_cast<HWND>(sysHandle);
        if (m_initialized.load(std::memory_order_acquire)) { LeaveCriticalSection(&m_cs); return ASIOTrue; }
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IMMDeviceEnumerator* pEnum = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&pEnum))) || !pEnum) {
            SetError("Failed to create MMDeviceEnumerator.");
            LeaveCriticalSection(&m_cs);
            return ASIOFalse;
        }
        m_pRenderDev = FindDsOrcaDevice(pEnum, eRender);
        m_pCaptureDev = FindDsOrcaDevice(pEnum, eCapture);
        pEnum->Release();
        if (!m_pRenderDev) {
            SetError("DS-ORCA MK2 USB Audio device not found.");
            LeaveCriticalSection(&m_cs);
            return ASIOFalse;
        }
        m_preferredBufferSamples = DsOrcaLoadBufferSamplesFromRegistry();
        m_currentSampleRate = 48000.0;
        m_initialized.store(true, std::memory_order_release);
        SetError("");
        LeaveCriticalSection(&m_cs);
        return ASIOTrue;
    }

    void getDriverName(char* name) override { CopyBoundedAscii(name, 32, kDriverName); }
    long getDriverVersion() override { return kDriverVersion; }
    void getErrorMessage(char* string) override {
        EnterCriticalSection(&m_cs);
        CopyBoundedAscii(string, 124, m_errorMessage);
        LeaveCriticalSection(&m_cs);
    }
    ASIOError start() override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire)) { LeaveCriticalSection(&m_cs); return ASE_NotPresent; }
        if (!m_buffersCreated.load(std::memory_order_acquire) || !m_pRenderClient) { LeaveCriticalSection(&m_cs); return ASE_InvalidMode; }
        if (m_running.load(std::memory_order_acquire)) { LeaveCriticalSection(&m_cs); return ASE_OK; }

        UINT32 numFrames = 0;
        if (SUCCEEDED(m_pRenderClient->GetBufferSize(&numFrames)) && m_pRenderService) {
            BYTE* pData = nullptr;
            if (SUCCEEDED(m_pRenderService->GetBuffer(numFrames, &pData)) && pData) {
                std::memset(pData, 0, numFrames * 2 * (m_bitsPerSample / 8));
                m_pRenderService->ReleaseBuffer(numFrames, 0);
            }
        }
        ResetEvent(m_stopEvent);
        ResetEvent(m_audioEvent);
        m_stopRequested.store(false, std::memory_order_release);
        m_samplePos.store(0ULL, std::memory_order_release);

        if (m_hasCapture && m_pCaptureClient) m_pCaptureClient->Start();
        if (FAILED(m_pRenderClient->Start())) {
            if (m_hasCapture && m_pCaptureClient) m_pCaptureClient->Stop();
            SetError("Failed to start WASAPI Exclusive stream on DS-ORCA MK2.");
            LeaveCriticalSection(&m_cs);
            return ASE_HWMalfunction;
        }
        DWORD tid = 0;
        m_workerThread = CreateThread(nullptr, 0, WorkerThreadProc, this, 0, &tid);
        if (!m_workerThread) {
            m_pRenderClient->Stop();
            if (m_hasCapture && m_pCaptureClient) m_pCaptureClient->Stop();
            LeaveCriticalSection(&m_cs);
            return ASE_HWMalfunction;
        }
        m_workerThreadId = tid;
        m_running.store(true, std::memory_order_release);
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError stop() override {
        HANDLE threadToJoin = nullptr;
        DWORD threadId = 0;
        EnterCriticalSection(&m_cs);
        if (m_running.load(std::memory_order_acquire) || m_workerThread != nullptr) {
            m_stopRequested.store(true, std::memory_order_release);
            if (m_stopEvent) SetEvent(m_stopEvent);
            threadToJoin = m_workerThread;
            threadId = m_workerThreadId;
            m_workerThread = nullptr;
            m_workerThreadId = 0;
            m_running.store(false, std::memory_order_release);
        }
        LeaveCriticalSection(&m_cs);
        if (threadToJoin) {
            if (GetCurrentThreadId() != threadId) WaitForSingleObject(threadToJoin, 3000);
            CloseHandle(threadToJoin);
        }
        EnterCriticalSection(&m_cs);
        if (m_pRenderClient) m_pRenderClient->Stop();
        if (m_pCaptureClient) m_pCaptureClient->Stop();
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }
    ASIOError getChannels(long* inCh, long* outCh) override {
        if (!m_initialized.load(std::memory_order_acquire)) return ASE_NotPresent;
        if (!inCh || !outCh) return ASE_InvalidParameter;
        *inCh = 2; *outCh = 2;
        return ASE_OK;
    }

    ASIOError getLatencies(long* inLat, long* outLat) override {
        if (!m_initialized.load(std::memory_order_acquire)) return ASE_NotPresent;
        if (!inLat || !outLat) return ASE_InvalidParameter;
        uint32_t buf = m_buffersCreated.load(std::memory_order_acquire) ? m_bufferSamples : DsOrcaLoadBufferSamplesFromRegistry();
        *inLat = static_cast<long>(buf); *outLat = static_cast<long>(buf);
        return ASE_OK;
    }

    ASIOError getBufferSize(long* minS, long* maxS, long* prefS, long* gran) override {
        if (!m_initialized.load(std::memory_order_acquire)) return ASE_NotPresent;
        if (!minS || !maxS || !prefS || !gran) return ASE_InvalidParameter;
        m_preferredBufferSamples = DsOrcaLoadBufferSamplesFromRegistry();
        *minS = static_cast<long>(DSORCA_MIN_BUFFER_SAMPLES);
        *maxS = static_cast<long>(DSORCA_MAX_BUFFER_SAMPLES);
        *prefS = static_cast<long>(m_preferredBufferSamples);
        *gran = 0;
        return ASE_OK;
    }

    ASIOError canSampleRate(ASIOSampleRate rate) override {
        if (!m_initialized.load(std::memory_order_acquire)) return ASE_NotPresent;
        for (uint32_t r : kSupportedRates) if (std::fabs(rate - static_cast<double>(r)) < 0.5) return ASE_OK;
        return ASE_NoClock;
    }

    ASIOError getSampleRate(ASIOSampleRate* rate) override {
        if (!m_initialized.load(std::memory_order_acquire)) return ASE_NotPresent;
        if (!rate) return ASE_InvalidParameter;
        *rate = m_currentSampleRate;
        return ASE_OK;
    }

    ASIOError setSampleRate(ASIOSampleRate rate) override {
        if (canSampleRate(rate) != ASE_OK) return ASE_NoClock;
        EnterCriticalSection(&m_cs);
        if (m_running.load(std::memory_order_acquire)) {
            bool same = (std::fabs(rate - m_currentSampleRate) < 0.5);
            LeaveCriticalSection(&m_cs);
            return same ? ASE_OK : ASE_InvalidMode;
        }
        m_currentSampleRate = rate;
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError getClockSources(ASIOClockSource* clocks, long* numSources) override {
        if (!m_initialized.load(std::memory_order_acquire)) return ASE_NotPresent;
        if (!clocks || !numSources || *numSources <= 0) return ASE_InvalidParameter;
        clocks[0] = ASIOClockSource{};
        clocks[0].associatedChannel = -1; clocks[0].associatedGroup = -1; clocks[0].isCurrentSource = ASIOTrue;
        CopyBoundedAscii(clocks[0].name, sizeof(clocks[0].name), "Internal (MK2)");
        *numSources = 1;
        return ASE_OK;
    }

    ASIOError setClockSource(long ref) override { return (ref == 0) ? ASE_OK : ASE_InvalidParameter; }
    ASIOError getSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) override {
        if (!m_initialized.load(std::memory_order_acquire)) return ASE_NotPresent;
        if (!sPos || !tStamp) return ASE_InvalidParameter;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        U64ToAsio64(m_samplePos.load(std::memory_order_acquire), sPos);
        U64ToAsio64(QpcToNanoseconds(static_cast<uint64_t>(now.QuadPart), m_qpcFreq), tStamp);
        return ASE_OK;
    }

    ASIOError getChannelInfo(ASIOChannelInfo* info) override {
        if (!m_initialized.load(std::memory_order_acquire)) return ASE_NotPresent;
        if (!info || info->channel < 0 || info->channel >= 2) return ASE_InvalidParameter;
        bool bufCreated = m_buffersCreated.load(std::memory_order_acquire);
        if (info->isInput != ASIOFalse) {
            info->isActive = (bufCreated && m_inChannelActive[info->channel]) ? ASIOTrue : ASIOFalse;
            std::snprintf(info->name, sizeof(info->name), "MK2 Input %ld", info->channel + 1L);
        } else {
            info->isActive = (bufCreated && m_outChannelActive[info->channel]) ? ASIOTrue : ASIOFalse;
            std::snprintf(info->name, sizeof(info->name), "MK2 Output %ld", info->channel + 1L);
        }
        info->channelGroup = 0; info->type = ASIOSTInt32LSB;
        return ASE_OK;
    }

    ASIOError createBuffers(ASIOBufferInfo* bufferInfos, long numChannels, long bufferSize, ASIOCallbacks* callbacks) override {
        // disposeBuffers() acquires m_cs internally, so it must run before this
        // method takes the lock. Calling it while holding m_cs deadlocks.
        if (m_buffersCreated.load(std::memory_order_acquire)) disposeBuffers();
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) || !m_pRenderDev) { LeaveCriticalSection(&m_cs); return ASE_NotPresent; }
        if (m_running.load(std::memory_order_acquire)) { LeaveCriticalSection(&m_cs); return ASE_InvalidMode; }
        if (!bufferInfos || !callbacks || numChannels <= 0 || numChannels > 4 || !DsOrcaIsValidBufferSamples(static_cast<uint32_t>(bufferSize))) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }

        uint32_t rate = static_cast<uint32_t>(m_currentSampleRate + 0.5);
        REFERENCE_TIME hnsPeriod = static_cast<REFERENCE_TIME>((static_cast<double>(bufferSize) * 10000000.0) / static_cast<double>(rate) + 0.5);

        if (FAILED(m_pRenderDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&m_pRenderClient))) || !m_pRenderClient) {
            SetError("Failed to activate render IAudioClient.");
            LeaveCriticalSection(&m_cs);
            return ASE_HWMalfunction;
        }

        WAVEFORMATEXTENSIBLE wf{};
        m_bitsPerSample = 24;
        BuildWaveFormat(&wf, rate, 24);
        HRESULT hr = m_pRenderClient->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, hnsPeriod, hnsPeriod, &wf.Format, nullptr);
        if (FAILED(hr)) {
            m_bitsPerSample = 16;
            BuildWaveFormat(&wf, rate, 16);
            hr = m_pRenderClient->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, hnsPeriod, hnsPeriod, &wf.Format, nullptr);
        }
        if (FAILED(hr)) {
            ReleaseWasapiClientsLocked();
            SetError("DS-ORCA MK2 rejected WASAPI Exclusive mode (close other audio apps).");
            LeaveCriticalSection(&m_cs);
            return ASE_HWMalfunction;
        }
        UINT32 actualFrames = 0;
        m_pRenderClient->GetBufferSize(&actualFrames);
        if (actualFrames > 0) bufferSize = static_cast<long>(actualFrames);

        m_audioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        m_pRenderClient->SetEventHandle(m_audioEvent);
        m_pRenderClient->GetService(IID_PPV_ARGS(&m_pRenderService));

        m_hasCapture = false;
        if (m_pCaptureDev && SUCCEEDED(m_pCaptureDev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&m_pCaptureClient))) && m_pCaptureClient) {
            BuildWaveFormat(&wf, rate, m_bitsPerSample);
            if (SUCCEEDED(m_pCaptureClient->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, hnsPeriod, hnsPeriod, &wf.Format, nullptr))) {
                if (SUCCEEDED(m_pCaptureClient->GetService(IID_PPV_ARGS(&m_pCaptureService))) && m_pCaptureService) m_hasCapture = true;
            }
        }

        for (int b = 0; b < 4; ++b) {
            m_inBuf[b].assign(static_cast<size_t>(bufferSize), 0);
            m_outBuf[b].assign(static_cast<size_t>(bufferSize), 0);
        }
        m_inChannelActive[0] = m_inChannelActive[1] = false;
        m_outChannelActive[0] = m_outChannelActive[1] = false;

        for (long i = 0; i < numChannels; ++i) {
            long ch = bufferInfos[i].channelNum;
            if (ch < 0 || ch >= 2) continue;
            if (bufferInfos[i].isInput != ASIOFalse) {
                m_inChannelActive[ch] = true;
                bufferInfos[i].buffers[0] = m_inBuf[ch * 2].data();
                bufferInfos[i].buffers[1] = m_inBuf[ch * 2 + 1].data();
            } else {
                m_outChannelActive[ch] = true;
                bufferInfos[i].buffers[0] = m_outBuf[ch * 2].data();
                bufferInfos[i].buffers[1] = m_outBuf[ch * 2 + 1].data();
            }
        }

        m_callbacks = *callbacks;
        m_useTimeInfo = (m_callbacks.bufferSwitchTimeInfo != nullptr);
        m_bufferSamples = static_cast<uint32_t>(bufferSize);
        m_buffersCreated.store(true, std::memory_order_release);
        DsOrcaSaveBufferSizeWithoutNotify(m_bufferSamples);
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError disposeBuffers() override {
        stop();
        EnterCriticalSection(&m_cs);
        ReleaseWasapiClientsLocked();
        m_buffersCreated.store(false, std::memory_order_release);
        m_callbacks = ASIOCallbacks{};
        if (m_audioEvent) { CloseHandle(m_audioEvent); m_audioEvent = nullptr; }
        if (m_stopEvent) { CloseHandle(m_stopEvent); m_stopEvent = nullptr; }
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError controlPanel() override {
        DsOrcaControlPanelContext cpCtx{};
        HWND parent = nullptr;
        EnterCriticalSection(&m_cs);
        parent = m_sysHandle;
        cpCtx.userCtx = this;
        cpCtx.queryStatus = &CDsOrcaMk2Asio::PanelQueryStatusThunk;
        cpCtx.onApplied = &CDsOrcaMk2Asio::PanelAppliedThunk;
        cpCtx.initialized = m_initialized.load(std::memory_order_acquire);
        cpCtx.selectedBufferSamples = m_preferredBufferSamples;
        LeaveCriticalSection(&m_cs);
        DsOrcaShowControlPanel(g_hModule, parent, &cpCtx);
        return ASE_OK;
    }

    ASIOError future(long selector, void*) override {
        if (!m_initialized.load(std::memory_order_acquire)) return ASE_NotPresent;
        return (selector == kAsioCanTimeInfo || selector == kAsioCanReportOverload) ? ASE_SUCCESS : ASE_InvalidParameter;
    }

    ASIOError outputReady() override { return m_initialized.load(std::memory_order_acquire) ? ASE_OK : ASE_NotPresent; }
private:
    ~CDsOrcaMk2Asio() {
        disposeBuffers();
        EnterCriticalSection(&m_cs);
        if (m_pRenderDev) { m_pRenderDev->Release(); m_pRenderDev = nullptr; }
        if (m_pCaptureDev) { m_pCaptureDev->Release(); m_pCaptureDev = nullptr; }
        LeaveCriticalSection(&m_cs);
        DeleteCriticalSection(&m_cs);
        InterlockedDecrement(&g_cDllRef);
    }

    void SetError(const char* msg) { CopyBoundedAscii(m_errorMessage, sizeof(m_errorMessage), msg); }

    void ReleaseWasapiClientsLocked() {
        if (m_pRenderService) { m_pRenderService->Release(); m_pRenderService = nullptr; }
        if (m_pCaptureService) { m_pCaptureService->Release(); m_pCaptureService = nullptr; }
        if (m_pRenderClient) { m_pRenderClient->Release(); m_pRenderClient = nullptr; }
        if (m_pCaptureClient) { m_pCaptureClient->Release(); m_pCaptureClient = nullptr; }
        m_hasCapture = false;
    }

    static void PanelQueryStatusThunk(void* userCtx, DsOrcaPanelStatus* outStatus) {
        auto* self = reinterpret_cast<CDsOrcaMk2Asio*>(userCtx);
        if (!self || !outStatus) return;
        *outStatus = DsOrcaPanelStatus{};
        outStatus->connected = self->m_initialized.load(std::memory_order_acquire);
        outStatus->streaming = self->m_running.load(std::memory_order_acquire);
        outStatus->sampleRate = static_cast<uint32_t>(self->m_currentSampleRate + 0.5);
        outStatus->xrunCount = self->m_xrunCount.load(std::memory_order_acquire);
    }

    static void PanelAppliedThunk(void* userCtx, uint32_t newBufferSamples) {
        auto* self = reinterpret_cast<CDsOrcaMk2Asio*>(userCtx);
        if (!self) return;
        self->m_preferredBufferSamples = newBufferSamples;
        if (self->m_callbacks.asioMessage && self->m_callbacks.asioMessage(kAsioSelectorSupported, kAsioResetRequest, nullptr, nullptr) == 1L) {
            self->m_callbacks.asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
        }
    }

    static DWORD WINAPI WorkerThreadProc(LPVOID param) { return reinterpret_cast<CDsOrcaMk2Asio*>(param)->WorkerLoop(); }

    DWORD WorkerLoop() {
        DWORD taskIdx = 0;
        HANDLE hAvrt = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);
        if (hAvrt) AvSetMmThreadPriority(hAvrt, AVRT_PRIORITY_CRITICAL);
        else SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

        HANDLE waitHandles[2] = { m_stopEvent, m_audioEvent };
        long halfIdx = 0;
        const uint32_t frames = m_bufferSamples;

        while (!m_stopRequested.load(std::memory_order_acquire)) {
            DWORD rc = WaitForMultipleObjects(2, waitHandles, FALSE, 1000);
            if (rc == WAIT_OBJECT_0 || m_stopRequested.load(std::memory_order_acquire)) break;
            if (rc != WAIT_OBJECT_0 + 1) continue;

            int32_t* inL = m_inBuf[halfIdx].data();
            int32_t* inR = m_inBuf[2 + halfIdx].data();
            std::memset(inL, 0, frames * sizeof(int32_t));
            std::memset(inR, 0, frames * sizeof(int32_t));

            if (m_hasCapture && m_pCaptureService) {
                UINT32 pktFrames = 0;
                if (SUCCEEDED(m_pCaptureService->GetNextPacketSize(&pktFrames)) && pktFrames > 0) {
                    BYTE* pCapData = nullptr;
                    UINT32 numCap = 0;
                    DWORD flags = 0;
                    if (SUCCEEDED(m_pCaptureService->GetBuffer(&pCapData, &numCap, &flags, nullptr, nullptr)) && pCapData) {
                        UINT32 n = (numCap < frames) ? numCap : frames;
                        if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT)) {
                            if (m_bitsPerSample == 24) {
                                const uint8_t* src = pCapData;
                                for (UINT32 i = 0; i < n; ++i) {
                                    inL[i] = (static_cast<int32_t>(src[0]) << 8) | (static_cast<int32_t>(src[1]) << 16) | (static_cast<int32_t>(static_cast<int8_t>(src[2])) << 24);
                                    inR[i] = (static_cast<int32_t>(src[3]) << 8) | (static_cast<int32_t>(src[4]) << 16) | (static_cast<int32_t>(static_cast<int8_t>(src[5])) << 24);
                                    src += 6;
                                }
                            } else {
                                const int16_t* src = reinterpret_cast<const int16_t*>(pCapData);
                                for (UINT32 i = 0; i < n; ++i) {
                                    inL[i] = static_cast<int32_t>(src[i * 2]) << 16;
                                    inR[i] = static_cast<int32_t>(src[i * 2 + 1]) << 16;
                                }
                            }
                        }
                        m_pCaptureService->ReleaseBuffer(numCap);
                    }
                }
            }
            uint64_t pos = m_samplePos.fetch_add(frames, std::memory_order_acq_rel);
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            uint64_t sysNs = QpcToNanoseconds(static_cast<uint64_t>(now.QuadPart), m_qpcFreq);

            if (m_useTimeInfo && m_callbacks.bufferSwitchTimeInfo) {
                ASIOTime asioTime{};
                asioTime.timeInfo.speed = 1.0;
                asioTime.timeInfo.sampleRate = m_currentSampleRate;
                U64ToAsio64(sysNs, &asioTime.timeInfo.systemTime);
                U64ToAsio64(pos, &asioTime.timeInfo.samplePosition);
                asioTime.timeInfo.flags = kSystemTimeValid | kSamplePositionValid | kSampleRateValid | kSpeedValid;
                asioTime.timeCode.speed = 1.0;
                m_callbacks.bufferSwitchTimeInfo(&asioTime, halfIdx, ASIOTrue);
            } else if (m_callbacks.bufferSwitch) {
                m_callbacks.bufferSwitch(halfIdx, ASIOTrue);
            }

            if (m_pRenderService) {
                BYTE* pOutData = nullptr;
                if (SUCCEEDED(m_pRenderService->GetBuffer(frames, &pOutData)) && pOutData) {
                    const int32_t* outL = m_outBuf[halfIdx].data();
                    const int32_t* outR = m_outBuf[2 + halfIdx].data();
                    if (m_bitsPerSample == 24) {
                        uint8_t* dst = pOutData;
                        for (uint32_t i = 0; i < frames; ++i) {
                            uint32_t ul = static_cast<uint32_t>(outL[i]), ur = static_cast<uint32_t>(outR[i]);
                            dst[0] = static_cast<uint8_t>((ul >> 8) & 0xFFu); dst[1] = static_cast<uint8_t>((ul >> 16) & 0xFFu); dst[2] = static_cast<uint8_t>((ul >> 24) & 0xFFu);
                            dst[3] = static_cast<uint8_t>((ur >> 8) & 0xFFu); dst[4] = static_cast<uint8_t>((ur >> 16) & 0xFFu); dst[5] = static_cast<uint8_t>((ur >> 24) & 0xFFu);
                            dst += 6;
                        }
                    } else {
                        int16_t* dst = reinterpret_cast<int16_t*>(pOutData);
                        for (uint32_t i = 0; i < frames; ++i) {
                            dst[i * 2] = static_cast<int16_t>(outL[i] >> 16);
                            dst[i * 2 + 1] = static_cast<int16_t>(outR[i] >> 16);
                        }
                    }
                    m_pRenderService->ReleaseBuffer(frames, 0);
                } else {
                    m_xrunCount.fetch_add(1u, std::memory_order_relaxed);
                }
            }
            halfIdx ^= 1L;
        }
        if (hAvrt) AvRevertMmThreadCharacteristics(hAvrt);
        return 0;
    }

    volatile LONG m_refCount;
    CRITICAL_SECTION m_cs;
    HWND m_sysHandle;
    std::atomic<bool> m_initialized, m_buffersCreated, m_running, m_stopRequested;
    bool m_useTimeInfo, m_hasCapture;
    ASIOSampleRate m_currentSampleRate;
    uint32_t m_preferredBufferSamples, m_bufferSamples;
    uint64_t m_qpcFreq;
    std::atomic<uint64_t> m_samplePos;
    std::atomic<uint32_t> m_xrunCount;
    IMMDevice *m_pRenderDev, *m_pCaptureDev;
    IAudioClient *m_pRenderClient, *m_pCaptureClient;
    IAudioRenderClient* m_pRenderService;
    IAudioCaptureClient* m_pCaptureService;
    uint16_t m_bitsPerSample;
    ASIOCallbacks m_callbacks;
    HANDLE m_audioEvent, m_stopEvent, m_workerThread;
    DWORD m_workerThreadId;
    std::vector<int32_t> m_inBuf[4], m_outBuf[4];
    bool m_inChannelActive[2], m_outChannelActive[2];
    char m_errorMessage[124];
};


} // namespace

class CDsOrcaClassFactory final : public IClassFactory {
public:
    CDsOrcaClassFactory() : m_refs(1) { InterlockedIncrement(&g_cDllRef); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IClassFactory)) {
            *out = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&m_refs));
    }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG refs = InterlockedDecrement(&m_refs);
        if (refs == 0) { delete this; return 0; }
        return static_cast<ULONG>(refs);
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** out) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        if (!out) return E_POINTER;
        *out = nullptr;
        auto* instance = new (std::nothrow) CDsOrcaMk2Asio();
        if (!instance) return E_OUTOFMEMORY;
        HRESULT hr = instance->QueryInterface(riid, out);
        instance->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) InterlockedIncrement(&g_cDllRef);
        else InterlockedDecrement(&g_cDllRef);
        return S_OK;
    }
private:
    ~CDsOrcaClassFactory() { InterlockedDecrement(&g_cDllRef); }
    volatile LONG m_refs;
};

extern "C" BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

STDAPI DllGetClassObject(
    REFCLSID clsid, REFIID riid, LPVOID* out) {
    if (!IsEqualGUID(clsid, CLSID_DsOrcaMk2Asio)) return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) CDsOrcaClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, out);
    factory->Release();
    return hr;
}

STDAPI DllCanUnloadNow(void) {
    return (InterlockedCompareExchange(&g_cDllRef, 0, 0) == 0) ? S_OK : S_FALSE;
}

extern "C" __declspec(dllexport) HRESULT STDMETHODCALLTYPE DllRegisterServer() {
    wchar_t modulePath[MAX_PATH] = {};
    DWORD chars = GetModuleFileNameW(g_hModule, modulePath, MAX_PATH);
    if (chars == 0 || chars >= MAX_PATH) return HRESULT_FROM_WIN32(GetLastError());

    HRESULT hr = RegWriteString(HKEY_LOCAL_MACHINE, kClsidRegKey, nullptr, L"DS-ORCA MK2 ASIO");
    if (SUCCEEDED(hr)) hr = RegWriteString(HKEY_LOCAL_MACHINE, kInprocRegKey, nullptr, modulePath);
    if (SUCCEEDED(hr)) hr = RegWriteString(HKEY_LOCAL_MACHINE, kInprocRegKey, L"ThreadingModel", L"Apartment");
    if (SUCCEEDED(hr)) hr = RegWriteString(HKEY_LOCAL_MACHINE, kAsioRegKey, nullptr, L"DS-ORCA MK2 ASIO");
    if (SUCCEEDED(hr)) hr = RegWriteString(HKEY_LOCAL_MACHINE, kAsioRegKey, L"CLSID", kClsidString);
    if (FAILED(hr)) {
        RegDeleteSubtreeSafe(HKEY_LOCAL_MACHINE, kClsidRegKey);
        RegDeleteSubtreeSafe(HKEY_LOCAL_MACHINE, kAsioRegKey);
    }
    return hr;
}

extern "C" __declspec(dllexport) HRESULT STDMETHODCALLTYPE DllUnregisterServer() {
    HRESULT clsidHr = RegDeleteSubtreeSafe(HKEY_LOCAL_MACHINE, kClsidRegKey);
    HRESULT asioHr = RegDeleteSubtreeSafe(HKEY_LOCAL_MACHINE, kAsioRegKey);
    return FAILED(clsidHr) ? clsidHr : asioHr;
}
