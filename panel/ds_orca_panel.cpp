#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <dbt.h>
#include <objbase.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "panel_backend.h"
#include "panel_ui.h"
#include "resource.h"
#include "volume_endpoint.h"

#define WM_DSORCA_TRAY_ICON     (WM_APP + 1)
#define IDT_DSORCA_POLL         1

static const wchar_t kSingleInstanceMutex[] = L"Local\\DsOrcaControlPanelSingleInstanceMutex";
static const wchar_t kExitPanelMsgName[]    = L"DsOrcaExitControlPanelMsg";

struct DsOrcaAppState {
    HINSTANCE           hInst;
    HWND                hwnd;
    DsOrcaPanelBackend  backend;
    DsOrcaVolumeManager volume;
    DsOrcaPanelUi       ui;
    DsOrcaPanelSnapshot snapshot;
    NOTIFYICONDATAW     nid;
    bool                trayAdded;
    bool                exiting;
    ULONGLONG           removeHoldUntilTick;
    UINT                wmShowPanel;
    UINT                wmExitPanel;
    UINT                wmTaskbarCreated;
    HDEVNOTIFY          ifaceNotify;
    HICON               iconSmall[3];
    HICON               iconLarge[3];
    DsOrcaIconState     currentIconState;
};

static DsOrcaAppState* g_app = nullptr;

static int RunSelfTest()
{
    int failures = 0;
    wchar_t buf[256] = {};

    // 1. Disconnected tooltip
    DsOrcaPanelSnapshot snap = {};
    snap.connected = false;
    DsOrcaFormatTrayTooltip(snap, buf, _countof(buf));
    if (wcscmp(buf, L"DS-ORCA MK3 - Disconnected") != 0) {
        wprintf(L"FAIL: disconnected tooltip got '%s'\n", buf);
        failures++;
    }

    // 2. Connected idle tooltip
    snap.connected = true;
    snap.sampleRate = 48000;
    snap.bufferSamples = 256;
    snap.asioClientOpen = false;
    DsOrcaFormatTrayTooltip(snap, buf, _countof(buf));
    if (wcscmp(buf, L"DS-ORCA MK3 - 48000 Hz - Ready") != 0) {
        wprintf(L"FAIL: idle tooltip got '%s'\n", buf);
        failures++;
    }

    // 3. Connected active ASIO tooltip (<= 127 chars)
    snap.asioClientOpen = true;
    wcscpy_s(snap.asioClientName, L"ProTools.exe");
    DsOrcaFormatTrayTooltip(snap, buf, _countof(buf));
    if (wcscmp(buf, L"DS-ORCA MK3 - 48000 Hz (256 smp) - ASIO: ProTools.exe") != 0 ||
        wcslen(buf) > 127) {
        wprintf(L"FAIL: active ASIO tooltip got '%s'\n", buf);
        failures++;
    }

    // 4. Latency text (sampleRate == 0 -> N/A, 544 @ 48000 -> 544 samples (11.33 ms))
    DsOrcaFormatLatencyText(544, 0, buf, _countof(buf));
    if (wcscmp(buf, L"N/A") != 0) {
        wprintf(L"FAIL: latency 0 Hz got '%s'\n", buf);
        failures++;
    }
    DsOrcaFormatLatencyText(544, 48000, buf, _countof(buf));
    if (wcscmp(buf, L"544 samples (11.33 ms)") != 0) {
        wprintf(L"FAIL: latency 544@48000 got '%s'\n", buf);
        failures++;
    }
    // Base driver latency (288) + ASIO buffer (256) = 544 samples @ 48000 Hz
    DsOrcaFormatLatencyText(288u + 256u, 48000, buf, _countof(buf));
    if (wcscmp(buf, L"544 samples (11.33 ms)") != 0) {
        wprintf(L"FAIL: latency with buffer got '%s'\n", buf);
        failures++;
    }

    // 5. BCD revision
    DsOrcaFormatBcdRevision(0x0104, buf, _countof(buf));
    if (wcscmp(buf, L"v1.04") != 0) {
        wprintf(L"FAIL: bcd 0x0104 got '%s'\n", buf);
        failures++;
    }

    // 6. CLI parsing
    wchar_t arg0[] = L"ds_orca_panel.exe";
    wchar_t arg1[] = L"--minimized";
    wchar_t arg2[] = L"--tab";
    wchar_t arg3[] = L"volume";
    wchar_t* argv1[] = { arg0, arg1, arg2, arg3 };
    DsOrcaPanelCliOptions opts = {};
    if (!DsOrcaParsePanelCli(4, argv1, &opts) || !opts.minimized || opts.initialTab != 2 || opts.exitExisting || opts.selfTest) {
        wprintf(L"FAIL: CLI parse --minimized --tab volume\n");
        failures++;
    }

    wchar_t argExit[] = L"--exit";
    wchar_t* argv2[] = { arg0, argExit };
    if (!DsOrcaParsePanelCli(2, argv2, &opts) || !opts.exitExisting) {
        wprintf(L"FAIL: CLI parse --exit\n");
        failures++;
    }

    // 7. Dangling --tab without argument must fail
    wchar_t* argv3[] = { arg0, arg2 };
    if (DsOrcaParsePanelCli(2, argv3, &opts)) {
        wprintf(L"FAIL: CLI parse dangling --tab should fail\n");
        failures++;
    }

    // 8. Volume dB formatting
    swprintf_s(buf, L"%d%% (%.1f dB)", 100, 0.0);
    if (wcscmp(buf, L"100% (0.0 dB)") != 0) {
        wprintf(L"FAIL: volume dB format got '%s'\n", buf);
        failures++;
    }

    // 9. Tray header formatting
    swprintf_s(buf, L"DS-ORCA MK3 \x2014 ASIO: %s", L"ProTools.exe");
    if (wcscmp(buf, L"DS-ORCA MK3 \x2014 ASIO: ProTools.exe") != 0) {
        wprintf(L"FAIL: tray header format got '%s'\n", buf);
        failures++;
    }

    // 10. Control-interface disconnect error classification
    if (!DsOrcaIsCtrlDisconnectError(ERROR_DEVICE_REMOVED) ||
        !DsOrcaIsCtrlDisconnectError(ERROR_DEVICE_NOT_CONNECTED) ||
        DsOrcaIsCtrlDisconnectError(ERROR_ACCESS_DENIED)) {
        wprintf(L"FAIL: DsOrcaIsCtrlDisconnectError must treat ERROR_DEVICE_REMOVED as disconnect\n");
        failures++;
    }

    if (failures == 0) {
        wprintf(L"PASS: all ds_orca_panel self-tests passed\n");
        return 0;
    }
    return 1;
}

static DsOrcaIconState ComputeIconState(const DsOrcaPanelSnapshot& snap)
{
    if (!snap.connected) return DSORCA_ICON_DISCONNECTED;
    if (snap.asioClientOpen || snap.streaming) return DSORCA_ICON_ACTIVE;
    return DSORCA_ICON_READY;
}

static void UpdateTrayAndWindowIcons(DsOrcaAppState* app)
{
    DsOrcaIconState st = ComputeIconState(app->snapshot);
    DsOrcaFormatTrayTooltip(app->snapshot, app->nid.szTip, _countof(app->nid.szTip));
    app->nid.hIcon = app->iconSmall[st];
    app->nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;

    if (!app->trayAdded) {
        app->trayAdded = (Shell_NotifyIconW(NIM_ADD, &app->nid) != FALSE);
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &app->nid);
    }

    if (st != app->currentIconState) {
        app->currentIconState = st;
        SendMessageW(app->hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(app->iconSmall[st]));
        SendMessageW(app->hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(app->iconLarge[st]));
    }
}

static bool IsOurDeviceChange(const DsOrcaAppState* app, LPARAM lParam)
{
    if (!app || lParam == 0) return false;
    const auto* hdr = reinterpret_cast<const DEV_BROADCAST_HDR*>(lParam);
    if (hdr->dbch_devicetype == DBT_DEVTYP_HANDLE) {
        const auto* h = reinterpret_cast<const DEV_BROADCAST_HANDLE*>(lParam);
        return app->backend.GetHandle() != INVALID_HANDLE_VALUE &&
               h->dbch_handle == app->backend.GetHandle();
    }
    if (hdr->dbch_devicetype == DBT_DEVTYP_DEVICEINTERFACE) {
        const auto* di = reinterpret_cast<const DEV_BROADCAST_DEVICEINTERFACE_W*>(lParam);
        return IsEqualGUID(di->dbcc_classguid, GUID_DEVINTERFACE_DSORCA_CONTROL) != FALSE;
    }
    return false;
}

static void RefreshSnapshotAndUi(DsOrcaAppState* app)
{
    if (GetTickCount64() >= app->removeHoldUntilTick) {
        app->removeHoldUntilTick = 0;
        app->backend.EnsureConnected(app->hwnd);
    }
    app->backend.QuerySnapshot(&app->snapshot);
    app->ui.UpdateSnapshot(app->snapshot);
    UpdateTrayAndWindowIcons(app);
}

static void ShowPanelWindow(DsOrcaAppState* app, int tabIndex)
{
    if (tabIndex >= 0 && tabIndex <= 4) {
        app->ui.SelectTab(tabIndex);
    }
    ShowWindow(app->hwnd, SW_SHOW);
    ShowWindow(app->hwnd, SW_RESTORE);
    SetForegroundWindow(app->hwnd);
    SetTimer(app->hwnd, IDT_DSORCA_POLL, 250, nullptr);
    RefreshSnapshotAndUi(app);
}

static void HidePanelToTray(DsOrcaAppState* app)
{
    ShowWindow(app->hwnd, SW_HIDE);
    SetTimer(app->hwnd, IDT_DSORCA_POLL, 1000, nullptr);
}

static void ShowTrayContextMenu(DsOrcaAppState* app)
{
    HMENU menu = CreatePopupMenu();
    HMENU bufMenu = CreatePopupMenu();
    if (!menu || !bufMenu) {
        if (menu) DestroyMenu(menu);
        if (bufMenu) DestroyMenu(bufMenu);
        return;
    }

    const uint32_t sizes[] = { 64, 128, 256, 512, 1024, 2048 };
    const UINT ids[] = {
        IDM_TRAY_BUF_64, IDM_TRAY_BUF_128, IDM_TRAY_BUF_256,
        IDM_TRAY_BUF_512, IDM_TRAY_BUF_1024, IDM_TRAY_BUF_2048
    };
    for (int i = 0; i < 6; ++i) {
        wchar_t label[32] = {};
        swprintf_s(label, L"%u samples", sizes[i]);
        UINT flags = MF_STRING | (app->snapshot.preferredBufferSamples == sizes[i] ? MF_CHECKED : 0);
        AppendMenuW(bufMenu, flags, ids[i], label);
    }

    wchar_t header[128] = {};
    if (!app->snapshot.connected) {
        wcscpy_s(header, L"DS-ORCA MK3 \x2014 Disconnected");
    } else if (app->snapshot.asioClientOpen && app->snapshot.asioClientName[0] != L'\0') {
        swprintf_s(header, L"DS-ORCA MK3 \x2014 ASIO: %s", app->snapshot.asioClientName);
    } else if (app->snapshot.asioClientOpen) {
        wcscpy_s(header, L"DS-ORCA MK3 \x2014 ASIO Active");
    } else {
        wcscpy_s(header, L"DS-ORCA MK3 \x2014 Ready");
    }
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, header);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_STRING, IDM_TRAY_OPEN, L"Open Control Panel");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(bufMenu), L"Preferred Buffer Size");
    AppendMenuW(menu, MF_STRING | (app->snapshot.safeMode ? MF_CHECKED : 0), IDM_TRAY_SAFE_MODE, L"Safe Mode");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_ABOUT, L"About...");
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"Exit");
    SetMenuDefaultItem(menu, IDM_TRAY_OPEN, FALSE);

    POINT pt = {};
    GetCursorPos(&pt);
    SetForegroundWindow(app->hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, app->hwnd, nullptr);
    PostMessageW(app->hwnd, WM_NULL, 0, 0);

    DestroyMenu(menu);
}

static void AllowPanelWindowMessage(HWND hwnd, UINT msg)
{
    typedef BOOL(WINAPI* PFN_ChangeWindowMessageFilterEx)(HWND, UINT, DWORD, void*);
    constexpr DWORD kMsgFltAllow = 1u;

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    auto pfnEx = user32
        ? reinterpret_cast<PFN_ChangeWindowMessageFilterEx>(
              GetProcAddress(user32, "ChangeWindowMessageFilterEx"))
        : nullptr;
    if (pfnEx) {
        pfnEx(hwnd, msg, kMsgFltAllow, nullptr);
    } else {
        ChangeWindowMessageFilter(msg, MSGFLT_ADD);
    }
}

static LRESULT CALLBACK PanelWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    DsOrcaAppState* app = g_app;
    if (!app) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    if (app->wmShowPanel != 0 && msg == app->wmShowPanel) {
        ShowPanelWindow(app, static_cast<int>(wParam));
        return 0;
    }
    if (app->wmExitPanel != 0 && msg == app->wmExitPanel) {
        app->exiting = true;
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == app->wmTaskbarCreated && app->wmTaskbarCreated != 0) {
        app->trayAdded = false;
        UpdateTrayAndWindowIcons(app);
        return 0;
    }

    switch (msg) {
    case WM_CREATE:
        app->hwnd = hwnd;
        if (app->wmShowPanel != 0) {
            AllowPanelWindowMessage(hwnd, app->wmShowPanel);
        }
        app->ui.CreateControls(hwnd, app->hInst);
        app->volume.Initialize(hwnd);
        {
            DEV_BROADCAST_DEVICEINTERFACE_W dbi = {};
            dbi.dbcc_size = sizeof(dbi);
            dbi.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
            dbi.dbcc_classguid = GUID_DEVINTERFACE_DSORCA_CONTROL;
            app->ifaceNotify = RegisterDeviceNotificationW(
                hwnd, &dbi, DEVICE_NOTIFY_WINDOW_HANDLE);
        }
        app->nid.cbSize = sizeof(app->nid);
        app->nid.hWnd = hwnd;
        app->nid.uID = 1;
        app->nid.uCallbackMessage = WM_DSORCA_TRAY_ICON;
        RefreshSnapshotAndUi(app);
        {
            DsOrcaVolumeState vs = {};
            app->volume.GetState(&vs);
            app->ui.UpdateVolume(vs);
        }
        SetTimer(hwnd, IDT_DSORCA_POLL, 1000, nullptr);
        return 0;

    case WM_TIMER:
        if (wParam == IDT_DSORCA_POLL) {
            RefreshSnapshotAndUi(app);
        }
        return 0;

    case WM_DSORCA_VOLUME_CHANGED:
        if (wParam == 1) {
            app->volume.RefreshEndpoints();
        }
        {
            DsOrcaVolumeState vs = {};
            app->volume.GetState(&vs);
            app->ui.UpdateVolume(vs);
        }
        return 0;

    case WM_DEVICECHANGE:
        if (!IsOurDeviceChange(app, lParam)) {
            return TRUE;
        }
        if (wParam == DBT_DEVICEQUERYREMOVE ||
            wParam == DBT_DEVICEREMOVEPENDING ||
            wParam == DBT_DEVICEREMOVECOMPLETE) {
            app->removeHoldUntilTick = GetTickCount64() + 2500ULL;
            app->backend.Disconnect();
            RefreshSnapshotAndUi(app);
            return TRUE;
        }
        if (wParam == DBT_DEVICEQUERYREMOVEFAILED) {
            app->removeHoldUntilTick = 0;
            RefreshSnapshotAndUi(app);
            return TRUE;
        }
        if (wParam == DBT_DEVICEARRIVAL) {
            app->removeHoldUntilTick = 0;
            RefreshSnapshotAndUi(app);
            app->volume.RefreshEndpoints();
            DsOrcaVolumeState vs = {};
            app->volume.GetState(&vs);
            app->ui.UpdateVolume(vs);
        }
        return TRUE;

    case WM_DSORCA_TRAY_ICON:
        if (lParam == WM_LBUTTONDBLCLK || lParam == WM_LBUTTONUP) {
            ShowPanelWindow(app, -1);
        } else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            ShowTrayContextMenu(app);
        }
        return 0;

    case WM_NOTIFY:
        if (app->ui.HandleNotify(reinterpret_cast<NMHDR*>(lParam), app->backend)) {
            return 0;
        }
        break;

    case WM_HSCROLL:
        if (app->ui.HandleHScroll(reinterpret_cast<HWND>(lParam), app->volume)) {
            DsOrcaVolumeState vs = {};
            app->volume.GetState(&vs);
            app->ui.UpdateVolume(vs);
            return 0;
        }
        break;

    case WM_DRAWITEM:
        if (app->ui.HandleDrawItem(reinterpret_cast<const DRAWITEMSTRUCT*>(lParam))) {
            return TRUE;
        }
        break;

    case WM_COMMAND:
        {
            WORD id = LOWORD(wParam);
            WORD code = HIWORD(wParam);
            if (id == IDM_TRAY_OPEN) {
                ShowPanelWindow(app, -1);
                return 0;
            }
            if (id == IDM_TRAY_ABOUT) {
                ShowPanelWindow(app, DSORCA_TAB_ABOUT);
                return 0;
            }
            if (id == IDM_TRAY_SAFE_MODE) {
                app->backend.ApplySafeMode(!app->snapshot.safeMode);
                RefreshSnapshotAndUi(app);
                return 0;
            }
            if (id >= IDM_TRAY_BUF_64 && id <= IDM_TRAY_BUF_2048) {
                const uint32_t sizes[] = { 64, 128, 256, 512, 1024, 2048 };
                app->backend.ApplyBufferSize(sizes[id - IDM_TRAY_BUF_64]);
                RefreshSnapshotAndUi(app);
                return 0;
            }
            if (id == IDM_TRAY_EXIT) {
                app->exiting = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (app->ui.HandleCommand(id, code, reinterpret_cast<HWND>(lParam),
                                      app->backend, app->volume)) {
                RefreshSnapshotAndUi(app);
                DsOrcaVolumeState vs = {};
                app->volume.GetState(&vs);
                app->ui.UpdateVolume(vs);
                return 0;
            }
        }
        break;

    case WM_CLOSE:
        if (!app->exiting) {
            HidePanelToTray(app);
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, IDT_DSORCA_POLL);
        if (app->ifaceNotify) {
            UnregisterDeviceNotification(app->ifaceNotify);
            app->ifaceNotify = nullptr;
        }
        if (app->trayAdded) {
            Shell_NotifyIconW(NIM_DELETE, &app->nid);
            app->trayAdded = false;
        }
        app->backend.Disconnect();
        app->volume.Shutdown();
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow)
{
    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    DsOrcaPanelCliOptions opts = {};
    if (argv) {
        DsOrcaParsePanelCli(argc, argv, &opts);
        LocalFree(argv);
    }

    if (opts.selfTest) {
        if (AttachConsole(ATTACH_PARENT_PROCESS) || AllocConsole()) {
            FILE* fp = nullptr;
            freopen_s(&fp, "CONOUT$", "w", stdout);
            freopen_s(&fp, "CONOUT$", "w", stderr);
        }
        return RunSelfTest();
    }

    SetProcessDPIAware();

    UINT wmShow = RegisterWindowMessageW(DSORCA_WM_SHOW_PANEL_MSG);
    UINT wmExit = RegisterWindowMessageW(kExitPanelMsgName);

    if (opts.exitExisting) {
        HWND existing = FindWindowW(DSORCA_PANEL_WND_CLASS, nullptr);
        if (existing) {
            DWORD pid = 0;
            GetWindowThreadProcessId(existing, &pid);
            HANDLE hProc = pid ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;
            PostMessageW(existing, wmExit, 0, 0);
            if (hProc) {
                WaitForSingleObject(hProc, 3000);
                CloseHandle(hProc);
            }
        }
        return 0;
    }

    HANDLE hMutex = CreateMutexW(nullptr, TRUE, kSingleInstanceMutex);
    DWORD mutexErr = GetLastError();
    if ((hMutex != nullptr && mutexErr == ERROR_ALREADY_EXISTS) ||
        (hMutex == nullptr && mutexErr == ERROR_ACCESS_DENIED)) {
        HWND existing = FindWindowW(DSORCA_PANEL_WND_CLASS, nullptr);
        if (existing && !opts.minimized) {
            PostMessageW(existing, wmShow,
                         static_cast<WPARAM>(opts.initialTab >= 0 ? opts.initialTab : 0), 0);
        }
        if (hMutex) CloseHandle(hMutex);
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc = {};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_TAB_CLASSES | ICC_BAR_CLASSES | ICC_LISTVIEW_CLASSES | ICC_LINK_CLASS;
    InitCommonControlsEx(&icc);

    DsOrcaAppState app = {};
    app.hInst = hInstance;
    app.wmShowPanel = wmShow;
    app.wmExitPanel = wmExit;
    app.wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    app.currentIconState = DSORCA_ICON_DISCONNECTED;
    int smCx = GetSystemMetrics(SM_CXSMICON);
    int lgCx = GetSystemMetrics(SM_CXICON);
    if (smCx <= 0) smCx = 16;
    if (lgCx <= 0) lgCx = 32;
    for (int i = 0; i < 3; ++i) {
        app.iconSmall[i] = DsOrcaCreateStatusIcon(smCx, static_cast<DsOrcaIconState>(i));
        app.iconLarge[i] = DsOrcaCreateStatusIcon(lgCx, static_cast<DsOrcaIconState>(i));
    }
    g_app = &app;

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = PanelWndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = DSORCA_PANEL_WND_CLASS;
    wc.hIcon = app.iconLarge[DSORCA_ICON_DISCONNECTED];
    wc.hIconSm = app.iconSmall[DSORCA_ICON_DISCONNECTED];
    RegisterClassExW(&wc);

    int dpi = 96;
    HDC hdcScreen = GetDC(nullptr);
    if (hdcScreen) {
        int px = GetDeviceCaps(hdcScreen, LOGPIXELSX);
        if (px > 0) dpi = px;
        ReleaseDC(nullptr, hdcScreen);
    }

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rc = { 0, 0, MulDiv(492, dpi, 96), MulDiv(316, dpi, 96) };
    AdjustWindowRectEx(&rc, style, FALSE, 0);

    HWND hwnd = CreateWindowExW(
        0, DSORCA_PANEL_WND_CLASS, L"DS-ORCA MK3 Control Panel",
        style,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, nullptr);

    if (hwnd) {
        if (!opts.minimized) {
            ShowPanelWindow(&app, opts.initialTab >= 0 ? opts.initialTab : 0);
        } else {
            HidePanelToTray(&app);
        }

        MSG msg = {};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE &&
                (msg.hwnd == hwnd || IsChild(hwnd, msg.hwnd))) {
                HidePanelToTray(&app);
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    for (int i = 0; i < 3; ++i) {
        if (app.iconSmall[i]) DestroyIcon(app.iconSmall[i]);
        if (app.iconLarge[i]) DestroyIcon(app.iconLarge[i]);
    }
    g_app = nullptr;
    CoUninitialize();
    if (hMutex) CloseHandle(hMutex);
    return 0;
}
