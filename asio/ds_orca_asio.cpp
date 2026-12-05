#include <initguid.h>
#include "shared/dsorca_ioctl.h"
#include "shared/dsorca_panel_ipc.h"
#include "asio/iasio_clean.h"
#include "asio/control_panel.h"

#include <avrt.h>
#include <objbase.h>
#include <setupapi.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <new>
#include <vector>

namespace {

// {4D9C2E81-5B74-4A12-9F3C-8E2D1A60B472}
constexpr GUID CLSID_DsOrcaAsio = {
    0x4D9C2E81u, 0x5B74u, 0x4A12u,
    { 0x9Fu, 0x3Cu, 0x8Eu, 0x2Du, 0x1Au, 0x60u, 0xB4u, 0x72u }
};

constexpr wchar_t kClsidString[] = L"{4D9C2E81-5B74-4A12-9F3C-8E2D1A60B472}";
constexpr wchar_t kAsioRegKey[] = L"SOFTWARE\\ASIO\\DS-ORCA MK3";
constexpr wchar_t kClsidRegKey[] = L"SOFTWARE\\Classes\\CLSID\\{4D9C2E81-5B74-4A12-9F3C-8E2D1A60B472}";
constexpr wchar_t kInprocRegKey[] = L"SOFTWARE\\Classes\\CLSID\\{4D9C2E81-5B74-4A12-9F3C-8E2D1A60B472}\\InprocServer32";
constexpr char kDriverName[] = "DS-ORCA MK3";
constexpr long kDriverVersion = 1L;

HMODULE g_hModule = nullptr;
volatile LONG g_cDllRef = 0;

void CopyBoundedAscii(char* dst, size_t dstCap, const char* src) {
    if (!dst || dstCap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    for (; i + 1 < dstCap && src[i] != '\0'; ++i) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

uint64_t QpcToNanoseconds(uint64_t qpcTicks, uint64_t qpcFreq) {
    if (qpcFreq == 0ULL) {
        return 0ULL;
    }
    const uint64_t sec = qpcTicks / qpcFreq;
    const uint64_t rem = qpcTicks % qpcFreq;
    return (sec * 1000000000ULL) + ((rem * 1000000000ULL) / qpcFreq);
}

template <typename T>
void U64ToAsio64(uint64_t v, T* out) {
    out->hi = static_cast<unsigned long>(v >> 32);
    out->lo = static_cast<unsigned long>(v & 0xFFFFFFFFULL);
}

uint64_t ReadVolatileU64TearFree(const volatile uint64_t* ptr) {
    for (int attempt = 0; attempt < 32; ++attempt) {
        uint64_t a = *ptr;
        MemoryBarrier();
        uint64_t b = *ptr;
        if (a == b) {
            return a;
        }
    }
    return *ptr;
}

bool IsDisconnectError(DWORD winErr) {
    switch (winErr) {
    case ERROR_DEVICE_REMOVED:
    case ERROR_NOT_READY:
    case ERROR_GEN_FAILURE:
    case ERROR_FILE_NOT_FOUND:
    case ERROR_BAD_COMMAND:
    case ERROR_OPERATION_ABORTED:
    case ERROR_INVALID_HANDLE:
        return true;
    default:
        return false;
    }
}

HRESULT RegWriteString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, const wchar_t* data) {
    HKEY hKey = nullptr;
    LONG rc = RegCreateKeyExW(root, subKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr);
    if (rc != ERROR_SUCCESS) {
        return HRESULT_FROM_WIN32(rc);
    }
    DWORD bytes = static_cast<DWORD>((std::wcslen(data) + 1u) * sizeof(wchar_t));
    rc = RegSetValueExW(hKey, valueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(data), bytes);
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS) ? S_OK : HRESULT_FROM_WIN32(rc);
}

HRESULT RegDeleteSubtreeSafe(HKEY root, const wchar_t* subKey) {
    LONG rc = RegDeleteTreeW(root, subKey);
    if (rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND) {
        return S_OK;
    }
    return HRESULT_FROM_WIN32(rc);
}

class CDsOrcaAsio final : public IASIO {
public:
    CDsOrcaAsio()
        : m_refCount(1)
        , m_hDevice(INVALID_HANDLE_VALUE)
        , m_activeIoRefs(0)
        , m_sysHandle(nullptr)
        , m_initialized(false)
        , m_buffersCreated(false)
        , m_running(false)
        , m_useTimeInfo(true)
        , m_deviceLost(false)
        , m_stopRequested(false)
        , m_currentSampleRate(48000.0)
        , m_preferredBufferSamples(DSORCA_DEFAULT_BUFFER_SAMPLES)
        , m_bufferSamples(DSORCA_DEFAULT_BUFFER_SAMPLES)
        , m_qpcFreq(10000000ULL)
        , m_caps{}
        , m_callbacks{}
        , m_switchEvent(nullptr)
        , m_stopEvent(nullptr)
        , m_workerThread(nullptr)
        , m_workerThreadId(0)
        , m_sharedHdr(nullptr)
        , m_inChannelActive{}
        , m_outChannelActive{}
        , m_errorMessage{} {
        InitializeCriticalSection(&m_cs);
        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
            m_qpcFreq = static_cast<uint64_t>(freq.QuadPart);
        }
        InterlockedIncrement(&g_cDllRef);
    }

    CDsOrcaAsio(const CDsOrcaAsio&) = delete;
    CDsOrcaAsio& operator=(const CDsOrcaAsio&) = delete;

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) {
            return E_POINTER;
        }
        *ppvObject = nullptr;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, CLSID_DsOrcaAsio)) {
            *ppvObject = static_cast<IASIO*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        LONG remaining = InterlockedDecrement(&m_refCount);
        if (remaining == 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(remaining);
    }

    // IASIO
    ASIOBool init(void* sysHandle) override {
        EnterCriticalSection(&m_cs);
        m_sysHandle = reinterpret_cast<HWND>(sysHandle);

        if (m_initialized.load(std::memory_order_acquire) &&
            m_hDevice.load(std::memory_order_acquire) != INVALID_HANDLE_VALUE) {
            DSORCA_STATUS st{};
            if (QueryStatusLocked(&st) && st.connected != 0u) {
                LeaveCriticalSection(&m_cs);
                return ASIOTrue;
            }
            TeardownConnectionLocked();
        }

        HANDLE opened = OpenFirstMatchingDevice();
        if (opened == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASIOFalse;
        }
        m_hDevice.store(opened, std::memory_order_release);

        if (!QueryCapsLocked(&m_caps)) {
            SetError("Failed to query DS-ORCA MK3 ASIO capabilities.");
            CloseHandle(m_hDevice.exchange(INVALID_HANDLE_VALUE, std::memory_order_acq_rel));
            LeaveCriticalSection(&m_cs);
            return ASIOFalse;
        }

        if (m_caps.input_channels < DSORCA_NUM_IN_CHANNELS ||
            m_caps.output_channels < DSORCA_NUM_OUT_CHANNELS ||
            m_caps.num_sample_rates == 0u) {
            SetError("Invalid DS-ORCA MK3 capabilities reported by driver.");
            CloseHandle(m_hDevice.exchange(INVALID_HANDLE_VALUE, std::memory_order_acq_rel));
            LeaveCriticalSection(&m_cs);
            return ASIOFalse;
        }

        DSORCA_STATUS st{};
        if (!QueryStatusLocked(&st) || st.connected == 0u) {
            SetError("DS-ORCA MK3 device is not connected.");
            CloseHandle(m_hDevice.exchange(INVALID_HANDLE_VALUE, std::memory_order_acq_rel));
            LeaveCriticalSection(&m_cs);
            return ASIOFalse;
        }

        m_preferredBufferSamples = DsOrcaLoadBufferSamplesFromRegistry();
        if (m_preferredBufferSamples < m_caps.min_buffer_samples ||
            m_preferredBufferSamples > m_caps.max_buffer_samples) {
            m_preferredBufferSamples = m_caps.preferred_buffer_samples;
        }

        m_currentSampleRate = (st.sample_rate > 0u)
            ? static_cast<double>(st.sample_rate)
            : static_cast<double>(m_caps.sample_rates[0]);

        m_deviceLost.store(false, std::memory_order_release);
        m_initialized.store(true, std::memory_order_release);

        // Report host DAW executable name & PID to the kernel driver
        {
            wchar_t modPath[MAX_PATH] = {};
            DWORD modLen = GetModuleFileNameW(nullptr, modPath, _countof(modPath));
            const wchar_t* baseName = modPath;
            if (modLen > 0) {
                for (DWORD i = modLen; i > 0; --i) {
                    if (modPath[i - 1] == L'\\' || modPath[i - 1] == L'/') {
                        baseName = &modPath[i];
                        break;
                    }
                }
            }
            DSORCA_ASIO_CLIENT_INFO_REQ clientInfo{};
            clientInfo.client_pid = GetCurrentProcessId();
            clientInfo.client_bits = (sizeof(void*) == 8) ? 64u : 32u;
            wcsncpy_s(clientInfo.client_name, _countof(clientInfo.client_name), baseName, _TRUNCATE);
            DWORD bytesRet = 0;
            DeviceIoControl(
                opened,
                IOCTL_DSORCA_SET_ASIO_CLIENT_INFO,
                &clientInfo,
                sizeof(clientInfo),
                nullptr,
                0,
                &bytesRet,
                nullptr);
        }

        // Sync saved Safe Mode flag to kernel driver
        {
            DSORCA_SAFE_MODE_REQ safeReq{};
            safeReq.safe_mode_enabled = DsOrcaLoadSafeModeFromRegistry() ? 1u : 0u;
            DWORD bytesRet = 0;
            DeviceIoControl(
                opened,
                IOCTL_DSORCA_SET_SAFE_MODE,
                &safeReq,
                sizeof(safeReq),
                nullptr,
                0,
                &bytesRet,
                nullptr);
        }

        m_configGeneration = DsOrcaLoadConfigGeneration();
        StartConfigWatcherLocked();

        SetError("");
        LeaveCriticalSection(&m_cs);
        return ASIOTrue;
    }

    void getDriverName(char* name) override {
        CopyBoundedAscii(name, 32, kDriverName);
    }

    long getDriverVersion() override {
        return kDriverVersion;
    }

    void getErrorMessage(char* string) override {
        EnterCriticalSection(&m_cs);
        CopyBoundedAscii(string, 124, m_errorMessage);
        LeaveCriticalSection(&m_cs);
    }

    ASIOError start() override {
        EnterCriticalSection(&m_cs);

        HANDLE hDev = m_hDevice.load(std::memory_order_acquire);
        if (!m_initialized.load(std::memory_order_acquire) ||
            hDev == INVALID_HANDLE_VALUE ||
            m_deviceLost.load(std::memory_order_acquire)) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (!m_buffersCreated.load(std::memory_order_acquire) ||
            !m_sharedHdr || !m_switchEvent || !m_stopEvent) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidMode;
        }
        if (m_running.load(std::memory_order_acquire)) {
            LeaveCriticalSection(&m_cs);
            return ASE_OK;
        }

        ResetEvent(m_stopEvent);
        ResetEvent(m_switchEvent);
        m_stopRequested.store(false, std::memory_order_release);
        m_deviceLost.store(false, std::memory_order_release);

        DWORD bytes = 0;
        BOOL ok = DeviceIoControl(
            hDev,
            IOCTL_DSORCA_START,
            nullptr,
            0,
            nullptr,
            0,
            &bytes,
            nullptr);
        if (!ok) {
            DWORD err = GetLastError();
            bool disconnected = IsDisconnectError(err);
            if (disconnected) {
                m_deviceLost.store(true, std::memory_order_release);
                SetError("DS-ORCA MK3 disconnected before start.");
            } else {
                SetError("Failed to start DS-ORCA MK3 ASIO stream.");
            }
            LeaveCriticalSection(&m_cs);
            return disconnected ? ASE_NotPresent : ASE_HWMalfunction;
        }

        DWORD tid = 0;
        HANDLE worker = CreateThread(nullptr, 0, WorkerThreadProc, this, 0, &tid);
        if (!worker) {
            DWORD stopBytes = 0;
            (void)DeviceIoControl(
                hDev,
                IOCTL_DSORCA_STOP,
                nullptr,
                0,
                nullptr,
                0,
                &stopBytes,
                nullptr);
            SetError("Failed to create ASIO real-time worker thread.");
            LeaveCriticalSection(&m_cs);
            return ASE_HWMalfunction;
        }

        m_workerThread = worker;
        m_workerThreadId = tid;
        m_running.store(true, std::memory_order_release);
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError stop() override {
        HANDLE threadToJoin = nullptr;
        DWORD threadId = 0;

        EnterCriticalSection(&m_cs);
        HANDLE hDev = m_hDevice.load(std::memory_order_acquire);
        if (!m_initialized.load(std::memory_order_acquire) || hDev == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }

        if (m_running.load(std::memory_order_acquire) || m_workerThread != nullptr) {
            DWORD bytes = 0;
            (void)DeviceIoControl(
                hDev,
                IOCTL_DSORCA_STOP,
                nullptr,
                0,
                nullptr,
                0,
                &bytes,
                nullptr);

            if (m_stopEvent) {
                m_stopRequested.store(true, std::memory_order_release);
                SetEvent(m_stopEvent);
            }
            threadToJoin = m_workerThread;
            threadId = m_workerThreadId;
            m_workerThread = nullptr;
            m_workerThreadId = 0;
            m_running.store(false, std::memory_order_release);
        }
        LeaveCriticalSection(&m_cs);

        if (threadToJoin) {
            if (GetCurrentThreadId() != threadId) {
                WaitForSingleObject(threadToJoin, 5000);
            }
            CloseHandle(threadToJoin);
        }
        return ASE_OK;
    }

    ASIOError getChannels(long* numInputChannels, long* numOutputChannels) override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (!numInputChannels || !numOutputChannels) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }
        *numInputChannels = static_cast<long>(m_caps.input_channels);
        *numOutputChannels = static_cast<long>(m_caps.output_channels);
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError getLatencies(long* inputLatency, long* outputLatency) override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE ||
            m_deviceLost.load(std::memory_order_acquire)) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (!inputLatency || !outputLatency) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }

        DSORCA_CAPS freshCaps{};
        if (!QueryCapsLocked(&freshCaps)) {
            DWORD err = GetLastError();
            if (IsDisconnectError(err)) {
                m_deviceLost.store(true, std::memory_order_release);
                LeaveCriticalSection(&m_cs);
                return ASE_NotPresent;
            }
        } else {
            m_caps = freshCaps;
        }

        uint32_t activeBuf = m_buffersCreated.load(std::memory_order_acquire)
            ? m_bufferSamples
            : DsOrcaLoadBufferSamplesFromRegistry();
        *inputLatency = static_cast<long>(activeBuf + m_caps.input_latency_samples);
        *outputLatency = static_cast<long>(activeBuf + m_caps.output_latency_samples);
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError getBufferSize(long* minSize, long* maxSize, long* preferredSize, long* granularity) override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (!minSize || !maxSize || !preferredSize || !granularity) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }

        m_preferredBufferSamples = DsOrcaLoadBufferSamplesFromRegistry();
        if (m_preferredBufferSamples < m_caps.min_buffer_samples ||
            m_preferredBufferSamples > m_caps.max_buffer_samples) {
            m_preferredBufferSamples = m_caps.preferred_buffer_samples;
        }

        *minSize = static_cast<long>(m_caps.min_buffer_samples);
        *maxSize = static_cast<long>(m_caps.max_buffer_samples);
        *preferredSize = static_cast<long>(m_preferredBufferSamples);
        *granularity = static_cast<long>(m_caps.buffer_granularity);
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError canSampleRate(ASIOSampleRate sampleRate) override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        ASIOError res = IsRateSupportedLocked(sampleRate) ? ASE_OK : ASE_NoClock;
        LeaveCriticalSection(&m_cs);
        return res;
    }

    ASIOError getSampleRate(ASIOSampleRate* sampleRate) override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE ||
            m_deviceLost.load(std::memory_order_acquire)) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (!sampleRate) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }

        DSORCA_STATUS st{};
        if (!QueryStatusLocked(&st)) {
            DWORD err = GetLastError();
            if (IsDisconnectError(err)) {
                m_deviceLost.store(true, std::memory_order_release);
                LeaveCriticalSection(&m_cs);
                return ASE_NotPresent;
            }
            LeaveCriticalSection(&m_cs);
            return ASE_HWMalfunction;
        }
        if (st.connected == 0u) {
            m_deviceLost.store(true, std::memory_order_release);
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (st.sample_rate > 0u) {
            m_currentSampleRate = static_cast<double>(st.sample_rate);
        }
        *sampleRate = m_currentSampleRate;
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError setSampleRate(ASIOSampleRate sampleRate) override {
        EnterCriticalSection(&m_cs);
        HANDLE hDev = m_hDevice.load(std::memory_order_acquire);
        if (!m_initialized.load(std::memory_order_acquire) ||
            hDev == INVALID_HANDLE_VALUE ||
            m_deviceLost.load(std::memory_order_acquire)) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (!IsRateSupportedLocked(sampleRate)) {
            LeaveCriticalSection(&m_cs);
            return ASE_NoClock;
        }

        uint32_t targetRate = static_cast<uint32_t>(sampleRate + 0.5);
        uint32_t curRate = static_cast<uint32_t>(m_currentSampleRate + 0.5);
        if (m_running.load(std::memory_order_acquire)) {
            LeaveCriticalSection(&m_cs);
            return (targetRate == curRate) ? ASE_OK : ASE_InvalidMode;
        }

        DSORCA_SET_RATE_REQ req{};
        req.sample_rate = targetRate;
        DWORD bytes = 0;
        BOOL ok = DeviceIoControl(
            hDev,
            IOCTL_DSORCA_SET_SAMPLE_RATE,
            &req,
            sizeof(req),
            nullptr,
            0,
            &bytes,
            nullptr);
        if (!ok) {
            DWORD err = GetLastError();
            if (IsDisconnectError(err)) {
                m_deviceLost.store(true, std::memory_order_release);
                SetError("DS-ORCA MK3 disconnected during sample rate change.");
                LeaveCriticalSection(&m_cs);
                return ASE_NotPresent;
            }
            if (err == ERROR_NOT_SUPPORTED) {
                LeaveCriticalSection(&m_cs);
                return ASE_NoClock;
            }
            SetError("Failed to set DS-ORCA MK3 sample rate.");
            LeaveCriticalSection(&m_cs);
            return ASE_HWMalfunction;
        }

        m_currentSampleRate = static_cast<double>(targetRate);
        DSORCA_CAPS freshCaps{};
        if (QueryCapsLocked(&freshCaps)) {
            m_caps = freshCaps;
        }
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError getClockSources(ASIOClockSource* clocks, long* numSources) override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (!clocks || !numSources || *numSources <= 0) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }
        clocks[0] = ASIOClockSource{};
        clocks[0].index = 0;
        clocks[0].associatedChannel = -1;
        clocks[0].associatedGroup = -1;
        clocks[0].isCurrentSource = ASIOTrue;
        CopyBoundedAscii(clocks[0].name, sizeof(clocks[0].name), "Internal");
        *numSources = 1;
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError setClockSource(long reference) override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        LeaveCriticalSection(&m_cs);
        return (reference == 0) ? ASE_OK : ASE_InvalidParameter;
    }

    ASIOError getSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) override {
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE) {
            return ASE_NotPresent;
        }
        if (!sPos || !tStamp) {
            return ASE_InvalidParameter;
        }

        uint64_t samplePos = 0ULL;
        uint64_t qpcTicks = 0ULL;
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (m_buffersCreated.load(std::memory_order_acquire) && m_sharedHdr != nullptr) {
            samplePos = ReadVolatileU64TearFree(&m_sharedHdr->sample_position);
            qpcTicks = ReadVolatileU64TearFree(&m_sharedHdr->qpc_timestamp);
        }
        LeaveCriticalSection(&m_cs);

        if (qpcTicks == 0ULL) {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            qpcTicks = static_cast<uint64_t>(now.QuadPart);
        }
        uint64_t ns = QpcToNanoseconds(qpcTicks, m_qpcFreq);
        U64ToAsio64(samplePos, sPos);
        U64ToAsio64(ns, tStamp);
        return ASE_OK;
    }

    ASIOError getChannelInfo(ASIOChannelInfo* info) override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (!info || info->channel < 0) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }

        bool bufCreated = m_buffersCreated.load(std::memory_order_acquire);
        if (info->isInput != ASIOFalse) {
            if (info->channel >= static_cast<long>(m_caps.input_channels)) {
                LeaveCriticalSection(&m_cs);
                return ASE_InvalidParameter;
            }
            info->isActive = (bufCreated && m_inChannelActive[info->channel]) ? ASIOTrue : ASIOFalse;
            std::snprintf(info->name, sizeof(info->name), "DS-ORCA In %ld", info->channel + 1L);
        } else {
            if (info->channel >= static_cast<long>(m_caps.output_channels)) {
                LeaveCriticalSection(&m_cs);
                return ASE_InvalidParameter;
            }
            info->isActive = (bufCreated && m_outChannelActive[info->channel]) ? ASIOTrue : ASIOFalse;
            std::snprintf(info->name, sizeof(info->name), "DS-ORCA Out %ld", info->channel + 1L);
        }
        info->channelGroup = 0;
        info->type = ASIOSTInt32LSB;
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError createBuffers(ASIOBufferInfo* bufferInfos, long numChannels, long bufferSize, ASIOCallbacks* callbacks) override {
        EnterCriticalSection(&m_cs);
        if (!m_initialized.load(std::memory_order_acquire) ||
            m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE ||
            m_deviceLost.load(std::memory_order_acquire)) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        if (m_running.load(std::memory_order_acquire)) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidMode;
        }
        if (m_buffersCreated.load(std::memory_order_acquire)) {
            LeaveCriticalSection(&m_cs);
            disposeBuffers();
            EnterCriticalSection(&m_cs);
            if (!m_initialized.load(std::memory_order_acquire) ||
                m_hDevice.load(std::memory_order_acquire) == INVALID_HANDLE_VALUE ||
                m_deviceLost.load(std::memory_order_acquire)) {
                LeaveCriticalSection(&m_cs);
                return ASE_NotPresent;
            }
            if (m_running.load(std::memory_order_acquire)) {
                LeaveCriticalSection(&m_cs);
                return ASE_InvalidMode;
            }
        }

        if (!bufferInfos || !callbacks || numChannels <= 0 ||
            numChannels > static_cast<long>(m_caps.input_channels + m_caps.output_channels)) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }
        if (!callbacks->bufferSwitchTimeInfo && !callbacks->bufferSwitch) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }
        if (bufferSize < static_cast<long>(m_caps.min_buffer_samples) ||
            bufferSize > static_cast<long>(m_caps.max_buffer_samples) ||
            !DsOrcaIsValidBufferSamples(static_cast<uint32_t>(bufferSize))) {
            LeaveCriticalSection(&m_cs);
            return ASE_InvalidParameter;
        }

        bool seenIn[DSORCA_NUM_IN_CHANNELS] = {};
        bool seenOut[DSORCA_NUM_OUT_CHANNELS] = {};
        for (long i = 0; i < numChannels; ++i) {
            if (bufferInfos[i].channelNum < 0) {
                LeaveCriticalSection(&m_cs);
                return ASE_InvalidParameter;
            }
            if (bufferInfos[i].isInput != ASIOFalse) {
                if (bufferInfos[i].channelNum >= static_cast<long>(DSORCA_NUM_IN_CHANNELS) ||
                    seenIn[bufferInfos[i].channelNum]) {
                    LeaveCriticalSection(&m_cs);
                    return ASE_InvalidParameter;
                }
                seenIn[bufferInfos[i].channelNum] = true;
            } else {
                if (bufferInfos[i].channelNum >= static_cast<long>(DSORCA_NUM_OUT_CHANNELS) ||
                    seenOut[bufferInfos[i].channelNum]) {
                    LeaveCriticalSection(&m_cs);
                    return ASE_InvalidParameter;
                }
                seenOut[bufferInfos[i].channelNum] = true;
            }
        }

        HANDLE switchEvt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE stopEvt = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!switchEvt || !stopEvt) {
            if (switchEvt) CloseHandle(switchEvt);
            if (stopEvt) CloseHandle(stopEvt);
            SetError("Failed to allocate ASIO synchronization events.");
            LeaveCriticalSection(&m_cs);
            return ASE_NoMemory;
        }

        DSORCA_PREPARE_REQ req{};
        req.event_handle = static_cast<uint64_t>(reinterpret_cast<ULONG_PTR>(switchEvt));
        req.buffer_samples = static_cast<uint32_t>(bufferSize);
        req.flags = 0u;

        HANDLE hDev = m_hDevice.load(std::memory_order_acquire);
        DSORCA_PREPARE_RESP resp{};
        DWORD bytes = 0;
        BOOL ok = DeviceIoControl(
            hDev,
            IOCTL_DSORCA_PREPARE_BUFFERS,
            &req,
            sizeof(req),
            &resp,
            sizeof(resp),
            &bytes,
            nullptr);
        if (!ok || bytes < sizeof(resp) || resp.shared_base == 0ULL ||
            resp.planes_offset < sizeof(DSORCA_SHARED_HEADER) ||
            resp.plane_bytes < static_cast<uint32_t>(bufferSize) * sizeof(int32_t) ||
            resp.mapped_bytes < resp.planes_offset + (DSORCA_TOTAL_PLANES * resp.plane_bytes)) {
            DWORD err = ok ? ERROR_INVALID_DATA : GetLastError();
            if (ok) {
                DWORD relBytes = 0;
                (void)DeviceIoControl(hDev, IOCTL_DSORCA_RELEASE_BUFFERS, nullptr, 0, nullptr, 0, &relBytes, nullptr);
            }
            CloseHandle(switchEvt);
            CloseHandle(stopEvt);
            if (IsDisconnectError(err)) {
                m_deviceLost.store(true, std::memory_order_release);
                SetError("DS-ORCA MK3 disconnected during buffer allocation.");
                LeaveCriticalSection(&m_cs);
                return ASE_NotPresent;
            }
            SetError("Failed to prepare shared ASIO kernel buffers.");
            LeaveCriticalSection(&m_cs);
            return ASE_NoMemory;
        }

        uint8_t* sharedVirt = reinterpret_cast<uint8_t*>(static_cast<ULONG_PTR>(resp.shared_base));
        uint8_t* planesBase = sharedVirt + resp.planes_offset;

        for (long i = 0; i < numChannels; ++i) {
            long ch = bufferInfos[i].channelNum;
            if (bufferInfos[i].isInput != ASIOFalse) {
                bufferInfos[i].buffers[0] = planesBase + (static_cast<size_t>(DSORCA_PLANE_IN(ch, 0)) * resp.plane_bytes);
                bufferInfos[i].buffers[1] = planesBase + (static_cast<size_t>(DSORCA_PLANE_IN(ch, 1)) * resp.plane_bytes);
            } else {
                bufferInfos[i].buffers[0] = planesBase + (static_cast<size_t>(DSORCA_PLANE_OUT(ch, 0)) * resp.plane_bytes);
                bufferInfos[i].buffers[1] = planesBase + (static_cast<size_t>(DSORCA_PLANE_OUT(ch, 1)) * resp.plane_bytes);
            }
        }

        m_callbacks = *callbacks;
        bool hostSupportsTimeInfo = false;
        if (m_callbacks.asioMessage &&
            m_callbacks.asioMessage(kAsioSelectorSupported, kAsioSupportsTimeInfo, nullptr, nullptr) == 1L &&
            m_callbacks.bufferSwitchTimeInfo != nullptr) {
            hostSupportsTimeInfo = true;
        } else if (m_callbacks.asioMessage &&
                   m_callbacks.asioMessage(kAsioSelectorSupported, kAsioEngineVersion, nullptr, nullptr) == 1L &&
                   m_callbacks.asioMessage(kAsioEngineVersion, 0, nullptr, nullptr) >= 2L &&
                   m_callbacks.bufferSwitchTimeInfo != nullptr) {
            hostSupportsTimeInfo = true;
        }
        m_useTimeInfo = hostSupportsTimeInfo;

        for (size_t c = 0; c < DSORCA_NUM_IN_CHANNELS; ++c) {
            m_inChannelActive[c] = seenIn[c];
        }
        for (size_t c = 0; c < DSORCA_NUM_OUT_CHANNELS; ++c) {
            m_outChannelActive[c] = seenOut[c];
        }
        m_switchEvent = switchEvt;
        m_stopEvent = stopEvt;
        m_sharedHdr = reinterpret_cast<volatile DSORCA_SHARED_HEADER*>(sharedVirt);
        m_bufferSamples = static_cast<uint32_t>(bufferSize);
        m_buffersCreated.store(true, std::memory_order_release);
        DsOrcaSaveBufferSizeWithoutNotify(m_bufferSamples);

        DSORCA_CAPS freshCaps{};
        if (QueryCapsLocked(&freshCaps)) {
            m_caps = freshCaps;
        }

        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError disposeBuffers() override {
        EnterCriticalSection(&m_cs);
        HANDLE hDev = m_hDevice.load(std::memory_order_acquire);
        if (!m_initialized.load(std::memory_order_acquire) || hDev == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return ASE_NotPresent;
        }
        bool needStop = (m_running.load(std::memory_order_acquire) || m_workerThread != nullptr);
        LeaveCriticalSection(&m_cs);

        if (needStop) {
            stop();
        }

        EnterCriticalSection(&m_cs);
        hDev = m_hDevice.load(std::memory_order_acquire);
        if (hDev != INVALID_HANDLE_VALUE && m_buffersCreated.load(std::memory_order_acquire)) {
            DWORD bytes = 0;
            (void)DeviceIoControl(
                hDev,
                IOCTL_DSORCA_RELEASE_BUFFERS,
                nullptr,
                0,
                nullptr,
                0,
                &bytes,
                nullptr);
        }
        m_sharedHdr = nullptr;
        m_buffersCreated.store(false, std::memory_order_release);
        m_callbacks = ASIOCallbacks{};
        for (size_t c = 0; c < DSORCA_NUM_IN_CHANNELS; ++c) {
            m_inChannelActive[c] = false;
        }
        for (size_t c = 0; c < DSORCA_NUM_OUT_CHANNELS; ++c) {
            m_outChannelActive[c] = false;
        }
        if (m_switchEvent) {
            CloseHandle(m_switchEvent);
            m_switchEvent = nullptr;
        }
        if (m_stopEvent) {
            CloseHandle(m_stopEvent);
            m_stopEvent = nullptr;
        }
        LeaveCriticalSection(&m_cs);
        return ASE_OK;
    }

    ASIOError controlPanel() override {
        DsOrcaControlPanelContext cpCtx{};
        HWND parent = nullptr;

        EnterCriticalSection(&m_cs);
        parent = m_sysHandle;
        cpCtx.userCtx = this;
        cpCtx.queryStatus = &CDsOrcaAsio::PanelQueryStatusThunk;
        cpCtx.onApplied = &CDsOrcaAsio::PanelAppliedThunk;
        cpCtx.initialized = m_initialized.load(std::memory_order_acquire);
        cpCtx.selectedBufferSamples = m_preferredBufferSamples;
        LeaveCriticalSection(&m_cs);

        HWND hPanel = FindWindowW(DSORCA_PANEL_WND_CLASS, nullptr);
        if (hPanel != nullptr) {
            DWORD panelPid = 0;
            GetWindowThreadProcessId(hPanel, &panelPid);
            if (panelPid != 0) {
                AllowSetForegroundWindow(panelPid);
            }
            UINT msg = RegisterWindowMessageW(DSORCA_WM_SHOW_PANEL_MSG);
            if (msg != 0 && PostMessageW(hPanel, msg, static_cast<WPARAM>(DSORCA_TAB_BUFFER), 0) != FALSE) {
                return ASE_OK;
            }
        }

        wchar_t panelPath[MAX_PATH] = {};
        if (DsOrcaResolveInstalledPanelPath(panelPath, _countof(panelPath))) {
            wchar_t cmdLine[MAX_PATH + 32] = {};
            swprintf_s(cmdLine, L"\"%s\" --tab buffer", panelPath);
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(
                    panelPath,
                    cmdLine,
                    nullptr,
                    nullptr,
                    FALSE,
                    0,
                    nullptr,
                    nullptr,
                    &si,
                    &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
                return ASE_OK;
            }
        }

        DsOrcaShowControlPanel(g_hModule, parent, &cpCtx);
        return ASE_OK;
    }

    ASIOError future(long selector, void* opt) override {
        UNREFERENCED_PARAMETER(opt);
        if (!m_initialized.load(std::memory_order_acquire)) {
            return ASE_NotPresent;
        }

        switch (selector) {
        case kAsioCanTimeInfo:
        case kAsioCanReportOverload:
            return ASE_SUCCESS;
        default:
            return ASE_InvalidParameter;
        }
    }

    ASIOError outputReady() override {
        const bool ok = m_initialized.load(std::memory_order_acquire) &&
                        !m_deviceLost.load(std::memory_order_acquire) &&
                        (m_hDevice.load(std::memory_order_acquire) != INVALID_HANDLE_VALUE);
        return ok ? ASE_OK : ASE_NotPresent;
    }

private:
    ~CDsOrcaAsio() {
        stop();
        disposeBuffers();
        EnterCriticalSection(&m_cs);
        TeardownConnectionLocked();
        LeaveCriticalSection(&m_cs);
        DeleteCriticalSection(&m_cs);
        InterlockedDecrement(&g_cDllRef);
    }

    void SetError(const char* msg) {
        CopyBoundedAscii(m_errorMessage, sizeof(m_errorMessage), msg);
    }

    void StartConfigWatcherLocked() {
        if (m_configWatcherThread != nullptr) {
            return;
        }
        m_configWatcherStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (m_configWatcherStopEvent == nullptr) {
            return;
        }
        m_configWatcherThread = CreateThread(
            nullptr,
            0,
            &CDsOrcaAsio::ConfigWatcherThreadProc,
            this,
            0,
            &m_configWatcherThreadId);
        if (m_configWatcherThread == nullptr) {
            m_configWatcherThreadId = 0;
            CloseHandle(m_configWatcherStopEvent);
            m_configWatcherStopEvent = nullptr;
        }
    }

    void StopConfigWatcherLocked() {
        HANDLE hThread = m_configWatcherThread;
        HANDLE hStop = m_configWatcherStopEvent;
        DWORD threadId = m_configWatcherThreadId;
        m_configWatcherThread = nullptr;
        m_configWatcherThreadId = 0;
        m_configWatcherStopEvent = nullptr;

        if (hStop != nullptr) {
            SetEvent(hStop);
        }
        if (hThread != nullptr) {
            if (threadId != GetCurrentThreadId()) {
                LeaveCriticalSection(&m_cs);
                WaitForSingleObject(hThread, INFINITE);
                EnterCriticalSection(&m_cs);
            }
            CloseHandle(hThread);
        }
        if (hStop != nullptr) {
            CloseHandle(hStop);
        }
    }

    static DWORD WINAPI ConfigWatcherThreadProc(LPVOID param) {
        auto* self = reinterpret_cast<CDsOrcaAsio*>(param);
        HANDLE hStop = nullptr;
        EnterCriticalSection(&self->m_cs);
        hStop = self->m_configWatcherStopEvent;
        LeaveCriticalSection(&self->m_cs);
        if (hStop == nullptr) {
            return 0;
        }

        HANDLE hChanged = CreateEventW(nullptr, FALSE, FALSE, DSORCA_CONFIG_CHANGED_EVENT);
        if (hChanged == nullptr) {
            return 0;
        }

        HANDLE handles[2] = { hStop, hChanged };
        for (;;) {
            DWORD wr = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            if (wr == WAIT_OBJECT_0) {
                break;
            }
            if (wr == WAIT_OBJECT_0 + 1) {
                uint32_t newGen = DsOrcaLoadConfigGeneration();
                ASIOCallbacks cb{};
                bool changed = false;

                EnterCriticalSection(&self->m_cs);
                if (newGen != self->m_configGeneration) {
                    self->m_configGeneration = newGen;
                    cb = self->m_callbacks;
                    changed = true;
                }
                LeaveCriticalSection(&self->m_cs);

                if (changed && cb.asioMessage != nullptr) {
                    if (cb.asioMessage(kAsioSelectorSupported, kAsioResetRequest, nullptr, nullptr) == 1L) {
                        cb.asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
                    }
                }
            } else {
                break;
            }
        }

        CloseHandle(hChanged);
        return 0;
    }

    uint32_t m_configGeneration = 0u;
    HANDLE m_configWatcherThread = nullptr;
    DWORD m_configWatcherThreadId = 0u;
    HANDLE m_configWatcherStopEvent = nullptr;

    void TeardownConnectionLocked() {
        StopConfigWatcherLocked();
        m_sharedHdr = nullptr;
        m_buffersCreated.store(false, std::memory_order_release);
        m_running.store(false, std::memory_order_release);
        m_initialized.store(false, std::memory_order_release);
        if (m_switchEvent) {
            CloseHandle(m_switchEvent);
            m_switchEvent = nullptr;
        }
        if (m_stopEvent) {
            CloseHandle(m_stopEvent);
            m_stopEvent = nullptr;
        }
        HANDLE hToClose = m_hDevice.exchange(INVALID_HANDLE_VALUE, std::memory_order_acq_rel);
        if (hToClose != INVALID_HANDLE_VALUE) {
            if (m_activeIoRefs.load(std::memory_order_acquire) > 0) {
                CancelIoEx(hToClose, nullptr);
                while (m_activeIoRefs.load(std::memory_order_acquire) > 0) {
                    Sleep(1);
                }
            }
            CloseHandle(hToClose);
        }
    }

    HANDLE OpenFirstMatchingDevice() {
        HDEVINFO devs = SetupDiGetClassDevsW(
            &GUID_DEVINTERFACE_DSORCA_ASIO,
            nullptr,
            nullptr,
            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (devs == INVALID_HANDLE_VALUE) {
            SetError("DS-ORCA MK3 device interface enumeration failed.");
            return INVALID_HANDLE_VALUE;
        }

        HANDLE opened = INVALID_HANDLE_VALUE;
        bool sawBusy = false;
        bool sawAny = false;

        SP_DEVICE_INTERFACE_DATA ifData{};
        ifData.cbSize = sizeof(ifData);
        for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devs, nullptr, &GUID_DEVINTERFACE_DSORCA_ASIO, idx, &ifData); ++idx) {
            DWORD needed = 0;
            SetupDiGetDeviceInterfaceDetailW(devs, &ifData, nullptr, 0, &needed, nullptr);
            if (needed < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
                continue;
            }

            std::vector<uint8_t> buf(needed);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

            if (!SetupDiGetDeviceInterfaceDetailW(devs, &ifData, detail, needed, nullptr, nullptr)) {
                continue;
            }

            const size_t pathLen = std::wcslen(detail->DevicePath);
            const size_t suffixLen = _countof(DSORCA_ASIO_DEVICE_SUFFIX) - 1;
            if (pathLen < suffixLen ||
                _wcsicmp(detail->DevicePath + (pathLen - suffixLen), DSORCA_ASIO_DEVICE_SUFFIX) != 0) {
                continue;
            }

            sawAny = true;
            HANDLE h = CreateFileW(
                detail->DevicePath,
                GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                OPEN_EXISTING,
                0,
                nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                opened = h;
                break;
            }
            if (GetLastError() == ERROR_BUSY) {
                sawBusy = true;
            }
        }

        SetupDiDestroyDeviceInfoList(devs);

        if (opened == INVALID_HANDLE_VALUE) {
            if (sawBusy) {
                SetError("DS-ORCA MK3 ASIO interface is already open in another application.");
            } else if (!sawAny) {
                SetError("DS-ORCA MK3 device not found or driver not loaded.");
            } else {
                SetError("Unable to open DS-ORCA MK3 ASIO kernel device.");
            }
        }
        return opened;
    }

    static bool QueryCapsHandle(HANDLE hDevice, DSORCA_CAPS* outCaps) {
        if (hDevice == INVALID_HANDLE_VALUE || !outCaps) {
            return false;
        }
        DWORD bytes = 0;
        BOOL ok = DeviceIoControl(
            hDevice,
            IOCTL_DSORCA_GET_CAPS,
            nullptr,
            0,
            outCaps,
            sizeof(*outCaps),
            &bytes,
            nullptr);
        return (ok && bytes >= sizeof(*outCaps));
    }

    static bool QueryStatusHandle(HANDLE hDevice, DSORCA_STATUS* outStatus) {
        if (hDevice == INVALID_HANDLE_VALUE || !outStatus) {
            return false;
        }
        DWORD bytes = 0;
        BOOL ok = DeviceIoControl(
            hDevice,
            IOCTL_DSORCA_GET_STATUS,
            nullptr,
            0,
            outStatus,
            sizeof(*outStatus),
            &bytes,
            nullptr);
        return (ok && bytes >= sizeof(*outStatus));
    }

    bool QueryCapsLocked(DSORCA_CAPS* outCaps) {
        return QueryCapsHandle(m_hDevice.load(std::memory_order_acquire), outCaps);
    }

    bool QueryStatusLocked(DSORCA_STATUS* outStatus) {
        return QueryStatusHandle(m_hDevice.load(std::memory_order_acquire), outStatus);
    }

    bool AcquireDeviceHandle(
        HANDLE& outHandle,
        double& outCurRate,
        uint32_t& outInLat,
        uint32_t& outOutLat
        ) {
        outHandle = INVALID_HANDLE_VALUE;
        EnterCriticalSection(&m_cs);
        HANDLE h = m_hDevice.load(std::memory_order_acquire);
        if (!m_initialized.load(std::memory_order_acquire) || h == INVALID_HANDLE_VALUE) {
            LeaveCriticalSection(&m_cs);
            return false;
        }
        m_activeIoRefs.fetch_add(1, std::memory_order_acq_rel);
        outHandle = h;
        outCurRate = m_currentSampleRate;
        outInLat = m_caps.input_latency_samples;
        outOutLat = m_caps.output_latency_samples;
        LeaveCriticalSection(&m_cs);
        return true;
    }

    void ReleaseDeviceHandle() {
        m_activeIoRefs.fetch_sub(1, std::memory_order_acq_rel);
    }

    bool IsRateSupportedLocked(ASIOSampleRate sampleRate) const {
        for (uint32_t i = 0; i < m_caps.num_sample_rates && i < DSORCA_MAX_SAMPLE_RATES; ++i) {
            if (std::fabs(sampleRate - static_cast<double>(m_caps.sample_rates[i])) < 0.5) {
                return true;
            }
        }
        return false;
    }

    static void PanelQueryStatusThunk(void* userCtx, DsOrcaPanelStatus* outStatus) {
        auto* self = reinterpret_cast<CDsOrcaAsio*>(userCtx);
        if (!self || !outStatus) {
            return;
        }
        *outStatus = DsOrcaPanelStatus{};

        HANDLE hDev = INVALID_HANDLE_VALUE;
        double fallbackRate = 48000.0;
        uint32_t inLat = 0u;
        uint32_t outLat = 0u;
        if (!self->AcquireDeviceHandle(hDev, fallbackRate, inLat, outLat)) {
            return;
        }

        DSORCA_STATUS st{};
        if (QueryStatusHandle(hDev, &st) && st.connected != 0u) {
            outStatus->connected = true;
            outStatus->streaming = (st.streaming != 0u);
            outStatus->sampleRate = (st.sample_rate > 0u)
                ? st.sample_rate
                : static_cast<uint32_t>(fallbackRate + 0.5);
            outStatus->xrunCount = st.xrun_count;

            DSORCA_CAPS caps{};
            if (QueryCapsHandle(hDev, &caps)) {
                inLat = caps.input_latency_samples;
                outLat = caps.output_latency_samples;
            }
            outStatus->hwInLatencySamples = inLat;
            outStatus->hwOutLatencySamples = outLat;
        }

        self->ReleaseDeviceHandle();
    }

    static void PanelAppliedThunk(void* userCtx, uint32_t newBufferSamples) {
        auto* self = reinterpret_cast<CDsOrcaAsio*>(userCtx);
        if (!self) {
            return;
        }

        long (*asioMsgFn)(long, long, void*, double*) = nullptr;
        bool shouldNotify = false;

        EnterCriticalSection(&self->m_cs);
        self->m_preferredBufferSamples = newBufferSamples;
        if (self->m_initialized.load(std::memory_order_acquire) && self->m_callbacks.asioMessage != nullptr) {
            asioMsgFn = self->m_callbacks.asioMessage;
            shouldNotify = true;
        }
        LeaveCriticalSection(&self->m_cs);

        if (shouldNotify && asioMsgFn) {
            if (asioMsgFn(kAsioSelectorSupported, kAsioResetRequest, nullptr, nullptr) == 1L) {
                asioMsgFn(kAsioResetRequest, 0, nullptr, nullptr);
            }
        }
    }

    static DWORD WINAPI WorkerThreadProc(LPVOID param) {
        auto* self = reinterpret_cast<CDsOrcaAsio*>(param);
        return self->WorkerLoop();
    }

    DWORD WorkerLoop() {
        DWORD taskIdx = 0;
        HANDLE hAvrt = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIdx);
        if (hAvrt) {
            AvSetMmThreadPriority(hAvrt, AVRT_PRIORITY_CRITICAL);
        } else {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        }

        HANDLE waitHandles[2] = { m_stopEvent, m_switchEvent };

        for (;;) {
            DWORD waitRc = WaitForMultipleObjects(2, waitHandles, FALSE, 2000);
            if (waitRc == WAIT_OBJECT_0) {
                break;
            }
            if (waitRc == WAIT_TIMEOUT) {
                if (m_sharedHdr && m_sharedHdr->device_alive == 0u) {
                    HandleWorkerSurpriseRemoval();
                    break;
                }
                continue;
            }
            if (waitRc != WAIT_OBJECT_0 + 1) {
                break;
            }
            if (WaitForSingleObject(m_stopEvent, 0) == WAIT_OBJECT_0) {
                break;
            }

            const volatile DSORCA_SHARED_HEADER* hdr = m_sharedHdr;
            if (!hdr) {
                break;
            }
            if (hdr->device_alive == 0u) {
                HandleWorkerSurpriseRemoval();
                break;
            }

            MemoryBarrier();
            const uint64_t samplePos = ReadVolatileU64TearFree(&hdr->sample_position);
            const uint64_t qpcTicks = ReadVolatileU64TearFree(&hdr->qpc_timestamp);
            const long activeIdx = static_cast<long>(hdr->active_buffer_index & 1u);
            const uint64_t sysNs = QpcToNanoseconds(qpcTicks, m_qpcFreq);

            if (m_useTimeInfo && m_callbacks.bufferSwitchTimeInfo) {
                ASIOTime asioTime{};
                asioTime.timeInfo.speed = 1.0;
                asioTime.timeInfo.sampleRate = m_currentSampleRate;
                U64ToAsio64(sysNs, &asioTime.timeInfo.systemTime);
                U64ToAsio64(samplePos, &asioTime.timeInfo.samplePosition);
                asioTime.timeInfo.flags = kSystemTimeValid | kSamplePositionValid | kSampleRateValid | kSpeedValid;
                asioTime.timeCode.speed = 1.0;
                asioTime.timeCode.flags = 0;
                m_callbacks.bufferSwitchTimeInfo(&asioTime, activeIdx, ASIOTrue);
            } else if (m_callbacks.bufferSwitch) {
                m_callbacks.bufferSwitch(activeIdx, ASIOTrue);
            }

            if (m_stopRequested.load(std::memory_order_acquire)) {
                break;
            }
        }

        if (hAvrt) {
            AvRevertMmThreadCharacteristics(hAvrt);
        }
        return 0;
    }

    void HandleWorkerSurpriseRemoval() {
        long (*asioMsgFn)(long, long, void*, double*) = nullptr;

        EnterCriticalSection(&m_cs);
        m_deviceLost.store(true, std::memory_order_release);
        SetError("DS-ORCA MK3 disconnected during streaming.");
        asioMsgFn = m_callbacks.asioMessage;
        LeaveCriticalSection(&m_cs);

        if (asioMsgFn &&
            asioMsgFn(kAsioSelectorSupported, kAsioResetRequest, nullptr, nullptr) == 1L) {
            asioMsgFn(kAsioResetRequest, 0, nullptr, nullptr);
        }
    }

    volatile LONG m_refCount;
    CRITICAL_SECTION m_cs;
    std::atomic<HANDLE> m_hDevice;
    std::atomic<LONG> m_activeIoRefs;
    HWND m_sysHandle;
    std::atomic<bool> m_initialized;
    std::atomic<bool> m_buffersCreated;
    std::atomic<bool> m_running;
    bool m_useTimeInfo;
    std::atomic<bool> m_deviceLost;
    std::atomic<bool> m_stopRequested;
    ASIOSampleRate m_currentSampleRate;
    uint32_t m_preferredBufferSamples;
    uint32_t m_bufferSamples;
    uint64_t m_qpcFreq;
    DSORCA_CAPS m_caps;
    ASIOCallbacks m_callbacks;
    HANDLE m_switchEvent;
    HANDLE m_stopEvent;
    HANDLE m_workerThread;
    DWORD m_workerThreadId;
    volatile DSORCA_SHARED_HEADER* m_sharedHdr;
    bool m_inChannelActive[DSORCA_NUM_IN_CHANNELS];
    bool m_outChannelActive[DSORCA_NUM_OUT_CHANNELS];
    char m_errorMessage[124];
};

class CDsOrcaClassFactory final : public IClassFactory {
public:
    CDsOrcaClassFactory() : m_refCount(1) {
        InterlockedIncrement(&g_cDllRef);
    }

    CDsOrcaClassFactory(const CDsOrcaClassFactory&) = delete;
    CDsOrcaClassFactory& operator=(const CDsOrcaClassFactory&) = delete;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (!ppvObject) {
            return E_POINTER;
        }
        *ppvObject = nullptr;
        if (IsEqualGUID(riid, IID_IUnknown) || IsEqualGUID(riid, IID_IClassFactory)) {
            *ppvObject = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        LONG remaining = InterlockedDecrement(&m_refCount);
        if (remaining == 0) {
            delete this;
            return 0;
        }
        return static_cast<ULONG>(remaining);
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppvObject) override {
        if (!ppvObject) {
            return E_POINTER;
        }
        *ppvObject = nullptr;
        if (pUnkOuter != nullptr) {
            return CLASS_E_NOAGGREGATION;
        }
        auto* obj = new (std::nothrow) CDsOrcaAsio();
        if (!obj) {
            return E_OUTOFMEMORY;
        }
        HRESULT hr = obj->QueryInterface(riid, ppvObject);
        obj->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override {
        if (fLock) {
            InterlockedIncrement(&g_cDllRef);
        } else {
            InterlockedDecrement(&g_cDllRef);
        }
        return S_OK;
    }

private:
    ~CDsOrcaClassFactory() {
        InterlockedDecrement(&g_cDllRef);
    }

    volatile LONG m_refCount;
};

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    UNREFERENCED_PARAMETER(lpvReserved);
    if (fdwReason == DLL_PROCESS_ATTACH) {
        g_hModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
    }
    return TRUE;
}

STDAPI DllGetClassObject(_In_ REFCLSID rclsid, _In_ REFIID riid, _Outptr_ LPVOID* ppv) {
    if (!ppv) {
        return E_POINTER;
    }
    *ppv = nullptr;
    if (!IsEqualGUID(rclsid, CLSID_DsOrcaAsio)) {
        return CLASS_E_CLASSNOTAVAILABLE;
    }
    auto* factory = new (std::nothrow) CDsOrcaClassFactory();
    if (!factory) {
        return E_OUTOFMEMORY;
    }
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

STDAPI DllCanUnloadNow(void) {
    return (InterlockedCompareExchange(&g_cDllRef, 0, 0) == 0) ? S_OK : S_FALSE;
}

STDAPI DllRegisterServer(void) {
    wchar_t modulePath[MAX_PATH] = {};
    DWORD pathLen = GetModuleFileNameW(g_hModule, modulePath, MAX_PATH);
    if (pathLen == 0 || pathLen >= MAX_PATH) {
        return E_FAIL;
    }

    HRESULT hr = RegWriteString(HKEY_LOCAL_MACHINE, kClsidRegKey, nullptr, L"DS-ORCA MK3");
    if (FAILED(hr)) return hr;

    hr = RegWriteString(HKEY_LOCAL_MACHINE, kInprocRegKey, nullptr, modulePath);
    if (FAILED(hr)) return hr;

    hr = RegWriteString(HKEY_LOCAL_MACHINE, kInprocRegKey, L"ThreadingModel", L"Both");
    if (FAILED(hr)) return hr;

    hr = RegWriteString(HKEY_LOCAL_MACHINE, kAsioRegKey, L"CLSID", kClsidString);
    if (FAILED(hr)) return hr;

    hr = RegWriteString(HKEY_LOCAL_MACHINE, kAsioRegKey, L"Description", L"DS-ORCA MK3");
    return hr;
}

STDAPI DllUnregisterServer(void) {
    HRESULT hr1 = RegDeleteSubtreeSafe(HKEY_LOCAL_MACHINE, kAsioRegKey);
    HRESULT hr2 = RegDeleteSubtreeSafe(HKEY_LOCAL_MACHINE, kClsidRegKey);
    return FAILED(hr1) ? hr1 : hr2;
}
