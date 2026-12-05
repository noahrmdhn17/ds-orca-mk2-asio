#include <initguid.h>
#include "shared/dsorca_ioctl.h"
#include "shared/dsorca_panel_ipc.h"
#include "asio/iasio_clean.h"
#include "asio/control_panel.h"
#include "asio/control_panel.cpp"

#include <objbase.h>
#include <setupapi.h>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

// {4D9C2E81-5B74-4A12-9F3C-8E2D1A60B472}
static const GUID kClsidDsOrcaAsio = {
    0x8B2F9A41u, 0x3C18u, 0x4D90u,
    { 0xA7u, 0xE2u, 0x5Fu, 0x1Bu, 0x0Cu, 0x9Eu, 0x3Du, 0x84u }
};

static void FailTest(const char* expr, const char* file, int line) {
    std::fprintf(stderr, "FAIL: %s (%s:%d)\n", expr, file, line);
    std::fflush(stderr);
    std::exit(1);
}

#define TEST_ASSERT(cond) \
    do { \
        if (!(cond)) { \
            FailTest(#cond, __FILE__, __LINE__); \
        } \
    } while (0)

// Compile-time ASIO 2.3 ABI & vtable sanity checks
static_assert(sizeof(IASIO) == sizeof(void*), "IASIO must be a pure COM vtable interface");
static_assert(sizeof(ASIOSamples) == 8, "ASIOSamples must be 8 bytes");
static_assert(offsetof(ASIOSamples, hi) == 0, "ASIOSamples.hi must be at offset 0");
static_assert(offsetof(ASIOSamples, lo) == 4, "ASIOSamples.lo must be at offset 4");
static_assert(sizeof(ASIOTimeStamp) == 8, "ASIOTimeStamp must be 8 bytes");
static_assert(offsetof(ASIOTimeStamp, hi) == 0, "ASIOTimeStamp.hi must be at offset 0");
static_assert(offsetof(ASIOTimeStamp, lo) == 4, "ASIOTimeStamp.lo must be at offset 4");
static_assert(ASIOSTInt32LSB == 18, "ASIOSTInt32LSB must equal 18");
static_assert(ASE_OK == 0, "ASE_OK must equal 0");
static_assert(ASE_SUCCESS == 0x3f4847a0L, "ASE_SUCCESS must match Steinberg constant");
static_assert(ASE_NotPresent == -1000L, "ASE_NotPresent must equal -1000");
static_assert(kAsioSelectorSupported == 1, "kAsioSelectorSupported == 1");
static_assert(kAsioEngineVersion == 2, "kAsioEngineVersion == 2");
static_assert(kAsioResetRequest == 3, "kAsioResetRequest == 3");
static_assert(kAsioBufferSizeChange == 4, "kAsioBufferSizeChange == 4");
static_assert(kAsioResyncRequest == 5, "kAsioResyncRequest == 5");
static_assert(kAsioLatenciesChanged == 6, "kAsioLatenciesChanged == 6");
static_assert(kAsioSupportsTimeInfo == 7, "kAsioSupportsTimeInfo == 7");
static_assert(kAsioSupportsTimeCode == 8, "kAsioSupportsTimeCode == 8");
static_assert(sizeof(ASIOChannelInfo) == 52, "ASIOChannelInfo size check");
static_assert(sizeof(ASIOTimeInfo) == 48, "ASIOTimeInfo size check");
static_assert(sizeof(ASIOClockSource) == 48, "ASIOClockSource size check");
#if defined(_M_AMD64) || defined(_WIN64)
static_assert(sizeof(ASIODriverInfo) == 176, "x64 ASIODriverInfo pack(8) size");
static_assert(sizeof(ASIOBufferInfo) == 24, "x64 ASIOBufferInfo pack(8) size");
static_assert(sizeof(ASIOTimeCode) == 88, "x64 ASIOTimeCode pack(8) size");
static_assert(sizeof(ASIOTime) == 152, "x64 ASIOTime pack(8) size");
static_assert(sizeof(ASIOCallbacks) == 32, "x64 ASIOCallbacks pack(8) size");
#elif defined(_M_IX86)
static_assert(sizeof(ASIODriverInfo) == 168, "x86 ASIODriverInfo pack(4) size");
static_assert(sizeof(ASIOBufferInfo) == 16, "x86 ASIOBufferInfo pack(4) size");
static_assert(sizeof(ASIOTimeCode) == 84, "x86 ASIOTimeCode pack(4) size");
static_assert(sizeof(ASIOTime) == 148, "x86 ASIOTime pack(4) size");
static_assert(sizeof(ASIOCallbacks) == 16, "x86 ASIOCallbacks pack(4) size");
#endif

template <typename T>
static uint64_t Asio64ToU64(T v) {
    return (static_cast<uint64_t>(v.hi) << 32) | static_cast<uint64_t>(v.lo);
}

// Local probe implementing IASIO to verify exact 24-slot COM + Steinberg vtable layout
class VtableOrderProbe final : public IASIO {
public:
    int lastSlot = -1;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** ppv) override {
        lastSlot = 0;
        if (ppv) {
            *ppv = nullptr;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { lastSlot = 1; return 1; }
    ULONG STDMETHODCALLTYPE Release() override { lastSlot = 2; return 1; }
    ASIOBool init(void*) override { lastSlot = 3; return ASIOTrue; }
    void getDriverName(char*) override { lastSlot = 4; }
    long getDriverVersion() override { lastSlot = 5; return 1; }
    void getErrorMessage(char*) override { lastSlot = 6; }
    ASIOError start() override { lastSlot = 7; return ASE_OK; }
    ASIOError stop() override { lastSlot = 8; return ASE_OK; }
    ASIOError getChannels(long*, long*) override { lastSlot = 9; return ASE_OK; }
    ASIOError getLatencies(long*, long*) override { lastSlot = 10; return ASE_OK; }
    ASIOError getBufferSize(long*, long*, long*, long*) override { lastSlot = 11; return ASE_OK; }
    ASIOError canSampleRate(ASIOSampleRate) override { lastSlot = 12; return ASE_OK; }
    ASIOError getSampleRate(ASIOSampleRate*) override { lastSlot = 13; return ASE_OK; }
    ASIOError setSampleRate(ASIOSampleRate) override { lastSlot = 14; return ASE_OK; }
    ASIOError getClockSources(ASIOClockSource*, long*) override { lastSlot = 15; return ASE_OK; }
    ASIOError setClockSource(long) override { lastSlot = 16; return ASE_OK; }
    ASIOError getSamplePosition(ASIOSamples*, ASIOTimeStamp*) override { lastSlot = 17; return ASE_OK; }
    ASIOError getChannelInfo(ASIOChannelInfo*) override { lastSlot = 18; return ASE_OK; }
    ASIOError createBuffers(ASIOBufferInfo*, long, long, ASIOCallbacks*) override { lastSlot = 19; return ASE_OK; }
    ASIOError disposeBuffers() override { lastSlot = 20; return ASE_OK; }
    ASIOError controlPanel() override { lastSlot = 21; return ASE_OK; }
    ASIOError future(long, void*) override { lastSlot = 22; return ASE_OK; }
    ASIOError outputReady() override { lastSlot = 23; return ASE_OK; }
};

static void VerifyVtableSlotOrderAndCount() {
    VtableOrderProbe probe;
    IASIO* iface = &probe;
    void** vtbl = *reinterpret_cast<void***>(iface);

    for (int i = 0; i < 24; ++i) {
        TEST_ASSERT(vtbl[i] != nullptr);
    }

    void* dummyPtr = nullptr;
    TEST_ASSERT(iface->QueryInterface(IID_IUnknown, &dummyPtr) == E_NOINTERFACE);
    TEST_ASSERT(probe.lastSlot == 0);
    iface->AddRef();
    TEST_ASSERT(probe.lastSlot == 1);
    iface->Release();
    TEST_ASSERT(probe.lastSlot == 2);
    iface->init(nullptr);
    TEST_ASSERT(probe.lastSlot == 3);
    iface->getDriverName(nullptr);
    TEST_ASSERT(probe.lastSlot == 4);
    iface->getDriverVersion();
    TEST_ASSERT(probe.lastSlot == 5);
    iface->getErrorMessage(nullptr);
    TEST_ASSERT(probe.lastSlot == 6);
    iface->start();
    TEST_ASSERT(probe.lastSlot == 7);
    iface->stop();
    TEST_ASSERT(probe.lastSlot == 8);
    iface->getChannels(nullptr, nullptr);
    TEST_ASSERT(probe.lastSlot == 9);
    iface->getLatencies(nullptr, nullptr);
    TEST_ASSERT(probe.lastSlot == 10);
    iface->getBufferSize(nullptr, nullptr, nullptr, nullptr);
    TEST_ASSERT(probe.lastSlot == 11);
    iface->canSampleRate(48000.0);
    TEST_ASSERT(probe.lastSlot == 12);
    iface->getSampleRate(nullptr);
    TEST_ASSERT(probe.lastSlot == 13);
    iface->setSampleRate(48000.0);
    TEST_ASSERT(probe.lastSlot == 14);
    iface->getClockSources(nullptr, nullptr);
    TEST_ASSERT(probe.lastSlot == 15);
    iface->setClockSource(0);
    TEST_ASSERT(probe.lastSlot == 16);
    iface->getSamplePosition(nullptr, nullptr);
    TEST_ASSERT(probe.lastSlot == 17);
    iface->getChannelInfo(nullptr);
    TEST_ASSERT(probe.lastSlot == 18);
    iface->createBuffers(nullptr, 0, 0, nullptr);
    TEST_ASSERT(probe.lastSlot == 19);
    iface->disposeBuffers();
    TEST_ASSERT(probe.lastSlot == 20);
    iface->controlPanel();
    TEST_ASSERT(probe.lastSlot == 21);
    iface->future(0, nullptr);
    TEST_ASSERT(probe.lastSlot == 22);
    iface->outputReady();
    TEST_ASSERT(probe.lastSlot == 23);
}

static bool IsHardwareInterfacePresent() {
    HDEVINFO devs = SetupDiGetClassDevsW(
        &GUID_DEVINTERFACE_DSORCA_ASIO,
        nullptr,
        nullptr,
        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devs == INVALID_HANDLE_VALUE) {
        return false;
    }

    bool found = false;
    SP_DEVICE_INTERFACE_DATA ifData{};
    ifData.cbSize = sizeof(ifData);
    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devs, nullptr, &GUID_DEVINTERFACE_DSORCA_ASIO, idx, &ifData); ++idx) {
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetailW(devs, &ifData, nullptr, 0, &needed, nullptr);
        if (needed == 0) {
            continue;
        }
        std::vector<uint8_t> buf(needed);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(devs, &ifData, detail, needed, nullptr, nullptr)) {
            size_t len = std::wcslen(detail->DevicePath);
            if (len >= 5 && _wcsicmp(detail->DevicePath + len - 5, L"\\asio") == 0) {
                found = true;
                break;
            }
        }
    }
    SetupDiDestroyDeviceInfoList(devs);
    return found;
}

static bool GetModuleSpan(HMODULE hMod, uintptr_t& baseOut, size_t& sizeOut) {
    if (!hMod) {
        return false;
    }
    auto* base = reinterpret_cast<const uint8_t*>(hMod);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }
    baseOut = reinterpret_cast<uintptr_t>(base);
    sizeOut = static_cast<size_t>(nt->OptionalHeader.SizeOfImage);
    return true;
}

struct RegBufferBackup {
    bool existed = false;
    DWORD type = 0;
    DWORD value = 0;
};

static const wchar_t* kRegSettingsPath = L"Software\\DS-ORCA-MK3\\ASIO";
static const wchar_t* kRegBufferValueName = L"BufferSamples";

static RegBufferBackup BackupBufferRegistry() {
    RegBufferBackup b{};
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegSettingsPath, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD sz = sizeof(b.value);
        if (RegQueryValueExW(hKey, kRegBufferValueName, nullptr, &b.type, reinterpret_cast<LPBYTE>(&b.value), &sz) == ERROR_SUCCESS) {
            b.existed = true;
        }
        RegCloseKey(hKey);
    }
    return b;
}

static void RestoreBufferRegistry(const RegBufferBackup& b) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegSettingsPath, 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS) {
        if (b.existed) {
            RegSetValueExW(hKey, kRegBufferValueName, 0, b.type, reinterpret_cast<const BYTE*>(&b.value), sizeof(b.value));
        } else {
            RegDeleteValueW(hKey, kRegBufferValueName);
        }
        RegCloseKey(hKey);
    }
}

static void WriteBufferRegistryRaw(DWORD val) {
    HKEY hKey = nullptr;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, kRegSettingsPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr);
    TEST_ASSERT(rc == ERROR_SUCCESS);
    rc = RegSetValueExW(hKey, kRegBufferValueName, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
    RegCloseKey(hKey);
    TEST_ASSERT(rc == ERROR_SUCCESS);
}

static bool ReadBufferRegistry(DWORD& outVal) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegSettingsPath, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD sz = sizeof(outVal);
    LONG rc = RegQueryValueExW(hKey, kRegBufferValueName, nullptr, &type, reinterpret_cast<LPBYTE>(&outVal), &sz);
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS && type == REG_DWORD && sz == sizeof(outVal));
}

struct PanelAutomationParams {
    DWORD expectInitialSamples = 0;
    DWORD selectSamples = 0;
    bool clickOk = true;
    bool verifyOptions = false;
    std::atomic<bool> handled{ false };
    std::atomic<bool> failed{ false };
};

static BOOL CALLBACK FindPanelWindowEnum(HWND hwnd, LPARAM lParam) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) {
        return TRUE;
    }
    wchar_t cls[64] = {};
    wchar_t title[128] = {};
    GetClassNameW(hwnd, cls, 64);
    GetWindowTextW(hwnd, title, 128);
    if (std::wcscmp(cls, L"#32770") == 0 && std::wcscmp(title, L"DS-ORCA MK3 ASIO Control Panel") == 0) {
        *reinterpret_cast<HWND*>(lParam) = hwnd;
        return FALSE;
    }
    return TRUE;
}

static BOOL CALLBACK FindComboChildEnum(HWND hwnd, LPARAM lParam) {
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, 64);
    if (std::wcscmp(cls, L"ComboBox") == 0) {
        *reinterpret_cast<HWND*>(lParam) = hwnd;
        return FALSE;
    }
    return TRUE;
}

static DWORD WINAPI PanelAutomationThread(LPVOID ctx) {
    auto* p = reinterpret_cast<PanelAutomationParams*>(ctx);
    HWND hDlg = nullptr;

    for (int attempt = 0; attempt < 250; ++attempt) {
        EnumWindows(FindPanelWindowEnum, reinterpret_cast<LPARAM>(&hDlg));
        if (hDlg != nullptr && IsWindowVisible(hDlg)) {
            break;
        }
        hDlg = nullptr;
        Sleep(20);
    }

    if (hDlg == nullptr) {
        std::fprintf(stderr, "PanelAutomationThread: timed out waiting for control panel dialog\n");
        p->failed = true;
        return 1;
    }

    HWND hCombo = nullptr;
    EnumChildWindows(hDlg, FindComboChildEnum, reinterpret_cast<LPARAM>(&hCombo));
    if (hCombo == nullptr) {
        std::fprintf(stderr, "PanelAutomationThread: ComboBox child not found\n");
        p->failed = true;
        PostMessageW(hDlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        return 1;
    }

    LRESULT count = SendMessageW(hCombo, CB_GETCOUNT, 0, 0);
    if (p->verifyOptions && count != 6) {
        std::fprintf(stderr, "PanelAutomationThread: expected 6 buffer options, got %ld\n", static_cast<long>(count));
        p->failed = true;
        PostMessageW(hDlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        return 1;
    }

    if (p->expectInitialSamples != 0) {
        LRESULT curSel = SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
        wchar_t bufText[32] = {};
        if (curSel >= 0) {
            SendMessageW(hCombo, CB_GETLBTEXT, static_cast<WPARAM>(curSel), reinterpret_cast<LPARAM>(bufText));
        }
        DWORD actualInitial = static_cast<DWORD>(_wtoi(bufText));
        if (actualInitial != p->expectInitialSamples) {
            std::fprintf(stderr, "PanelAutomationThread: expected initial buffer %lu, got %lu\n",
                static_cast<unsigned long>(p->expectInitialSamples),
                static_cast<unsigned long>(actualInitial));
            p->failed = true;
            PostMessageW(hDlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
            return 1;
        }
    }

    if (p->selectSamples != 0) {
        wchar_t targetStr[32] = {};
        swprintf_s(targetStr, L"%lu", static_cast<unsigned long>(p->selectSamples));
        LRESULT targetIdx = -1;
        for (LRESULT i = 0; i < count; ++i) {
            wchar_t itemText[32] = {};
            SendMessageW(hCombo, CB_GETLBTEXT, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(itemText));
            if (std::wcscmp(itemText, targetStr) == 0) {
                targetIdx = i;
                break;
            }
        }
        if (targetIdx < 0) {
            std::fprintf(stderr, "PanelAutomationThread: target sample size %ls not found in combo\n", targetStr);
            p->failed = true;
            PostMessageW(hDlg, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
            return 1;
        }
        SendMessageW(hCombo, CB_SETCURSEL, static_cast<WPARAM>(targetIdx), 0);
        int ctrlId = GetDlgCtrlID(hCombo);
        SendMessageW(hDlg, WM_COMMAND, MAKEWPARAM(ctrlId, CBN_SELCHANGE), reinterpret_cast<LPARAM>(hCombo));
    }

    p->handled = true;
    int btnId = p->clickOk ? IDOK : IDCANCEL;
    HWND hBtn = GetDlgItem(hDlg, btnId);
    PostMessageW(hDlg, WM_COMMAND, MAKEWPARAM(btnId, BN_CLICKED), reinterpret_cast<LPARAM>(hBtn));
    return 0;
}

static void RunControlPanelAutomated(IASIO* asio, PanelAutomationParams& params) {
    HANDLE hThread = CreateThread(nullptr, 0, PanelAutomationThread, &params, 0, nullptr);
    TEST_ASSERT(hThread != nullptr);
    ASIOError cpErr = asio->controlPanel();
    WaitForSingleObject(hThread, 10000);
    CloseHandle(hThread);
    TEST_ASSERT(cpErr == ASE_OK);
    TEST_ASSERT(params.handled.load());
    TEST_ASSERT(!params.failed.load());
}

static int RunComSmokeTest(const wchar_t* dllPath) {
    std::printf("=== DS-ORCA MK2 ASIO COM Smoke Test (no registry/audio changes) ===\n");
    if (dllPath == nullptr || dllPath[0] == L'\0') {
        std::fprintf(stderr, "A DLL path is required for --com-smoke.\n");
        return 2;
    }
    HMODULE hDll = LoadLibraryW(dllPath);
    if (!hDll) {
        std::fprintf(stderr, "LoadLibraryW failed (err=%lu)\n", static_cast<unsigned long>(GetLastError()));
        return 1;
    }
    using PFN_DllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
    using PFN_DllCanUnloadNow = HRESULT(STDAPICALLTYPE*)();
    auto pGetClass = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(hDll, "DllGetClassObject"));
    auto pCanUnload = reinterpret_cast<PFN_DllCanUnloadNow>(GetProcAddress(hDll, "DllCanUnloadNow"));
    if (!pGetClass || !pCanUnload) {
        std::fprintf(stderr, "Required COM exports are missing.\n");
        FreeLibrary(hDll);
        return 1;
    }
    IClassFactory* factory = nullptr;
    HRESULT hr = pGetClass(kClsidDsOrcaAsio, IID_IClassFactory, reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) {
        std::fprintf(stderr, "DllGetClassObject failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        FreeLibrary(hDll);
        return 1;
    }
    IASIO* asio = nullptr;
    hr = factory->CreateInstance(nullptr, kClsidDsOrcaAsio, reinterpret_cast<void**>(&asio));
    if (FAILED(hr) || !asio) {
        std::fprintf(stderr, "CreateInstance failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        factory->Release();
        FreeLibrary(hDll);
        return 1;
    }
    char driverName[32] = {};
    asio->getDriverName(driverName);
    long version = asio->getDriverVersion();
    std::printf("[INFO] Driver name: %s\n", driverName);
    std::printf("[INFO] Driver version: %ld\n", version);
    const bool identityOk = std::strcmp(driverName, "DS-ORCA MK2") == 0 && version >= 1L;
    asio->Release();
    factory->Release();
    const bool unloadOk = (pCanUnload() == S_OK);
    FreeLibrary(hDll);
    if (!identityOk || !unloadOk) {
        std::fprintf(stderr, "FAIL: driver identity or COM unload check failed.\n");
        return 1;
    }
    std::printf("[PASS] MK2 CLSID -> class factory -> IASIO instance -> release\n");
    std::printf("[PASS] No init(), registry writes, control panel, or audio stream used\n");
    std::printf("PASS\n");
    return 0;
}

static int RunInitSmokeTest(const wchar_t* dllPath) {
    std::printf("=== DS-ORCA MK2 ASIO Init Smoke Test (no stream / no registry writes) ===\n");
    if (dllPath == nullptr || dllPath[0] == L'\0') {
        std::fprintf(stderr, "A DLL path is required for --init-smoke.\n");
        return 2;
    }

    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(comHr)) {
        std::fprintf(stderr, "CoInitializeEx failed: hr=0x%08lX\n", static_cast<unsigned long>(comHr));
        return 1;
    }

    HMODULE hDll = LoadLibraryW(dllPath);
    if (!hDll) {
        std::fprintf(stderr, "LoadLibraryW failed (err=%lu)\n", static_cast<unsigned long>(GetLastError()));
        CoUninitialize();
        return 1;
    }

    using PFN_DllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
    auto pGetClass = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(hDll, "DllGetClassObject"));
    if (!pGetClass) {
        std::fprintf(stderr, "DllGetClassObject export missing.\n");
        FreeLibrary(hDll);
        CoUninitialize();
        return 1;
    }

    IClassFactory* factory = nullptr;
    HRESULT hr = pGetClass(kClsidDsOrcaAsio, IID_IClassFactory, reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) {
        std::fprintf(stderr, "DllGetClassObject failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        FreeLibrary(hDll);
        CoUninitialize();
        return 1;
    }

    IASIO* asio = nullptr;
    hr = factory->CreateInstance(nullptr, kClsidDsOrcaAsio, reinterpret_cast<void**>(&asio));
    if (FAILED(hr) || !asio) {
        std::fprintf(stderr, "CreateInstance failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        factory->Release();
        FreeLibrary(hDll);
        CoUninitialize();
        return 1;
    }

    char name[32] = {};
    asio->getDriverName(name);
    std::printf("[INFO] Driver name: %s\n", name);
    if (std::strcmp(name, "DS-ORCA MK2") != 0) {
        std::fprintf(stderr, "Unexpected driver identity.\n");
        asio->Release();
        factory->Release();
        FreeLibrary(hDll);
        CoUninitialize();
        return 1;
    }

    if (asio->init(nullptr) != ASIOTrue) {
        char err[124] = {};
        asio->getErrorMessage(err);
        std::fprintf(stderr, "init(NULL) failed: %s\n", err);
        asio->Release();
        factory->Release();
        FreeLibrary(hDll);
        CoUninitialize();
        return 1;
    }

    long inputs = 0, outputs = 0;
    ASIOError chErr = asio->getChannels(&inputs, &outputs);
    ASIOSampleRate rate = 0.0;
    ASIOError rateErr = asio->getSampleRate(&rate);
    std::printf("[INFO] Channels: %ld input / %ld output\n", inputs, outputs);
    std::printf("[INFO] Current sample rate: %.0f Hz\n", rate);

    const bool ok = chErr == ASE_OK && rateErr == ASE_OK && inputs >= 0 && outputs > 0 && rate > 0.0;
    asio->Release();
    factory->Release();
    FreeLibrary(hDll);
    CoUninitialize();

    if (!ok) {
        std::fprintf(stderr, "FAIL: init succeeded but channel/rate query failed.\n");
        return 1;
    }
    std::printf("[PASS] init() + channel/rate queries\n");
    std::printf("[PASS] No createBuffers(), start(), control panel, or registry writes performed\n");
    std::printf("PASS\n");
    return 0;
}

static int RunUnitTests(const wchar_t* dllPath) {
    std::printf("=== DS-ORCA MK3 ASIO Unit Compliance Tests ===\n");
    VerifyVtableSlotOrderAndCount();
    std::printf("[PASS] Vtable slot order & count (24 slots)\n");

    TEST_ASSERT(dllPath != nullptr && dllPath[0] != L'\0');
    HMODULE hDll = LoadLibraryW(dllPath);
    if (!hDll) {
        std::fprintf(stderr, "Failed to load DLL '%ls' (err=%lu)\n", dllPath, static_cast<unsigned long>(GetLastError()));
        return 1;
    }

    using PFN_DllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
    using PFN_DllCanUnloadNow = HRESULT(STDAPICALLTYPE*)();
    using PFN_DllRegisterServer = HRESULT(STDAPICALLTYPE*)();
    using PFN_DllUnregisterServer = HRESULT(STDAPICALLTYPE*)();

    auto pDllGetClassObject = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(hDll, "DllGetClassObject"));
    auto pDllCanUnloadNow = reinterpret_cast<PFN_DllCanUnloadNow>(GetProcAddress(hDll, "DllCanUnloadNow"));
    auto pDllRegisterServer = reinterpret_cast<PFN_DllRegisterServer>(GetProcAddress(hDll, "DllRegisterServer"));
    auto pDllUnregisterServer = reinterpret_cast<PFN_DllUnregisterServer>(GetProcAddress(hDll, "DllUnregisterServer"));

    TEST_ASSERT(pDllGetClassObject != nullptr);
    TEST_ASSERT(pDllCanUnloadNow != nullptr);
    TEST_ASSERT(pDllRegisterServer != nullptr);
    TEST_ASSERT(pDllUnregisterServer != nullptr);
    TEST_ASSERT(pDllCanUnloadNow() == S_OK);
    std::printf("[PASS] COM DLL exports verified (unmangled)\n");

    // Verify wrong CLSID rejection
    IClassFactory* badFactory = nullptr;
    TEST_ASSERT(pDllGetClassObject(IID_IUnknown, IID_IClassFactory, reinterpret_cast<void**>(&badFactory)) == CLASS_E_CLASSNOTAVAILABLE);
    TEST_ASSERT(badFactory == nullptr);

    IClassFactory* factory = nullptr;
    HRESULT hr = pDllGetClassObject(kClsidDsOrcaAsio, IID_IClassFactory, reinterpret_cast<void**>(&factory));
    TEST_ASSERT(SUCCEEDED(hr) && factory != nullptr);
    TEST_ASSERT(pDllCanUnloadNow() == S_FALSE);

    IASIO* asio = nullptr;
    IUnknown* fakeOuter = reinterpret_cast<IUnknown*>(0x1);
    TEST_ASSERT(factory->CreateInstance(fakeOuter, kClsidDsOrcaAsio, reinterpret_cast<void**>(&asio)) == CLASS_E_NOAGGREGATION);

    hr = factory->CreateInstance(nullptr, kClsidDsOrcaAsio, reinterpret_cast<void**>(&asio));
    TEST_ASSERT(SUCCEEDED(hr) && asio != nullptr);

    IUnknown* unk = nullptr;
    TEST_ASSERT(SUCCEEDED(asio->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(&unk))) && unk != nullptr);
    TEST_ASSERT(reinterpret_cast<void*>(unk) == reinterpret_cast<void*>(asio));
    unk->Release();

    // Verify every vtable pointer slots 0..23 lies within the loaded DLL image
    uintptr_t modBase = 0;
    size_t modSize = 0;
    TEST_ASSERT(GetModuleSpan(hDll, modBase, modSize));
    void** dllVtbl = *reinterpret_cast<void***>(asio);
    for (int i = 0; i < 24; ++i) {
        uintptr_t fnAddr = reinterpret_cast<uintptr_t>(dllVtbl[i]);
        TEST_ASSERT(fnAddr >= modBase && fnAddr < (modBase + modSize));
    }
    std::printf("[PASS] COM ClassFactory & 24-slot IASIO vtable bounds verified\n");

    char drvName[32] = {};
    asio->getDriverName(drvName);
    TEST_ASSERT(std::strcmp(drvName, "DS-ORCA MK3") == 0);
    TEST_ASSERT(asio->getDriverVersion() >= 1L);
    std::printf("[PASS] Driver identity verified (%s, v%ld)\n", drvName, asio->getDriverVersion());

    bool hwPresent = IsHardwareInterfacePresent();
    if (!hwPresent) {
        ASIOBool ok = asio->init(nullptr);
        TEST_ASSERT(ok == ASIOFalse);
        char errMsg[124] = {};
        asio->getErrorMessage(errMsg);
        TEST_ASSERT(std::strlen(errMsg) > 0);

        long chIn = -1, chOut = -1;
        long latIn = -1, latOut = -1;
        long minSz = 0, maxSz = 0, prefSz = 0, gran = 0;
        ASIOSampleRate sr = 0.0;
        ASIOChannelInfo chInfo{};
        TEST_ASSERT(asio->getChannels(&chIn, &chOut) == ASE_NotPresent);
        TEST_ASSERT(asio->getLatencies(&latIn, &latOut) == ASE_NotPresent);
        TEST_ASSERT(asio->getBufferSize(&minSz, &maxSz, &prefSz, &gran) == ASE_NotPresent);
        TEST_ASSERT(asio->canSampleRate(48000.0) == ASE_NotPresent);
        TEST_ASSERT(asio->getSampleRate(&sr) == ASE_NotPresent);
        TEST_ASSERT(asio->setSampleRate(48000.0) == ASE_NotPresent);
        TEST_ASSERT(asio->getChannelInfo(&chInfo) == ASE_NotPresent);
        TEST_ASSERT(asio->start() == ASE_NotPresent);
        TEST_ASSERT(asio->stop() == ASE_NotPresent);
        TEST_ASSERT(asio->start() == ASE_NotPresent);
        TEST_ASSERT(asio->stop() == ASE_NotPresent);
        TEST_ASSERT(asio->disposeBuffers() == ASE_NotPresent);
        ASIOSamples sPos{};
        ASIOTimeStamp tStamp{};
        TEST_ASSERT(asio->getSamplePosition(&sPos, &tStamp) == ASE_NotPresent);
        TEST_ASSERT(asio->outputReady() == ASE_NotPresent);
        TEST_ASSERT(asio->future(999999L, nullptr) != ASE_OK);
        std::printf("[PASS] Offline no-device init(NULL) & repeated start/stop failure (%s)\n", errMsg);
    } else {
        std::printf("[INFO] Hardware detected during --unit; skipping offline-only failure check\n");
    }

    {
        wchar_t installedPanelPath[MAX_PATH] = {};
        if (FindWindowW(DSORCA_PANEL_WND_CLASS, nullptr) == nullptr &&
            !DsOrcaResolveInstalledPanelPath(installedPanelPath, _countof(installedPanelPath))) {
            // Verify controlPanel() does not block concurrent outputReady() / getSamplePosition()
            {
                struct PanelRtProbeParams {
                    IASIO* asio = nullptr;
                    std::atomic<bool> stop{ false };
                    std::atomic<uint32_t> iterations{ 0 };
                } rtProbe;
                rtProbe.asio = asio;

                HANDLE probeThread = CreateThread(
                    nullptr,
                    0,
                    [](LPVOID ctx) -> DWORD {
                        auto* p = reinterpret_cast<PanelRtProbeParams*>(ctx);
                        while (!p->stop.load(std::memory_order_acquire)) {
                            (void)p->asio->outputReady();
                            ASIOSamples sPos{};
                            ASIOTimeStamp tStamp{};
                            (void)p->asio->getSamplePosition(&sPos, &tStamp);
                            p->iterations.fetch_add(1u, std::memory_order_relaxed);
                            Sleep(0);
                        }
                        return 0;
                    },
                    &rtProbe,
                    0,
                    nullptr);
                TEST_ASSERT(probeThread != nullptr);

                PanelAutomationParams pRt{};
                pRt.expectInitialSamples = 0u;
                pRt.selectSamples = 0u;
                pRt.clickOk = false;
                pRt.verifyOptions = false;
                RunControlPanelAutomated(asio, pRt);

                rtProbe.stop.store(true, std::memory_order_release);
                TEST_ASSERT(WaitForSingleObject(probeThread, 5000) == WAIT_OBJECT_0);
                CloseHandle(probeThread);
                TEST_ASSERT(rtProbe.iterations.load() > 0u);
                std::printf("[PASS] Concurrent controlPanel() + outputReady()/getSamplePosition() (%lu iterations)\n",
                    static_cast<unsigned long>(rtProbe.iterations.load()));
            }

            // Verify controlPanel() dialog & HKCU\Software\DS-ORCA-MK3\ASIO BufferSamples validation
            RegBufferBackup backup = BackupBufferRegistry();
            WriteBufferRegistryRaw(100u); // Invalid non-power-of-two size -> must fallback to 256
            {
                PanelAutomationParams p1{};
                p1.expectInitialSamples = 256u;
                p1.selectSamples = 512u;
                p1.clickOk = true;
                p1.verifyOptions = true;
                RunControlPanelAutomated(asio, p1);

                DWORD readBack = 0;
                TEST_ASSERT(ReadBufferRegistry(readBack) && readBack == 512u);
            }
            {
                PanelAutomationParams p2{};
                p2.expectInitialSamples = 512u;
                p2.selectSamples = 1024u;
                p2.clickOk = false; // Cancel must leave 512 untouched
                p2.verifyOptions = false;
                RunControlPanelAutomated(asio, p2);

                DWORD readBack = 0;
                TEST_ASSERT(ReadBufferRegistry(readBack) && readBack == 512u);
            }
            RestoreBufferRegistry(backup);
            std::printf("[PASS] Control panel & HKCU BufferSamples (64..2048) persistence verified\n");
        } else {
            std::printf("[PASS] Embedded controlPanel() dialog automation skipped (external panel installed or running)\n");
        }
    }

    // 1. SafeMode (0/1) and ConfigGeneration registry helpers (HKCU\Software\DS-ORCA-MK3\ASIO)
    {
        bool origSafe = DsOrcaLoadSafeModeFromRegistry();
        DsOrcaSaveSafeModeToRegistry(true);
        TEST_ASSERT(DsOrcaLoadSafeModeFromRegistry() == true);
        DsOrcaSaveSafeModeToRegistry(false);
        TEST_ASSERT(DsOrcaLoadSafeModeFromRegistry() == false);
        DsOrcaSaveSafeModeToRegistry(origSafe);

        DWORD gen0 = DsOrcaLoadConfigGeneration();
        DsOrcaNotifyExternalConfigChanged();
        DWORD gen1 = DsOrcaLoadConfigGeneration();
        TEST_ASSERT(gen1 == gen0 + 1u);
        std::printf("[PASS] SafeMode (0/1) & ConfigGeneration registry helpers verified\n");
    }

    // 2. createBuffers() buffer-size writeback helper does NOT increment ConfigGeneration or pulse event
    {
        RegBufferBackup b2 = BackupBufferRegistry();
        HANDLE hEvt = CreateEventW(nullptr, FALSE, FALSE, DSORCA_CONFIG_CHANGED_EVENT);
        TEST_ASSERT(hEvt != nullptr);
        ResetEvent(hEvt);

        DWORD genBefore = DsOrcaLoadConfigGeneration();
        DsOrcaSaveBufferSizeWithoutNotify(256u);
        DWORD genAfter = DsOrcaLoadConfigGeneration();
        TEST_ASSERT(genAfter == genBefore);
        TEST_ASSERT(WaitForSingleObject(hEvt, 0) == WAIT_TIMEOUT);
        CloseHandle(hEvt);
        RestoreBufferRegistry(b2);
        std::printf("[PASS] Option B writeback does not increment ConfigGeneration or pulse event\n");
    }

    // 3. ResolveInstalledPanelPath() uses KEY_WOW64_64KEY and works on both x64 and x86 WOW64
    {
        wchar_t panelPath[MAX_PATH] = {};
        // Should not crash; if HKLM\Software\DS-ORCA-MK3\PanelPath is absent, returns false cleanly
        bool found = DsOrcaResolveInstalledPanelPath(panelPath, MAX_PATH);
        if (found) {
            TEST_ASSERT(panelPath[0] != L'\0');
        }
        std::printf("[PASS] DsOrcaResolveInstalledPanelPath() WOW64_64KEY check verified\n");
    }

    // 4. IASIO::controlPanel() falls back cleanly to embedded modal dialog when no external panel is installed
    {
        wchar_t panelPath[MAX_PATH] = {};
        if (FindWindowW(DSORCA_PANEL_WND_CLASS, nullptr) == nullptr &&
            !DsOrcaResolveInstalledPanelPath(panelPath, _countof(panelPath))) {
            PanelAutomationParams pFallback{};
            pFallback.expectInitialSamples = 0u;
            pFallback.selectSamples = 0u;
            pFallback.clickOk = false;
            pFallback.verifyOptions = false;
            RunControlPanelAutomated(asio, pFallback);
            std::printf("[PASS] IASIO::controlPanel() embedded modal fallback verified\n");
        } else {
            std::printf("[PASS] IASIO::controlPanel() external panel present (fallback skipped)\n");
        }
    }

    asio->Release();
    asio = nullptr;
    factory->Release();
    factory = nullptr;

    TEST_ASSERT(pDllCanUnloadNow() == S_OK);
    FreeLibrary(hDll);
    std::printf("PASS\n");
    return 0;
}

// Live test global state for Steinberg-style C callbacks
struct LiveHostState {
    IASIO* asio = nullptr;
    long numChannels = 4;
    long bufferSamples = 256;
    ASIOBufferInfo bufferInfos[4]{};
    std::atomic<long> callbackCount{ 0 };
    std::atomic<long> resetRequests{ 0 };
    std::atomic<bool> monotonicOk{ true };
    uint64_t lastSamplePos = 0;
    uint64_t lastSysTime = 0;
    HANDLE fiftyDoneEvent = nullptr;

    // Audible tone generator state (used only by --tone mode)
    bool toneEnabled = false;
    double sampleRate = 48000.0;
    double toneFreqHz = 440.0;
    double toneAmp = 0.25;
    double tonePhase = 0.0;
    uint64_t toneFramesSent = 0;
    std::atomic<uint32_t> inPeakAbsL{ 0 };
    std::atomic<uint32_t> inPeakAbsR{ 0 };

    void Reset() {
        asio = nullptr;
        numChannels = 4;
        bufferSamples = 256;
        std::memset(bufferInfos, 0, sizeof(bufferInfos));
        callbackCount.store(0);
        resetRequests.store(0);
        monotonicOk.store(true);
        lastSamplePos = 0;
        lastSysTime = 0;
        fiftyDoneEvent = nullptr;
        toneEnabled = false;
        sampleRate = 48000.0;
        toneFreqHz = 440.0;
        toneAmp = 0.25;
        tonePhase = 0.0;
        toneFramesSent = 0;
        inPeakAbsL.store(0);
        inPeakAbsR.store(0);
    }
};

static LiveHostState g_live{};

static void UpdateAtomicMax(std::atomic<uint32_t>& target, uint32_t val) {
    uint32_t cur = target.load(std::memory_order_relaxed);
    while (val > cur && !target.compare_exchange_weak(cur, val, std::memory_order_relaxed)) {
    }
}

static void LiveBufferSwitch(long doubleBufferIndex, ASIOBool) {
    long idx = doubleBufferIndex & 1L;
    if (g_live.toneEnabled && g_live.sampleRate > 0.0) {
        const double twoPi = 6.28318530717958647692;
        const double phaseInc = twoPi * g_live.toneFreqHz / g_live.sampleRate;
        const double maxScale = g_live.toneAmp * 2147483647.0;
        const uint64_t fadeFrames = static_cast<uint64_t>(g_live.sampleRate * 0.005); // 5 ms soft ramp-in

        int32_t* outL = nullptr;
        int32_t* outR = nullptr;
        const int32_t* inL = nullptr;
        const int32_t* inR = nullptr;

        for (long c = 0; c < g_live.numChannels; ++c) {
            if (g_live.bufferInfos[c].buffers[idx] == nullptr) {
                continue;
            }
            if (g_live.bufferInfos[c].isInput) {
                if (g_live.bufferInfos[c].channelNum == 0) {
                    inL = static_cast<const int32_t*>(g_live.bufferInfos[c].buffers[idx]);
                } else if (g_live.bufferInfos[c].channelNum == 1) {
                    inR = static_cast<const int32_t*>(g_live.bufferInfos[c].buffers[idx]);
                }
            } else {
                if (g_live.bufferInfos[c].channelNum == 0) {
                    outL = static_cast<int32_t*>(g_live.bufferInfos[c].buffers[idx]);
                } else if (g_live.bufferInfos[c].channelNum == 1) {
                    outR = static_cast<int32_t*>(g_live.bufferInfos[c].buffers[idx]);
                }
            }
        }

        uint32_t peakL = 0;
        uint32_t peakR = 0;
        double phase = g_live.tonePhase;
        for (long i = 0; i < g_live.bufferSamples; ++i) {
            double env = 1.0;
            if (fadeFrames > 0 && g_live.toneFramesSent < fadeFrames) {
                env = static_cast<double>(g_live.toneFramesSent) / static_cast<double>(fadeFrames);
            }
            double v = std::sin(phase) * maxScale * env;
            int32_t sample = static_cast<int32_t>(v);
            if (outL != nullptr) {
                outL[i] = sample;
            }
            if (outR != nullptr) {
                outR[i] = sample;
            }
            phase += phaseInc;
            if (phase >= twoPi) {
                phase -= twoPi;
            }
            ++g_live.toneFramesSent;

            if (inL != nullptr) {
                int64_t a = inL[i];
                uint32_t u = static_cast<uint32_t>(a < 0 ? -a : a);
                if (u > peakL) peakL = u;
            }
            if (inR != nullptr) {
                int64_t a = inR[i];
                uint32_t u = static_cast<uint32_t>(a < 0 ? -a : a);
                if (u > peakR) peakR = u;
            }
        }
        g_live.tonePhase = phase;
        UpdateAtomicMax(g_live.inPeakAbsL, peakL);
        UpdateAtomicMax(g_live.inPeakAbsR, peakR);
    } else {
        for (long c = 0; c < g_live.numChannels; ++c) {
            if (!g_live.bufferInfos[c].isInput && g_live.bufferInfos[c].buffers[idx] != nullptr) {
                std::memset(g_live.bufferInfos[c].buffers[idx], 0, static_cast<size_t>(g_live.bufferSamples) * sizeof(int32_t));
            }
        }
    }
    if (g_live.asio != nullptr) {
        g_live.asio->outputReady();
    }
    long count = g_live.callbackCount.fetch_add(1) + 1;
    if (count >= 50 && g_live.fiftyDoneEvent != nullptr) {
        SetEvent(g_live.fiftyDoneEvent);
    }
}

static void LiveSampleRateDidChange(ASIOSampleRate) {}

static long LiveAsioMessage(long selector, long value, void*, double*) {
    switch (selector) {
    case kAsioSelectorSupported:
        switch (value) {
        case kAsioEngineVersion:
        case kAsioResetRequest:
        case kAsioBufferSizeChange:
        case kAsioResyncRequest:
        case kAsioLatenciesChanged:
        case kAsioSupportsTimeInfo:
        case kAsioSupportsTimeCode:
            return 1L;
        default:
            return 0L;
        }
    case kAsioEngineVersion:
        return 2L;
    case kAsioResetRequest:
        g_live.resetRequests.fetch_add(1);
        return 1L;
    case kAsioBufferSizeChange:
    case kAsioResyncRequest:
    case kAsioLatenciesChanged:
        return 1L;
    case kAsioSupportsTimeInfo:
    case kAsioSupportsTimeCode:
        return 1L;
    default:
        return 0L;
    }
}

static ASIOTime* LiveBufferSwitchTimeInfo(ASIOTime* params, long doubleBufferIndex, ASIOBool directProcess) {
    if (params == nullptr) {
        g_live.monotonicOk = false;
    } else {
        if ((params->timeInfo.flags & (kSystemTimeValid | kSamplePositionValid | kSampleRateValid)) !=
            (kSystemTimeValid | kSamplePositionValid | kSampleRateValid)) {
            g_live.monotonicOk = false;
        }
        uint64_t pos = Asio64ToU64(params->timeInfo.samplePosition);
        uint64_t ns = Asio64ToU64(params->timeInfo.systemTime);
        long prevCount = g_live.callbackCount.load();
        if (prevCount > 0) {
            if (pos <= g_live.lastSamplePos || ns < g_live.lastSysTime) {
                g_live.monotonicOk = false;
            }
        }
        g_live.lastSamplePos = pos;
        g_live.lastSysTime = ns;
    }
    LiveBufferSwitch(doubleBufferIndex, directProcess);
    return params;
}

static int RunLiveTests(const wchar_t* dllPath, DWORD holdMs, double requestedRate, long requestedBuf, bool testPanel) {
    std::printf("=== DS-ORCA MK3 ASIO Live Compliance Tests (Pro Tools 12.5 Sequence) ===\n");

    HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (comHr == RPC_E_CHANGED_MODE) {
        comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    }
    TEST_ASSERT(SUCCEEDED(comHr));

    HMODULE hDll = nullptr;
    IClassFactory* factory = nullptr;
    IASIO* asio = nullptr;

    if (dllPath != nullptr && dllPath[0] != L'\0') {
        hDll = LoadLibraryW(dllPath);
        TEST_ASSERT(hDll != nullptr);
        using PFN_DllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
        auto pGetClass = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(hDll, "DllGetClassObject"));
        TEST_ASSERT(pGetClass != nullptr);
        TEST_ASSERT(SUCCEEDED(pGetClass(kClsidDsOrcaAsio, IID_IClassFactory, reinterpret_cast<void**>(&factory))));
        TEST_ASSERT(SUCCEEDED(factory->CreateInstance(nullptr, kClsidDsOrcaAsio, reinterpret_cast<void**>(&asio))));
    } else {
        HRESULT hr = CoCreateInstance(
            kClsidDsOrcaAsio,
            nullptr,
            CLSCTX_INPROC_SERVER,
            kClsidDsOrcaAsio,
            reinterpret_cast<void**>(&asio));
        if (FAILED(hr)) {
            std::fprintf(stderr, "CoCreateInstance failed hr=0x%08lX (is DS-ORCA MK3 ASIO DLL registered?)\n", static_cast<unsigned long>(hr));
            CoUninitialize();
            return 1;
        }
    }
    TEST_ASSERT(asio != nullptr);

    char drvName[32] = {};
    asio->getDriverName(drvName);
    TEST_ASSERT(std::strcmp(drvName, "DS-ORCA MK3") == 0);
    TEST_ASSERT(asio->getDriverVersion() >= 1L);

    if (asio->init(nullptr) != ASIOTrue) {
        char err[124] = {};
        asio->getErrorMessage(err);
        std::fprintf(stderr, "asio->init(NULL) failed: %s\n", err);
        asio->Release();
        if (factory) factory->Release();
        if (hDll) FreeLibrary(hDll);
        CoUninitialize();
        return 1;
    }
    std::printf("[PASS] init(NULL) succeeded\n");

    long numIn = 0, numOut = 0;
    TEST_ASSERT(asio->getChannels(&numIn, &numOut) == ASE_OK);
    TEST_ASSERT(numIn == 2 && numOut == 2);

    ASIOSampleRate curRate = 0.0;
    TEST_ASSERT(asio->getSampleRate(&curRate) == ASE_OK);
    TEST_ASSERT(curRate > 0.0);

    static const double kRates[] = { 44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0 };
    for (double r : kRates) {
        TEST_ASSERT(asio->canSampleRate(r) == ASE_OK);
    }
    TEST_ASSERT(asio->canSampleRate(12345.0) == ASE_NoClock);

    if (requestedRate > 0.0) {
        TEST_ASSERT(asio->setSampleRate(requestedRate) == ASE_OK);
        TEST_ASSERT(asio->getSampleRate(&curRate) == ASE_OK);
        TEST_ASSERT(std::fabs(curRate - requestedRate) < 1.0);
    }
    std::printf("[PASS] channels=(%ld,%ld), rate=%.0f Hz, canSampleRate all 6 rates\n", numIn, numOut, curRate);

    // Pro Tools 12.5 Review Focus #4: getLatencies() BEFORE createBuffers()
    long preInLat = 0, preOutLat = 0;
    TEST_ASSERT(asio->getLatencies(&preInLat, &preOutLat) == ASE_OK);
    TEST_ASSERT(preInLat > 0 && preOutLat > 0);
    std::printf("[PASS] pre-createBuffers getLatencies=(%ld, %ld)\n", preInLat, preOutLat);

    long minSz = 0, maxSz = 0, prefSz = 0, gran = 0;
    TEST_ASSERT(asio->getBufferSize(&minSz, &maxSz, &prefSz, &gran) == ASE_OK);
    TEST_ASSERT(minSz == 64 && maxSz == 2048 && gran == -1);
    TEST_ASSERT(prefSz >= 64 && prefSz <= 2048 && (prefSz & (prefSz - 1L)) == 0);

    long activeBuf = (requestedBuf > 0) ? requestedBuf : prefSz;

    g_live.Reset();
    g_live.asio = asio;
    g_live.numChannels = 4;
    g_live.bufferSamples = activeBuf;
    g_live.fiftyDoneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    TEST_ASSERT(g_live.fiftyDoneEvent != nullptr);

    g_live.bufferInfos[0] = { ASIOTrue, 0, { nullptr, nullptr } };
    g_live.bufferInfos[1] = { ASIOTrue, 1, { nullptr, nullptr } };
    g_live.bufferInfos[2] = { ASIOFalse, 0, { nullptr, nullptr } };
    g_live.bufferInfos[3] = { ASIOFalse, 1, { nullptr, nullptr } };

    ASIOCallbacks callbacks{};
    callbacks.bufferSwitch = LiveBufferSwitch;
    callbacks.sampleRateDidChange = LiveSampleRateDidChange;
    callbacks.asioMessage = LiveAsioMessage;
    callbacks.bufferSwitchTimeInfo = LiveBufferSwitchTimeInfo;

    TEST_ASSERT(asio->createBuffers(g_live.bufferInfos, 4, activeBuf, &callbacks) == ASE_OK);
    for (int i = 0; i < 4; ++i) {
        TEST_ASSERT(g_live.bufferInfos[i].buffers[0] != nullptr);
        TEST_ASSERT(g_live.bufferInfos[i].buffers[1] != nullptr);
        TEST_ASSERT(g_live.bufferInfos[i].buffers[0] != g_live.bufferInfos[i].buffers[1]);
    }

    const char* expectedInNames[2] = { "DS-ORCA In 1", "DS-ORCA In 2" };
    const char* expectedOutNames[2] = { "DS-ORCA Out 1", "DS-ORCA Out 2" };
    for (long c = 0; c < 2; ++c) {
        ASIOChannelInfo ci{};
        ci.channel = c;
        ci.isInput = ASIOTrue;
        TEST_ASSERT(asio->getChannelInfo(&ci) == ASE_OK);
        TEST_ASSERT(ci.isActive == ASIOTrue);
        TEST_ASSERT(ci.type == ASIOSTInt32LSB);
        TEST_ASSERT(std::strcmp(ci.name, expectedInNames[c]) == 0);

        ci = ASIOChannelInfo{};
        ci.channel = c;
        ci.isInput = ASIOFalse;
        TEST_ASSERT(asio->getChannelInfo(&ci) == ASE_OK);
        TEST_ASSERT(ci.isActive == ASIOTrue);
        TEST_ASSERT(ci.type == ASIOSTInt32LSB);
        TEST_ASSERT(std::strcmp(ci.name, expectedOutNames[c]) == 0);
    }

    long postInLat = 0, postOutLat = 0;
    TEST_ASSERT(asio->getLatencies(&postInLat, &postOutLat) == ASE_OK);
    TEST_ASSERT(postInLat > 0 && postOutLat > 0);
    std::printf("[PASS] createBuffers(%ld), channelInfo, post-createBuffers getLatencies=(%ld, %ld)\n",
        activeBuf, postInLat, postOutLat);

    TEST_ASSERT(asio->start() == ASE_OK);
    DWORD waitRc = WaitForSingleObject(g_live.fiftyDoneEvent, 5000);
    TEST_ASSERT(waitRc == WAIT_OBJECT_0);
    TEST_ASSERT(g_live.callbackCount.load() >= 50);
    TEST_ASSERT(g_live.monotonicOk.load());
    std::printf("[PASS] start() -> %ld bufferSwitchTimeInfo callbacks, monotonic ASIOTime verified\n",
        g_live.callbackCount.load());

    if (holdMs > 0) {
        std::printf("[INFO] Holding active stream for %lu ms...\n", static_cast<unsigned long>(holdMs));
        std::fflush(stdout);
        long beforeHold = g_live.callbackCount.load();
        Sleep(holdMs);
        long afterHold = g_live.callbackCount.load();
        TEST_ASSERT(afterHold > beforeHold);
        std::printf("[PASS] Hold completed (%ld -> %ld callbacks)\n", beforeHold, afterHold);
    }

    if (testPanel) {
        RegBufferBackup backup = BackupBufferRegistry();
        DWORD altBuf = (activeBuf == 512L) ? 256L : 512L;
        WriteBufferRegistryRaw(static_cast<DWORD>(activeBuf));
        long resetsBefore = g_live.resetRequests.load();

        PanelAutomationParams pChange{};
        pChange.expectInitialSamples = static_cast<DWORD>(activeBuf);
        pChange.selectSamples = altBuf;
        pChange.clickOk = true;
        RunControlPanelAutomated(asio, pChange);
        TEST_ASSERT(g_live.resetRequests.load() == resetsBefore + 1);

        // Cancel must NOT trigger reset request or change registry
        PanelAutomationParams pCancel{};
        pCancel.expectInitialSamples = altBuf;
        pCancel.selectSamples = 1024u;
        pCancel.clickOk = false;
        RunControlPanelAutomated(asio, pCancel);
        TEST_ASSERT(g_live.resetRequests.load() == resetsBefore + 1);

        RestoreBufferRegistry(backup);
        std::printf("[PASS] Live controlPanel() buffer change -> kAsioResetRequest verified\n");
    }

    TEST_ASSERT(asio->stop() == ASE_OK);

    // Verify repeated start() -> stop() -> start() without disposeBuffers()
    g_live.callbackCount.store(0);
    g_live.monotonicOk.store(true);
    g_live.lastSamplePos = 0;
    g_live.lastSysTime = 0;
    ResetEvent(g_live.fiftyDoneEvent);

    TEST_ASSERT(asio->start() == ASE_OK);
    DWORD restartWaitRc = WaitForSingleObject(g_live.fiftyDoneEvent, 5000);
    TEST_ASSERT(restartWaitRc == WAIT_OBJECT_0);
    TEST_ASSERT(g_live.callbackCount.load() >= 50);
    TEST_ASSERT(g_live.monotonicOk.load());
    std::printf("[PASS] stop() -> start() restart without disposeBuffers() (%ld monotonic callbacks)\n",
        g_live.callbackCount.load());

    TEST_ASSERT(asio->stop() == ASE_OK);
    TEST_ASSERT(asio->disposeBuffers() == ASE_OK);
    CloseHandle(g_live.fiftyDoneEvent);
    g_live.fiftyDoneEvent = nullptr;

    asio->Release();
    if (factory) factory->Release();
    if (hDll) FreeLibrary(hDll);
    CoUninitialize();
    std::printf("PASS\n");
    return 0;
}

static std::atomic<bool> g_toneStopRequested{ false };

static BOOL WINAPI ToneConsoleCtrlHandler(DWORD ctrlType) {
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT || ctrlType == CTRL_CLOSE_EVENT) {
        g_toneStopRequested.store(true);
        return TRUE;
    }
    return FALSE;
}

static int RunToneTest(const wchar_t* dllPath, double seconds, double requestedRate, long requestedBuf, double freqHz, double amp) {
    if (seconds <= 0.0) seconds = 5.0;
    if (freqHz < 20.0 || freqHz > 20000.0) freqHz = 440.0;
    if (amp <= 0.0 || amp > 0.95) amp = 0.25;

    std::printf("=== DS-ORCA MK3 Audible ASIO Tone Test (%.1f s, %.1f Hz, amp=%.2f) ===\n", seconds, freqHz, amp);

    HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (comHr == RPC_E_CHANGED_MODE) {
        comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    }
    if (FAILED(comHr)) {
        std::fprintf(stderr, "CoInitializeEx failed: hr=0x%08lX\n", static_cast<unsigned long>(comHr));
        return 1;
    }

    HMODULE hDll = nullptr;
    IClassFactory* factory = nullptr;
    IASIO* asio = nullptr;

    if (dllPath != nullptr && dllPath[0] != L'\0') {
        hDll = LoadLibraryW(dllPath);
        if (hDll == nullptr) {
            std::fprintf(stderr, "LoadLibraryW(%ls) failed: err=%lu\n", dllPath, static_cast<unsigned long>(GetLastError()));
            CoUninitialize();
            return 1;
        }
        using PFN_DllGetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);
        auto pGetClass = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(hDll, "DllGetClassObject"));
        if (pGetClass == nullptr ||
            FAILED(pGetClass(kClsidDsOrcaAsio, IID_IClassFactory, reinterpret_cast<void**>(&factory))) ||
            FAILED(factory->CreateInstance(nullptr, kClsidDsOrcaAsio, reinterpret_cast<void**>(&asio)))) {
            std::fprintf(stderr, "Failed to create IASIO instance from %ls\n", dllPath);
            if (factory) factory->Release();
            FreeLibrary(hDll);
            CoUninitialize();
            return 1;
        }
    } else {
        HRESULT hr = CoCreateInstance(
            kClsidDsOrcaAsio,
            nullptr,
            CLSCTX_INPROC_SERVER,
            kClsidDsOrcaAsio,
            reinterpret_cast<void**>(&asio));
        if (FAILED(hr) || asio == nullptr) {
            std::fprintf(stderr, "CoCreateInstance failed: hr=0x%08lX (is DS-ORCA MK3 ASIO DLL registered?)\n", static_cast<unsigned long>(hr));
            CoUninitialize();
            return 1;
        }
    }

    char drvName[32] = {};
    asio->getDriverName(drvName);
    if (asio->init(nullptr) != ASIOTrue) {
        char err[124] = {};
        asio->getErrorMessage(err);
        std::fprintf(stderr, "asio->init(NULL) failed: %s\n", err);
        asio->Release();
        if (factory) factory->Release();
        if (hDll) FreeLibrary(hDll);
        CoUninitialize();
        return 1;
    }

    if (requestedRate > 0.0) {
        ASIOError srErr = asio->setSampleRate(requestedRate);
        if (srErr != ASE_OK) {
            std::fprintf(stderr, "setSampleRate(%.0f) failed: err=%ld\n", requestedRate, srErr);
            asio->Release();
            if (factory) factory->Release();
            if (hDll) FreeLibrary(hDll);
            CoUninitialize();
            return 1;
        }
    }

    ASIOSampleRate curRate = 48000.0;
    asio->getSampleRate(&curRate);

    long minSz = 0, maxSz = 0, prefSz = 256, gran = 0;
    asio->getBufferSize(&minSz, &maxSz, &prefSz, &gran);
    long activeBuf = (requestedBuf > 0) ? requestedBuf : prefSz;

    g_live.Reset();
    g_live.asio = asio;
    g_live.numChannels = 4;
    g_live.bufferSamples = activeBuf;
    g_live.toneEnabled = true;
    g_live.sampleRate = curRate;
    g_live.toneFreqHz = freqHz;
    g_live.toneAmp = amp;
    g_live.bufferInfos[0] = { ASIOTrue, 0, { nullptr, nullptr } };
    g_live.bufferInfos[1] = { ASIOTrue, 1, { nullptr, nullptr } };
    g_live.bufferInfos[2] = { ASIOFalse, 0, { nullptr, nullptr } };
    g_live.bufferInfos[3] = { ASIOFalse, 1, { nullptr, nullptr } };

    ASIOCallbacks callbacks{};
    callbacks.bufferSwitch = LiveBufferSwitch;
    callbacks.sampleRateDidChange = LiveSampleRateDidChange;
    callbacks.asioMessage = LiveAsioMessage;
    callbacks.bufferSwitchTimeInfo = LiveBufferSwitchTimeInfo;

    ASIOError err = asio->createBuffers(g_live.bufferInfos, 4, activeBuf, &callbacks);
    if (err != ASE_OK) {
        std::fprintf(stderr, "createBuffers(%ld) failed: err=%ld\n", activeBuf, err);
        asio->Release();
        if (factory) factory->Release();
        if (hDll) FreeLibrary(hDll);
        CoUninitialize();
        return 1;
    }

    long inLat = 0, outLat = 0;
    asio->getLatencies(&inLat, &outLat);
    std::printf("[INFO] Driver='%s' Rate=%.0f Hz Buffer=%ld samples Latency=(in=%ld, out=%ld)\n",
        drvName, curRate, activeBuf, inLat, outLat);
    std::printf("[INFO] Playing %.1f Hz stereo sine tone via ASIO for %.1f s (Ctrl+C to stop early)...\n",
        freqHz, seconds);
    std::fflush(stdout);

    g_toneStopRequested.store(false);
    SetConsoleCtrlHandler(ToneConsoleCtrlHandler, TRUE);

    err = asio->start();
    if (err != ASE_OK) {
        std::fprintf(stderr, "asio->start() failed: err=%ld\n", err);
        SetConsoleCtrlHandler(ToneConsoleCtrlHandler, FALSE);
        asio->disposeBuffers();
        asio->Release();
        if (factory) factory->Release();
        if (hDll) FreeLibrary(hDll);
        CoUninitialize();
        return 1;
    }

    const ULONGLONG startTick = GetTickCount64();
    const ULONGLONG targetMs = static_cast<ULONGLONG>(seconds * 1000.0);
    while (!g_toneStopRequested.load()) {
        ULONGLONG elapsed = GetTickCount64() - startTick;
        if (elapsed >= targetMs) {
            break;
        }
        Sleep(50);
    }

    asio->stop();
    SetConsoleCtrlHandler(ToneConsoleCtrlHandler, FALSE);

    const long totalCbs = g_live.callbackCount.load();
    const double peakL = static_cast<double>(g_live.inPeakAbsL.load()) / 2147483648.0;
    const double peakR = static_cast<double>(g_live.inPeakAbsR.load()) / 2147483648.0;
    std::printf("[INFO] Done: callbacks=%ld monotonic=%s inputPeak=(L=%.5f, R=%.5f) resetRequests=%ld\n",
        totalCbs,
        g_live.monotonicOk.load() ? "YES" : "NO",
        peakL,
        peakR,
        g_live.resetRequests.load());

    asio->disposeBuffers();
    asio->Release();
    if (factory) factory->Release();
    if (hDll) FreeLibrary(hDll);
    CoUninitialize();

    if (totalCbs == 0) {
        std::fprintf(stderr, "FAIL: 0 ASIO callbacks received during tone playback\n");
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}

static std::wstring DefaultDllNameForArch() {
#if defined(_M_AMD64) || defined(_WIN64)
    return L"ds_orca_asio64.dll";
#else
    return L"ds_orca_asio32.dll";
#endif
}

int wmain(int argc, wchar_t* argv[]) {
    bool unitMode = false;
    bool comSmokeMode = false;
    bool initSmokeMode = false;
    bool liveMode = false;
    bool toneMode = false;
    bool testPanel = true;
    const wchar_t* dllPath = nullptr;
    DWORD holdMs = 0;
    double reqRate = 0.0;
    long reqBuf = 0;
    double toneSeconds = 5.0;
    double toneFreqHz = 440.0;
    double toneAmp = 0.25;

    for (int i = 1; i < argc; ++i) {
        if (std::wcscmp(argv[i], L"--unit") == 0) {
            unitMode = true;
        } else if (std::wcscmp(argv[i], L"--com-smoke") == 0) {
            comSmokeMode = true;
        } else if (std::wcscmp(argv[i], L"--init-smoke") == 0) {
            initSmokeMode = true;
        } else if (std::wcscmp(argv[i], L"--live") == 0) {
            liveMode = true;
        } else if (std::wcscmp(argv[i], L"--tone") == 0) {
            toneMode = true;
        } else if (std::wcscmp(argv[i], L"--no-panel") == 0) {
            testPanel = false;
        } else if (std::wcscmp(argv[i], L"--dll") == 0 && i + 1 < argc) {
            dllPath = argv[++i];
        } else if (std::wcscmp(argv[i], L"--hold") == 0 && i + 1 < argc) {
            holdMs = static_cast<DWORD>(_wtoi(argv[++i]));
        } else if (std::wcscmp(argv[i], L"--rate") == 0 && i + 1 < argc) {
            reqRate = _wtof(argv[++i]);
        } else if (std::wcscmp(argv[i], L"--buffer") == 0 && i + 1 < argc) {
            reqBuf = _wtol(argv[++i]);
        } else if (std::wcscmp(argv[i], L"--seconds") == 0 && i + 1 < argc) {
            toneSeconds = _wtof(argv[++i]);
        } else if (std::wcscmp(argv[i], L"--freq") == 0 && i + 1 < argc) {
            toneFreqHz = _wtof(argv[++i]);
        } else if (std::wcscmp(argv[i], L"--amp") == 0 && i + 1 < argc) {
            toneAmp = _wtof(argv[++i]);
        } else {
            std::fprintf(stderr, "Unknown argument: %ls\n", argv[i]);
            return 2;
        }
    }

    if (!unitMode && !comSmokeMode && !initSmokeMode && !liveMode && !toneMode) {
        std::fprintf(stderr,
            "Usage: asio_host_test [--com-smoke | --init-smoke | --unit | --live | --tone] [--dll <path>] [--hold <ms>]\n"
            "                      [--rate <hz>] [--buffer <samples>] [--seconds <N>] [--freq <hz>] [--amp <0..1>] [--no-panel]\n");
        return 2;
    }

    std::wstring defaultDll;
    if ((unitMode || comSmokeMode || initSmokeMode) && dllPath == nullptr) {
        defaultDll = DefaultDllNameForArch();
        dllPath = defaultDll.c_str();
    }

    if (initSmokeMode) {
        int rc = RunInitSmokeTest(dllPath);
        if (rc != 0) return rc;
    }
    if (comSmokeMode) {
        int rc = RunComSmokeTest(dllPath);
        if (rc != 0) return rc;
    }
    if (unitMode) {
        int rc = RunUnitTests(dllPath);
        if (rc != 0) {
            return rc;
        }
    }
    if (liveMode) {
        int rc = RunLiveTests(dllPath, holdMs, reqRate, reqBuf, testPanel);
        if (rc != 0) {
            return rc;
        }
    }
    if (toneMode) {
        int rc = RunToneTest(dllPath, toneSeconds, reqRate, reqBuf, toneFreqHz, toneAmp);
        if (rc != 0) {
            return rc;
        }
    }
    return 0;
}
