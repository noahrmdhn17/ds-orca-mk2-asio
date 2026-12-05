#include "asio/control_panel.h"
#include "asio/resource.h"
#include "shared/dsorca_ioctl.h"
#include "shared/dsorca_panel_ipc.h"

#include <cstdio>
#include <cwchar>

namespace {

constexpr wchar_t kSettingsRegPath[] = L"Software\\DS-ORCA-MK3\\ASIO";
constexpr wchar_t kBufferSamplesValue[] = L"BufferSamples";
constexpr UINT_PTR kRefreshTimerId = 1;
constexpr UINT kRefreshIntervalMs = 250;

constexpr uint32_t kValidBufferSizes[] = { 64u, 128u, 256u, 512u, 1024u, 2048u };

struct DialogState {
    DsOrcaControlPanelContext* ctx;
    uint32_t lastAppliedSamples;
    wchar_t prevStatus[64];
    wchar_t prevRate[64];
    wchar_t prevXruns[64];
    wchar_t prevInLat[64];
    wchar_t prevOutLat[64];
};

void SetTextIfChanged(HWND hDlg, int ctrlId, wchar_t* prevBuf, size_t prevCap, const wchar_t* newText) {
    if (std::wcscmp(prevBuf, newText) != 0) {
        wcsncpy_s(prevBuf, prevCap, newText, _TRUNCATE);
        SetDlgItemTextW(hDlg, ctrlId, newText);
    }
}

uint32_t GetSelectedComboSamples(HWND hDlg, uint32_t fallback) {
    HWND hCombo = GetDlgItem(hDlg, IDC_COMBO_BUFFERSIZE);
    if (!hCombo) {
        return fallback;
    }
    LRESULT sel = SendMessageW(hCombo, CB_GETCURSEL, 0, 0);
    if (sel == CB_ERR) {
        return fallback;
    }
    LRESULT itemData = SendMessageW(hCombo, CB_GETITEMDATA, static_cast<WPARAM>(sel), 0);
    if (itemData != CB_ERR && DsOrcaIsValidBufferSamples(static_cast<uint32_t>(itemData))) {
        return static_cast<uint32_t>(itemData);
    }
    return fallback;
}

void UpdateDialogTelemetry(HWND hDlg, DialogState* state) {
    DsOrcaPanelStatus st{};
    if (state->ctx && state->ctx->queryStatus) {
        state->ctx->queryStatus(state->ctx->userCtx, &st);
    }

    const wchar_t* statusText = L"Disconnected";
    if (st.connected) {
        statusText = st.streaming ? L"Connected (Streaming)" : L"Connected (Idle)";
    } else if (state->ctx && state->ctx->initialized) {
        statusText = L"Disconnected (Device Removed)";
    }
    SetTextIfChanged(hDlg, IDC_STATIC_STATUS, state->prevStatus, _countof(state->prevStatus), statusText);

    wchar_t rateText[64] = L"N/A";
    wchar_t xrunText[64] = L"N/A";
    wchar_t inLatText[64] = L"N/A";
    wchar_t outLatText[64] = L"N/A";

    if (st.connected && st.sampleRate > 0u) {
        swprintf_s(rateText, L"%lu Hz", static_cast<unsigned long>(st.sampleRate));
        swprintf_s(xrunText, L"%lu", static_cast<unsigned long>(st.xrunCount));

        uint32_t selBuf = GetSelectedComboSamples(hDlg, state->lastAppliedSamples);
        uint32_t inTotal = selBuf + st.hwInLatencySamples;
        uint32_t outTotal = selBuf + st.hwOutLatencySamples;
        double inMs = (static_cast<double>(inTotal) * 1000.0) / static_cast<double>(st.sampleRate);
        double outMs = (static_cast<double>(outTotal) * 1000.0) / static_cast<double>(st.sampleRate);
        swprintf_s(inLatText, L"%lu samples (%.1f ms)", static_cast<unsigned long>(inTotal), inMs);
        swprintf_s(outLatText, L"%lu samples (%.1f ms)", static_cast<unsigned long>(outTotal), outMs);
    }

    SetTextIfChanged(hDlg, IDC_STATIC_SAMPLERATE, state->prevRate, _countof(state->prevRate), rateText);
    SetTextIfChanged(hDlg, IDC_STATIC_XRUNS, state->prevXruns, _countof(state->prevXruns), xrunText);
    SetTextIfChanged(hDlg, IDC_STATIC_INLATENCY, state->prevInLat, _countof(state->prevInLat), inLatText);
    SetTextIfChanged(hDlg, IDC_STATIC_OUTLATENCY, state->prevOutLat, _countof(state->prevOutLat), outLatText);
}

void ApplySelectedBufferSize(HWND hDlg, DialogState* state, bool alwaysWriteRegistry) {
    uint32_t selected = GetSelectedComboSamples(hDlg, state->lastAppliedSamples);
    if (!DsOrcaIsValidBufferSamples(selected)) {
        selected = DSORCA_DEFAULT_BUFFER_SAMPLES;
    }

    bool changed = (selected != state->lastAppliedSamples);
    if (changed || alwaysWriteRegistry) {
        DsOrcaSaveBufferSamplesToRegistry(selected);
    }

    if (changed) {
        state->lastAppliedSamples = selected;
        if (state->ctx) {
            state->ctx->selectedBufferSamples = selected;
            if (state->ctx->initialized && state->ctx->onApplied) {
                state->ctx->onApplied(state->ctx->userCtx, selected);
            }
        }
    }

    HWND hApply = GetDlgItem(hDlg, IDC_BTN_APPLY);
    if (hApply) {
        EnableWindow(hApply, FALSE);
    }
}

INT_PTR CALLBACK ControlPanelDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_INITDIALOG: {
        auto* state = reinterpret_cast<DialogState*>(lParam);
        SetWindowLongPtrW(hDlg, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));

        HWND hCombo = GetDlgItem(hDlg, IDC_COMBO_BUFFERSIZE);
        uint32_t current = DsOrcaLoadBufferSamplesFromRegistry();
        state->lastAppliedSamples = current;
        if (state->ctx) {
            state->ctx->selectedBufferSamples = current;
        }

        int selIndex = 2; // 256 default
        for (int i = 0; i < static_cast<int>(_countof(kValidBufferSizes)); ++i) {
            wchar_t text[16] = {};
            swprintf_s(text, L"%lu", static_cast<unsigned long>(kValidBufferSizes[i]));
            LRESULT idx = SendMessageW(hCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
            if (idx != CB_ERR) {
                SendMessageW(hCombo, CB_SETITEMDATA, static_cast<WPARAM>(idx), static_cast<LPARAM>(kValidBufferSizes[i]));
                if (kValidBufferSizes[i] == current) {
                    selIndex = static_cast<int>(idx);
                }
            }
        }
        SendMessageW(hCombo, CB_SETCURSEL, static_cast<WPARAM>(selIndex), 0);

        HWND hApply = GetDlgItem(hDlg, IDC_BTN_APPLY);
        if (hApply) {
            EnableWindow(hApply, FALSE);
        }

        UpdateDialogTelemetry(hDlg, state);
        SetTimer(hDlg, kRefreshTimerId, kRefreshIntervalMs, nullptr);
        return TRUE;
    }

    case WM_TIMER:
        if (wParam == kRefreshTimerId) {
            auto* state = reinterpret_cast<DialogState*>(GetWindowLongPtrW(hDlg, GWLP_USERDATA));
            if (state) {
                UpdateDialogTelemetry(hDlg, state);
            }
            return TRUE;
        }
        break;

    case WM_COMMAND: {
        auto* state = reinterpret_cast<DialogState*>(GetWindowLongPtrW(hDlg, GWLP_USERDATA));
        if (!state) {
            break;
        }

        const WORD ctrlId = LOWORD(wParam);
        const WORD notif = HIWORD(wParam);

        if (ctrlId == IDC_COMBO_BUFFERSIZE && notif == CBN_SELCHANGE) {
            uint32_t sel = GetSelectedComboSamples(hDlg, state->lastAppliedSamples);
            HWND hApply = GetDlgItem(hDlg, IDC_BTN_APPLY);
            if (hApply) {
                EnableWindow(hApply, (sel != state->lastAppliedSamples) ? TRUE : FALSE);
            }
            UpdateDialogTelemetry(hDlg, state);
            return TRUE;
        }

        if (ctrlId == IDC_BTN_APPLY) {
            ApplySelectedBufferSize(hDlg, state, true);
            UpdateDialogTelemetry(hDlg, state);
            return TRUE;
        }

        if (ctrlId == IDOK) {
            KillTimer(hDlg, kRefreshTimerId);
            ApplySelectedBufferSize(hDlg, state, true);
            EndDialog(hDlg, IDOK);
            return TRUE;
        }

        if (ctrlId == IDCANCEL) {
            KillTimer(hDlg, kRefreshTimerId);
            EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
        break;
    }

    case WM_CLOSE:
        KillTimer(hDlg, kRefreshTimerId);
        EndDialog(hDlg, IDCANCEL);
        return TRUE;
    }

    return FALSE;
}

} // namespace

bool DsOrcaIsValidBufferSamples(uint32_t samples) {
    if (samples < DSORCA_MIN_BUFFER_SAMPLES || samples > DSORCA_MAX_BUFFER_SAMPLES) {
        return false;
    }
    return ((samples & (samples - 1u)) == 0u);
}

uint32_t DsOrcaLoadBufferSamplesFromRegistry() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kSettingsRegPath, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return DSORCA_DEFAULT_BUFFER_SAMPLES;
    }

    DWORD type = 0;
    DWORD val = 0;
    DWORD cb = sizeof(val);
    LONG rc = RegQueryValueExW(hKey, kBufferSamplesValue, nullptr, &type, reinterpret_cast<LPBYTE>(&val), &cb);
    RegCloseKey(hKey);

    if (rc == ERROR_SUCCESS && type == REG_DWORD && cb == sizeof(val) && DsOrcaIsValidBufferSamples(val)) {
        return static_cast<uint32_t>(val);
    }
    return DSORCA_DEFAULT_BUFFER_SAMPLES;
}

bool DsOrcaSaveBufferSamplesToRegistry(uint32_t samples) {
    if (!DsOrcaIsValidBufferSamples(samples)) {
        return false;
    }

    HKEY hKey = nullptr;
    LONG rc = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        kSettingsRegPath,
        0,
        nullptr,
        0,
        KEY_SET_VALUE,
        nullptr,
        &hKey,
        nullptr);
    if (rc != ERROR_SUCCESS) {
        return false;
    }

    DWORD val = static_cast<DWORD>(samples);
    rc = RegSetValueExW(
        hKey,
        kBufferSamplesValue,
        0,
        REG_DWORD,
        reinterpret_cast<const BYTE*>(&val),
        sizeof(val));
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS);
}

void DsOrcaSaveBufferSizeWithoutNotify(uint32_t samples) {
    (void)DsOrcaSaveBufferSamplesToRegistry(samples);
}

bool DsOrcaLoadSafeModeFromRegistry() {
    HKEY hKey = nullptr;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, DSORCA_ASIO_REG_PATH, 0, KEY_READ, &hKey);
    if (rc != ERROR_SUCCESS) {
        return false;
    }
    DWORD val = 0;
    DWORD type = 0;
    DWORD cb = sizeof(val);
    rc = RegQueryValueExW(hKey, DSORCA_ASIO_VAL_SAFE_MODE, nullptr, &type, reinterpret_cast<BYTE*>(&val), &cb);
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS && type == REG_DWORD && cb == sizeof(val) && val != 0);
}

bool DsOrcaSaveSafeModeToRegistry(bool safeMode) {
    HKEY hKey = nullptr;
    LONG rc = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        DSORCA_ASIO_REG_PATH,
        0,
        nullptr,
        0,
        KEY_SET_VALUE,
        nullptr,
        &hKey,
        nullptr);
    if (rc != ERROR_SUCCESS) {
        return false;
    }
    DWORD val = safeMode ? 1u : 0u;
    rc = RegSetValueExW(hKey, DSORCA_ASIO_VAL_SAFE_MODE, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
    RegCloseKey(hKey);
    return (rc == ERROR_SUCCESS);
}

uint32_t DsOrcaLoadConfigGeneration() {
    HKEY hKey = nullptr;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, DSORCA_ASIO_REG_PATH, 0, KEY_READ, &hKey);
    if (rc != ERROR_SUCCESS) {
        return 0u;
    }
    DWORD val = 0;
    DWORD type = 0;
    DWORD cb = sizeof(val);
    rc = RegQueryValueExW(hKey, DSORCA_ASIO_VAL_CONFIG_GEN, nullptr, &type, reinterpret_cast<BYTE*>(&val), &cb);
    RegCloseKey(hKey);
    if (rc == ERROR_SUCCESS && type == REG_DWORD && cb == sizeof(val)) {
        return static_cast<uint32_t>(val);
    }
    return 0u;
}

void DsOrcaNotifyExternalConfigChanged() {
    uint32_t nextGen = DsOrcaLoadConfigGeneration() + 1u;
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(
            HKEY_CURRENT_USER,
            DSORCA_ASIO_REG_PATH,
            0,
            nullptr,
            0,
            KEY_SET_VALUE,
            nullptr,
            &hKey,
            nullptr) == ERROR_SUCCESS) {
        DWORD val = static_cast<DWORD>(nextGen);
        RegSetValueExW(hKey, DSORCA_ASIO_VAL_CONFIG_GEN, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
        RegCloseKey(hKey);
    }

    HANDLE hEvt = OpenEventW(EVENT_MODIFY_STATE, FALSE, DSORCA_CONFIG_CHANGED_EVENT);
    if (hEvt != nullptr) {
        SetEvent(hEvt);
        CloseHandle(hEvt);
    }
}

bool DsOrcaResolveInstalledPanelPath(wchar_t* outBuf, size_t cch) {
    if (!outBuf || cch == 0) {
        return false;
    }
    outBuf[0] = L'\0';

    HKEY hKey = nullptr;
    LONG rc = RegOpenKeyExW(
        HKEY_LOCAL_MACHINE,
        DSORCA_PANEL_REG_PATH,
        0,
        KEY_READ | KEY_WOW64_64KEY,
        &hKey);
    if (rc != ERROR_SUCCESS) {
        return false;
    }

    DWORD type = 0;
    DWORD cb = static_cast<DWORD>(cch * sizeof(wchar_t));
    rc = RegQueryValueExW(hKey, DSORCA_PANEL_REG_VALUE, nullptr, &type, reinterpret_cast<BYTE*>(outBuf), &cb);
    RegCloseKey(hKey);

    if (rc != ERROR_SUCCESS || type != REG_SZ) {
        outBuf[0] = L'\0';
        return false;
    }
    outBuf[cch - 1] = L'\0';

    DWORD attrs = GetFileAttributesW(outBuf);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        outBuf[0] = L'\0';
        return false;
    }
    return true;
}

INT_PTR DsOrcaShowControlPanel(HMODULE hModule, HWND hwndParent, DsOrcaControlPanelContext* ctx) {
    DialogState state{};
    state.ctx = ctx;
    state.lastAppliedSamples = DSORCA_DEFAULT_BUFFER_SAMPLES;

    HWND validParent = (hwndParent != nullptr && IsWindow(hwndParent)) ? hwndParent : GetActiveWindow();
    return DialogBoxParamW(
        hModule,
        MAKEINTRESOURCEW(IDD_ASIO_CONTROLPANEL),
        validParent,
        ControlPanelDlgProc,
        reinterpret_cast<LPARAM>(&state));
}
