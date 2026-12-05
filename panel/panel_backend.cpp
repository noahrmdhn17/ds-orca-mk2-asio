#include <initguid.h>
#include "panel_backend.h"

#include <setupapi.h>
#include <dbt.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

namespace {

bool EndsWithInsensitive(const wchar_t* str, const wchar_t* suffix)
{
    if (!str || !suffix) return false;
    size_t strLen = wcslen(str);
    size_t sufLen = wcslen(suffix);
    if (sufLen > strLen) return false;
    return _wcsicmp(str + (strLen - sufLen), suffix) == 0;
}

} // namespace

void DsOrcaFormatTrayTooltip(const DsOrcaPanelSnapshot& snap, wchar_t* out, size_t cch)
{
    if (!out || cch == 0) return;
    out[0] = L'\0';

    if (!snap.connected) {
        swprintf_s(out, cch, L"DS-ORCA MK3 - Disconnected");
        return;
    }

    uint32_t rate = snap.sampleRate ? snap.sampleRate : 48000u;
    if (snap.asioClientOpen) {
        const wchar_t* client = (snap.asioClientName[0] != L'\0') ? snap.asioClientName : L"Active";
        wchar_t tmp[256] = {};
        swprintf_s(tmp, L"DS-ORCA MK3 - %u Hz (%u smp) - ASIO: %s",
                   rate, snap.bufferSamples, client);
        size_t maxLen = (cch - 1 < 127) ? (cch - 1) : 127;
        wcsncpy_s(out, cch, tmp, maxLen);
        out[maxLen] = L'\0';
    } else {
        swprintf_s(out, cch, L"DS-ORCA MK3 - %u Hz - Ready", rate);
    }
}

void DsOrcaFormatLatencyText(uint32_t samples, uint32_t sampleRate, wchar_t* out, size_t cch)
{
    if (!out || cch == 0) return;
    if (sampleRate == 0) {
        swprintf_s(out, cch, L"N/A");
        return;
    }
    double ms = (static_cast<double>(samples) * 1000.0) / static_cast<double>(sampleRate);
    swprintf_s(out, cch, L"%u samples (%.2f ms)", samples, ms);
}

void DsOrcaFormatBcdRevision(uint16_t bcdDevice, wchar_t* out, size_t cch)
{
    if (!out || cch == 0) return;
    uint32_t major = (bcdDevice >> 8) & 0xFFu;
    uint32_t minor = bcdDevice & 0xFFu;
    swprintf_s(out, cch, L"v%u.%02x", major, minor);
}

bool DsOrcaParsePanelCli(int argc, wchar_t** argv, DsOrcaPanelCliOptions* out)
{
    if (!out) return false;
    out->minimized = false;
    out->exitExisting = false;
    out->selfTest = false;
    out->initialTab = -1;

    if (!argv || argc <= 0) return true;

    for (int i = 1; i < argc; ++i) {
        if (!argv[i]) continue;
        if (_wcsicmp(argv[i], L"--minimized") == 0) {
            out->minimized = true;
        } else if (_wcsicmp(argv[i], L"--exit") == 0) {
            out->exitExisting = true;
        } else if (_wcsicmp(argv[i], L"--self-test") == 0) {
            out->selfTest = true;
        } else if (_wcsicmp(argv[i], L"--tab") == 0) {
            if ((i + 1) >= argc || !argv[i + 1]) {
                return false;
            }
            const wchar_t* tab = argv[++i];
            if (_wcsicmp(tab, L"status") == 0) out->initialTab = DSORCA_TAB_STATUS;
            else if (_wcsicmp(tab, L"buffer") == 0) out->initialTab = DSORCA_TAB_BUFFER;
            else if (_wcsicmp(tab, L"volume") == 0) out->initialTab = DSORCA_TAB_ROUTING;
            else if (_wcsicmp(tab, L"info") == 0) out->initialTab = DSORCA_TAB_DIAGNOSTICS;
            else if (_wcsicmp(tab, L"about") == 0) out->initialTab = DSORCA_TAB_ABOUT;
            else return false;
        }
    }
    return true;
}

DsOrcaPanelBackend::DsOrcaPanelBackend()
    : m_ctrlHandle(INVALID_HANDLE_VALUE)
    , m_handleNotify(nullptr)
{
}

DsOrcaPanelBackend::~DsOrcaPanelBackend()
{
    Disconnect();
}

bool DsOrcaPanelBackend::EnsureConnected(HWND notifyWnd)
{
    if (m_ctrlHandle != INVALID_HANDLE_VALUE) {
        return true;
    }

    HDEVINFO devInfo = SetupDiGetClassDevsW(
        &GUID_DEVINTERFACE_DSORCA_CONTROL,
        nullptr,
        nullptr,
        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devInfo == INVALID_HANDLE_VALUE) {
        return false;
    }

    SP_DEVICE_INTERFACE_DATA ifData = {};
    ifData.cbSize = sizeof(ifData);

    for (DWORD idx = 0;
         SetupDiEnumDeviceInterfaces(devInfo, nullptr, &GUID_DEVINTERFACE_DSORCA_CONTROL, idx, &ifData);
         ++idx) {
        DWORD reqBytes = 0;
        SetupDiGetDeviceInterfaceDetailW(devInfo, &ifData, nullptr, 0, &reqBytes, nullptr);
        if (reqBytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
            continue;
        }

        BYTE* buf = static_cast<BYTE*>(calloc(1, reqBytes + 64));
        if (!buf) continue;

        auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(buf);
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        if (SetupDiGetDeviceInterfaceDetailW(devInfo, &ifData, detail, reqBytes, nullptr, nullptr)) {
            wchar_t path[512] = {};
            wcscpy_s(path, detail->DevicePath);
            if (!EndsWithInsensitive(path, DSORCA_CTRL_DEVICE_SUFFIX)) {
                wcscat_s(path, DSORCA_CTRL_DEVICE_SUFFIX);
            }

            HANDLE h = CreateFileW(
                path,
                GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                m_ctrlHandle = h;
                if (notifyWnd != nullptr) {
                    DEV_BROADCAST_HANDLE dbh = {};
                    dbh.dbch_size = sizeof(dbh);
                    dbh.dbch_devicetype = DBT_DEVTYP_HANDLE;
                    dbh.dbch_handle = m_ctrlHandle;
                    m_handleNotify = RegisterDeviceNotificationW(
                        notifyWnd, &dbh, DEVICE_NOTIFY_WINDOW_HANDLE);
                }
                bool regSafe = false;
                ReadAsioRegistrySettings(nullptr, &regSafe);
                ULONG safeVal = regSafe ? 1u : 0u;
                DWORD br = 0;
                DeviceIoControl(
                    m_ctrlHandle,
                    IOCTL_DSORCA_SET_SAFE_MODE,
                    &safeVal,
                    sizeof(safeVal),
                    nullptr,
                    0,
                    &br,
                    nullptr);
                free(buf);
                break;
            }
        }
        free(buf);
    }

    SetupDiDestroyDeviceInfoList(devInfo);
    return m_ctrlHandle != INVALID_HANDLE_VALUE;
}

void DsOrcaPanelBackend::Disconnect()
{
    if (m_handleNotify) {
        UnregisterDeviceNotification(m_handleNotify);
        m_handleNotify = nullptr;
    }
    if (m_ctrlHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(m_ctrlHandle);
        m_ctrlHandle = INVALID_HANDLE_VALUE;
    }
}

bool DsOrcaIsCtrlDisconnectError(DWORD err)
{
    return err == ERROR_DEVICE_NOT_CONNECTED ||
           err == ERROR_DEVICE_REMOVED ||
           err == ERROR_BAD_COMMAND ||
           err == ERROR_GEN_FAILURE ||
           err == ERROR_INVALID_HANDLE;
}

bool DsOrcaPanelBackend::QuerySnapshot(DsOrcaPanelSnapshot* out)
{
    if (!out) return false;
    ZeroMemory(out, sizeof(*out));

    uint32_t regBuf = DSORCA_DEFAULT_BUFFER_SAMPLES;
    bool regSafe = false;
    ReadAsioRegistrySettings(&regBuf, &regSafe);
    out->preferredBufferSamples = regBuf;
    out->safeMode = regSafe;

    if (m_ctrlHandle == INVALID_HANDLE_VALUE) {
        return false;
    }

    DSORCA_CAPS caps = {};
    DSORCA_STATUS status = {};
    DSORCA_DEVICE_INFO info = {};
    DWORD bytes = 0;

    BOOL okCaps = DeviceIoControl(m_ctrlHandle, IOCTL_DSORCA_GET_CAPS, nullptr, 0,
                                  &caps, sizeof(caps), &bytes, nullptr);
    BOOL okStatus = DeviceIoControl(m_ctrlHandle, IOCTL_DSORCA_GET_STATUS, nullptr, 0,
                                    &status, sizeof(status), &bytes, nullptr);
    BOOL okInfo = DeviceIoControl(m_ctrlHandle, IOCTL_DSORCA_GET_DEVICE_INFO, nullptr, 0,
                                  &info, sizeof(info), &bytes, nullptr);

    if (!okStatus && !okInfo) {
        DWORD err = GetLastError();
        if (DsOrcaIsCtrlDisconnectError(err)) {
            Disconnect();
        }
        return false;
    }

    out->connected = (status.connected != 0);
    out->streaming = (status.streaming != 0);
    out->sampleRate = status.sample_rate;
    out->bufferSamples = status.buffer_samples ? status.buffer_samples : regBuf;
    out->xrunCount = status.xrun_count;

    if (okCaps) {
        out->inputLatencySamples = caps.input_latency_samples;
        out->outputLatencySamples = caps.output_latency_samples;
        if (out->preferredBufferSamples == 0) {
            out->preferredBufferSamples = caps.preferred_buffer_samples;
        }
    }

    if (okInfo) {
        out->vendorId = info.vendor_id;
        out->productId = info.product_id;
        out->bcdDevice = info.bcd_device;
        out->usbSpeedHigh = (info.usb_speed_high != 0);
        out->driverVersionPacked = info.driver_version_packed;
        out->safeMode = (info.safe_mode_enabled != 0);
        out->asioClientOpen = (info.asio_client_open != 0);
        out->asioStreaming = (info.asio_streaming != 0);
        out->asioClientPid = info.asio_client_pid;
        out->asioClientBits = info.asio_client_bits;
        out->wavertRenderActive = (info.wavert_render_active != 0);
        out->wavertCaptureActive = (info.wavert_capture_active != 0);
        wcsncpy_s(out->manufacturer, info.manufacturer, _TRUNCATE);
        wcsncpy_s(out->product, info.product, _TRUNCATE);
        wcsncpy_s(out->serialNumber, info.serial_number, _TRUNCATE);
        wcsncpy_s(out->asioClientName, info.asio_client_name, _TRUNCATE);
    }

    if (out->connected) {
        uint32_t asioBuf = out->asioClientOpen ? out->bufferSamples : out->preferredBufferSamples;
        out->inputLatencySamples += asioBuf;
        out->outputLatencySamples += asioBuf;
    }

    return true;
}

bool DsOrcaPanelBackend::ApplyBufferSize(uint32_t bufferSamples)
{
    uint32_t curBuf = DSORCA_DEFAULT_BUFFER_SAMPLES;
    bool curSafe = false;
    ReadAsioRegistrySettings(&curBuf, &curSafe);
    if (!WriteAsioRegistrySettings(bufferSamples, curSafe)) {
        return false;
    }
    SignalConfigChangedEvent();
    return true;
}

bool DsOrcaPanelBackend::ApplySafeMode(bool enabled)
{
    uint32_t curBuf = DSORCA_DEFAULT_BUFFER_SAMPLES;
    bool curSafe = false;
    ReadAsioRegistrySettings(&curBuf, &curSafe);
    bool ok = WriteAsioRegistrySettings(curBuf, enabled);

    if (m_ctrlHandle != INVALID_HANDLE_VALUE) {
        DSORCA_SAFE_MODE_REQ req = {};
        req.safe_mode_enabled = enabled ? 1u : 0u;
        DWORD bytes = 0;
        DeviceIoControl(m_ctrlHandle, IOCTL_DSORCA_SET_SAFE_MODE,
                        &req, sizeof(req), nullptr, 0, &bytes, nullptr);
    }

    SignalConfigChangedEvent();
    return ok;
}

bool DsOrcaPanelBackend::ResetXruns()
{
    if (m_ctrlHandle == INVALID_HANDLE_VALUE) return false;
    DWORD bytes = 0;
    return DeviceIoControl(m_ctrlHandle, IOCTL_DSORCA_RESET_XRUNS,
                           nullptr, 0, nullptr, 0, &bytes, nullptr) != FALSE;
}

void DsOrcaPanelBackend::ReadAsioRegistrySettings(uint32_t* outBufferSamples, bool* outSafeMode)
{
    uint32_t buf = DSORCA_DEFAULT_BUFFER_SAMPLES;
    bool safe = false;

    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, DSORCA_ASIO_REG_PATH, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD val = 0;
        DWORD cb = sizeof(val);
        DWORD type = 0;
        if (RegQueryValueExW(hKey, DSORCA_ASIO_VAL_BUFFER, nullptr, &type,
                             reinterpret_cast<BYTE*>(&val), &cb) == ERROR_SUCCESS &&
            type == REG_DWORD &&
            val >= DSORCA_MIN_BUFFER_SAMPLES && val <= DSORCA_MAX_BUFFER_SAMPLES) {
            buf = val;
        }
        cb = sizeof(val);
        if (RegQueryValueExW(hKey, DSORCA_ASIO_VAL_SAFE_MODE, nullptr, &type,
                             reinterpret_cast<BYTE*>(&val), &cb) == ERROR_SUCCESS &&
            type == REG_DWORD) {
            safe = (val != 0);
        }
        RegCloseKey(hKey);
    }

    if (outBufferSamples) *outBufferSamples = buf;
    if (outSafeMode) *outSafeMode = safe;
}

bool DsOrcaPanelBackend::WriteAsioRegistrySettings(uint32_t bufferSamples, bool safeMode)
{
    HKEY hKey = nullptr;
    DWORD disp = 0;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, DSORCA_ASIO_REG_PATH, 0, nullptr, 0,
                        KEY_READ | KEY_WRITE, nullptr, &hKey, &disp) != ERROR_SUCCESS) {
        return false;
    }

    DWORD bufVal = bufferSamples;
    DWORD safeVal = safeMode ? 1u : 0u;
    DWORD genVal = 1u;
    DWORD cb = sizeof(genVal);
    DWORD type = 0;
    if (RegQueryValueExW(hKey, DSORCA_ASIO_VAL_CONFIG_GEN, nullptr, &type,
                         reinterpret_cast<BYTE*>(&genVal), &cb) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        genVal++;
    }

    LONG r1 = RegSetValueExW(hKey, DSORCA_ASIO_VAL_BUFFER, 0, REG_DWORD,
                             reinterpret_cast<const BYTE*>(&bufVal), sizeof(bufVal));
    LONG r2 = RegSetValueExW(hKey, DSORCA_ASIO_VAL_SAFE_MODE, 0, REG_DWORD,
                             reinterpret_cast<const BYTE*>(&safeVal), sizeof(safeVal));
    LONG r3 = RegSetValueExW(hKey, DSORCA_ASIO_VAL_CONFIG_GEN, 0, REG_DWORD,
                             reinterpret_cast<const BYTE*>(&genVal), sizeof(genVal));
    RegCloseKey(hKey);

    return (r1 == ERROR_SUCCESS && r2 == ERROR_SUCCESS && r3 == ERROR_SUCCESS);
}

void DsOrcaPanelBackend::SignalConfigChangedEvent()
{
    HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, DSORCA_CONFIG_CHANGED_EVENT);
    if (!hEvt) {
        hEvt = CreateEventW(nullptr, FALSE, FALSE, DSORCA_CONFIG_CHANGED_EVENT);
    }
    if (hEvt) {
        SetEvent(hEvt);
        CloseHandle(hEvt);
    }
}
