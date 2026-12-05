#include "panel_ui.h"
#include "resource.h"

#include <commctrl.h>
#include <shellapi.h>
#include <stdio.h>
#include <wchar.h>

namespace {

static const uint32_t kBufferSizes[] = { 64, 128, 256, 512, 1024, 2048 };

HWND CreateLabel(HWND parent, HINSTANCE hInst, HFONT font,
                 const wchar_t* text, int x, int y, int w, int h,
                 UINT id = 0, DWORD extraStyle = 0)
{
    HWND hwnd = CreateWindowExW(
        0, L"STATIC", text,
        WS_CHILD | SS_LEFT | extraStyle,
        x, y, w, h,
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), hInst, nullptr);
    if (hwnd && font) {
        SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    }
    return hwnd;
}

HWND CreateGroup(HWND parent, HINSTANCE hInst, HFONT font,
                 const wchar_t* text, int x, int y, int w, int h, UINT id)
{
    HWND hwnd = CreateWindowExW(
        0, L"BUTTON", text,
        WS_CHILD | BS_GROUPBOX,
        x, y, w, h,
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)), hInst, nullptr);
    if (hwnd && font) {
        SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
    }
    return hwnd;
}

void ShowControls(const HWND* hwnds, size_t count, int nCmdShow)
{
    for (size_t i = 0; i < count; ++i) {
        if (hwnds[i]) ShowWindow(hwnds[i], nCmdShow);
    }
}

int GetSystemDpi()
{
    int dpi = 96;
    HDC hdc = GetDC(nullptr);
    if (hdc) {
        int px = GetDeviceCaps(hdc, LOGPIXELSX);
        if (px > 0) dpi = px;
        ReleaseDC(nullptr, hdc);
    }
    return dpi;
}

int S(int px, int dpi)
{
    return MulDiv(px, dpi, 96);
}

void SetListRow(HWND list, int row, const wchar_t* prop, const wchar_t* val)
{
    wchar_t curProp[128] = {};
    ListView_GetItemText(list, row, 0, curProp, _countof(curProp));
    if (wcscmp(curProp, prop) != 0) {
        LVITEMW item = {};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.iSubItem = 0;
        item.pszText = const_cast<LPWSTR>(prop);
        ListView_SetItem(list, &item);
    }

    wchar_t curVal[256] = {};
    ListView_GetItemText(list, row, 1, curVal, _countof(curVal));
    if (wcscmp(curVal, val) != 0) {
        ListView_SetItemText(list, row, 1, const_cast<LPWSTR>(val));
    }
}

void SetTextIfChanged(HWND hwnd, const wchar_t* text)
{
    if (!hwnd || !text) return;
    wchar_t cur[256] = {};
    GetWindowTextW(hwnd, cur, _countof(cur));
    if (wcscmp(cur, text) != 0) {
        SetWindowTextW(hwnd, text);
    }
}

} // namespace

HICON DsOrcaCreateStatusIcon(int sizePx, DsOrcaIconState state)
{
    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = sizePx;
    bi.bV5Height = -sizePx;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask   = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask  = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    HDC hdcScreen = GetDC(nullptr);
    void* bits = nullptr;
    HBITMAP hbmColor = CreateDIBSection(hdcScreen, reinterpret_cast<BITMAPINFO*>(&bi),
                                        DIB_RGB_COLORS, &bits, nullptr, 0);
    HBITMAP hbmMask = CreateBitmap(sizePx, sizePx, 1, 1, nullptr);
    ReleaseDC(nullptr, hdcScreen);

    if (!hbmColor || !hbmMask || !bits) {
        if (hbmColor) DeleteObject(hbmColor);
        if (hbmMask) DeleteObject(hbmMask);
        return nullptr;
    }

    DWORD bg = 0xFF5A626A;      // Disconnected slate
    DWORD ring = 0xFF9AA2AA;
    if (state == DSORCA_ICON_READY) {
        bg = 0xFF0A66C2;        // Dolphin blue
        ring = 0xFF53B8FF;
    } else if (state == DSORCA_ICON_ACTIVE) {
        bg = 0xFF107C41;        // Active ASIO green
        ring = 0xFF6CCB5F;
    }

    auto* px = static_cast<DWORD*>(bits);
    const double cx = (sizePx - 1) * 0.5;
    const double cy = (sizePx - 1) * 0.5;
    const double rOuter = sizePx * 0.45;
    const double rInner = sizePx * 0.30;

    for (int y = 0; y < sizePx; ++y) {
        for (int x = 0; x < sizePx; ++x) {
            double dx = x - cx;
            double dy = y - cy;
            double d2 = dx * dx + dy * dy;
            if (d2 <= rInner * rInner) {
                px[y * sizePx + x] = bg;
            } else if (d2 <= rOuter * rOuter) {
                px[y * sizePx + x] = ring;
            } else {
                px[y * sizePx + x] = 0x00000000;
            }
        }
    }

    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmMask = hbmMask;
    ii.hbmColor = hbmColor;
    HICON hIcon = CreateIconIndirect(&ii);

    DeleteObject(hbmColor);
    DeleteObject(hbmMask);
    return hIcon;
}

DsOrcaPanelUi::DsOrcaPanelUi()
    : m_parent(nullptr)
    , m_tabCtrl(nullptr)
    , m_font(nullptr)
    , m_boldFont(nullptr)
    , m_currentTab(0)
    , m_updatingUi(false)
    , m_stGroup(nullptr), m_stLblState(nullptr), m_stValState(nullptr)
    , m_stLblRate(nullptr), m_stValRate(nullptr)
    , m_stLblAsio(nullptr), m_stValAsio(nullptr)
    , m_stLblWdm(nullptr), m_stValWdm(nullptr)
    , m_stLblXruns(nullptr), m_stValXruns(nullptr), m_stBtnReset(nullptr)
    , m_bufGroupSet(nullptr), m_bufLblSize(nullptr), m_bufCombo(nullptr), m_bufChkSafe(nullptr)
    , m_bufGroupStat(nullptr), m_bufLblRate(nullptr), m_bufValRate(nullptr)
    , m_bufLblInLat(nullptr), m_bufValInLat(nullptr)
    , m_bufLblOutLat(nullptr), m_bufValOutLat(nullptr)
    , m_bufLblDaw(nullptr), m_bufValDaw(nullptr)
    , m_volGroupOut(nullptr)
    , m_volLblOutMaster(nullptr), m_volSldOutMaster(nullptr), m_volValOutMaster(nullptr)
    , m_volLblOutLeft(nullptr), m_volSldOutLeft(nullptr), m_volValOutLeft(nullptr)
    , m_volLblOutRight(nullptr), m_volSldOutRight(nullptr), m_volValOutRight(nullptr)
    , m_volChkOutMute(nullptr)
    , m_volGroupIn(nullptr)
    , m_volLblInMaster(nullptr), m_volSldInMaster(nullptr), m_volValInMaster(nullptr)
    , m_volChkInMute(nullptr)
    , m_infoGroup(nullptr), m_infoList(nullptr)
    , m_abtGroup(nullptr), m_abtValVer(nullptr), m_abtValBuild(nullptr)
    , m_abtValLicense(nullptr), m_abtLinkGithub(nullptr)
    , m_abtAsioBadge(nullptr), m_abtValTrademark(nullptr)
{
}

DsOrcaPanelUi::~DsOrcaPanelUi()
{
    DestroyControls();
}

void DsOrcaPanelUi::DestroyControls()
{
    if (m_font) {
        DeleteObject(m_font);
        m_font = nullptr;
    }
    if (m_boldFont) {
        DeleteObject(m_boldFont);
        m_boldFont = nullptr;
    }
}

bool DsOrcaPanelUi::CreateControls(HWND parent, HINSTANCE hInst)
{
    m_parent = parent;

    NONCLIENTMETRICSW ncm = {};
    ncm.cbSize = sizeof(ncm);
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
        m_font = CreateFontIndirectW(&ncm.lfMessageFont);
        LOGFONTW lfBold = ncm.lfMessageFont;
        lfBold.lfWeight = FW_BOLD;
        m_boldFont = CreateFontIndirectW(&lfBold);
    }
    if (!m_font) {
        m_font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        m_boldFont = m_font;
    }

    int dpi = GetSystemDpi();
    int pad = S(10, dpi);
    RECT rc = {};
    GetClientRect(parent, &rc);
    m_tabCtrl = CreateWindowExW(
        0, WC_TABCONTROLW, L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        pad, pad, rc.right - (pad * 2), rc.bottom - (pad * 2),
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_TAB_MAIN)), hInst, nullptr);
    SendMessageW(m_tabCtrl, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), FALSE);

    const wchar_t* tabNames[] = {
        L"Status", L"Buffer Settings", L"Volume", L"Info", L"About"
    };
    for (int i = 0; i < 5; ++i) {
        TCITEMW tie = {};
        tie.mask = TCIF_TEXT;
        tie.pszText = const_cast<LPWSTR>(tabNames[i]);
        TabCtrl_InsertItem(m_tabCtrl, i, &tie);
    }

    CreateTabPageControls(parent, hInst);
    SetWindowPos(m_tabCtrl, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SelectTab(0);
    return true;
}

void DsOrcaPanelUi::CreateTabPageControls(HWND parent, HINSTANCE hInst)
{
    int dpi = GetSystemDpi();

    // --- Tab 0: Status ---
    m_stGroup = CreateGroup(parent, hInst, m_boldFont, L"Device Status", S(24, dpi), S(46, dpi), S(444, dpi), S(240, dpi), IDC_ST_GROUP_DEVICE);
    m_stLblState = CreateLabel(parent, hInst, m_font, L"Connection:", S(40, dpi), S(76, dpi), S(120, dpi), S(20, dpi));
    m_stValState = CreateLabel(parent, hInst, m_boldFont, L"Disconnected", S(170, dpi), S(76, dpi), S(280, dpi), S(20, dpi), IDC_ST_VAL_STATE);

    m_stLblRate = CreateLabel(parent, hInst, m_font, L"Sample Rate:", S(40, dpi), S(106, dpi), S(120, dpi), S(20, dpi));
    m_stValRate = CreateLabel(parent, hInst, m_font, L"N/A", S(170, dpi), S(106, dpi), S(280, dpi), S(20, dpi), IDC_ST_VAL_RATE);

    m_stLblAsio = CreateLabel(parent, hInst, m_font, L"ASIO Client:", S(40, dpi), S(136, dpi), S(120, dpi), S(20, dpi));
    m_stValAsio = CreateLabel(parent, hInst, m_font, L"ASIO not active", S(170, dpi), S(136, dpi), S(280, dpi), S(20, dpi), IDC_ST_VAL_ASIO);

    m_stLblWdm = CreateLabel(parent, hInst, m_font, L"WDM Audio:", S(40, dpi), S(166, dpi), S(120, dpi), S(20, dpi));
    m_stValWdm = CreateLabel(parent, hInst, m_font, L"Idle", S(170, dpi), S(166, dpi), S(280, dpi), S(20, dpi), IDC_ST_VAL_WDM);

    m_stLblXruns = CreateLabel(parent, hInst, m_font, L"USB Xruns:", S(40, dpi), S(198, dpi), S(120, dpi), S(20, dpi));
    m_stValXruns = CreateLabel(parent, hInst, m_font, L"0", S(170, dpi), S(198, dpi), S(140, dpi), S(20, dpi), IDC_ST_VAL_XRUN);
    m_stBtnReset = CreateWindowExW(
        0, L"BUTTON", L"Reset",
        WS_CHILD | BS_PUSHBUTTON,
        S(350, dpi), S(194, dpi), S(90, dpi), S(26, dpi),
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_ST_BTN_RESET_XRUN)), hInst, nullptr);
    SendMessageW(m_stBtnReset, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), FALSE);

    // --- Tab 1: Buffer Settings ---
    m_bufGroupSet = CreateGroup(parent, hInst, m_boldFont, L"ASIO Buffer Settings", S(24, dpi), S(46, dpi), S(444, dpi), S(102, dpi), IDC_BUF_GROUP_SETTINGS);
    m_bufLblSize = CreateLabel(parent, hInst, m_font, L"Preferred ASIO Buffer Size:", S(40, dpi), S(76, dpi), S(180, dpi), S(20, dpi));
    m_bufCombo = CreateWindowExW(
        0, L"COMBOBOX", L"",
        WS_CHILD | CBS_DROPDOWNLIST | WS_VSCROLL,
        S(230, dpi), S(72, dpi), S(160, dpi), S(180, dpi),
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_BUF_COMBO_SIZE)), hInst, nullptr);
    SendMessageW(m_bufCombo, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), FALSE);
    PopulateBufferCombo();

    m_bufChkSafe = CreateWindowExW(
        0, L"BUTTON", L"Safe Mode (extra stability margin)",
        WS_CHILD | BS_AUTOCHECKBOX,
        S(40, dpi), S(110, dpi), S(320, dpi), S(22, dpi),
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_BUF_CHK_SAFE_MODE)), hInst, nullptr);
    SendMessageW(m_bufChkSafe, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), FALSE);

    m_bufGroupStat = CreateGroup(parent, hInst, m_boldFont, L"ASIO Status", S(24, dpi), S(160, dpi), S(444, dpi), S(136, dpi), IDC_BUF_GROUP_STATUS);
    m_bufLblRate = CreateLabel(parent, hInst, m_font, L"Current Sample Rate:", S(40, dpi), S(188, dpi), S(150, dpi), S(20, dpi));
    m_bufValRate = CreateLabel(parent, hInst, m_font, L"N/A", S(200, dpi), S(188, dpi), S(250, dpi), S(20, dpi), IDC_BUF_VAL_RATE);
    m_bufLblInLat = CreateLabel(parent, hInst, m_font, L"Input Latency:", S(40, dpi), S(214, dpi), S(150, dpi), S(20, dpi));
    m_bufValInLat = CreateLabel(parent, hInst, m_font, L"N/A", S(200, dpi), S(214, dpi), S(250, dpi), S(20, dpi), IDC_BUF_VAL_IN_LAT);
    m_bufLblOutLat = CreateLabel(parent, hInst, m_font, L"Output Latency:", S(40, dpi), S(240, dpi), S(150, dpi), S(20, dpi));
    m_bufValOutLat = CreateLabel(parent, hInst, m_font, L"N/A", S(200, dpi), S(240, dpi), S(250, dpi), S(20, dpi), IDC_BUF_VAL_OUT_LAT);
    m_bufLblDaw = CreateLabel(parent, hInst, m_font, L"Active DAW:", S(40, dpi), S(266, dpi), S(150, dpi), S(20, dpi));
    m_bufValDaw = CreateLabel(parent, hInst, m_font, L"None", S(200, dpi), S(266, dpi), S(250, dpi), S(20, dpi), IDC_BUF_VAL_DAW);

    // --- Tab 2: Volume ---
    m_volGroupOut = CreateGroup(parent, hInst, m_boldFont, L"Output: Speakers (Stereo Locked L+R)", S(24, dpi), S(46, dpi), S(444, dpi), S(96, dpi), IDC_VOL_GROUP_OUT);
    m_volLblOutMaster = CreateLabel(parent, hInst, m_font, L"Master:", S(40, dpi), S(82, dpi), S(70, dpi), S(20, dpi));
    m_volSldOutMaster = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | TBS_HORZ | TBS_AUTOTICKS,
                                        S(115, dpi), S(78, dpi), S(175, dpi), S(26, dpi), parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_VOL_SLD_OUT_MASTER)), hInst, nullptr);
    m_volValOutMaster = CreateLabel(parent, hInst, m_font, L"100% (0.0 dB)", S(296, dpi), S(82, dpi), S(92, dpi), S(20, dpi), IDC_VOL_VAL_OUT_MASTER);
    m_volChkOutMute = CreateWindowExW(0, L"BUTTON", L"Mute", WS_CHILD | BS_AUTOCHECKBOX,
                                      S(394, dpi), S(80, dpi), S(62, dpi), S(22, dpi), parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_VOL_CHK_OUT_MUTE)), hInst, nullptr);
    SendMessageW(m_volChkOutMute, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), FALSE);

    m_volGroupIn = CreateGroup(parent, hInst, m_boldFont, L"Input: Line (USB Capture)", S(24, dpi), S(156, dpi), S(444, dpi), S(96, dpi), IDC_VOL_GROUP_IN);
    m_volLblInMaster = CreateLabel(parent, hInst, m_font, L"Master:", S(40, dpi), S(192, dpi), S(70, dpi), S(20, dpi));
    m_volSldInMaster = CreateWindowExW(0, TRACKBAR_CLASSW, L"", WS_CHILD | TBS_HORZ | TBS_AUTOTICKS,
                                       S(115, dpi), S(188, dpi), S(175, dpi), S(26, dpi), parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_VOL_SLD_IN_MASTER)), hInst, nullptr);
    m_volValInMaster = CreateLabel(parent, hInst, m_font, L"100% (0.0 dB)", S(296, dpi), S(192, dpi), S(92, dpi), S(20, dpi), IDC_VOL_VAL_IN_MASTER);
    m_volChkInMute = CreateWindowExW(0, L"BUTTON", L"Mute", WS_CHILD | BS_AUTOCHECKBOX,
                                     S(394, dpi), S(190, dpi), S(62, dpi), S(22, dpi), parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_VOL_CHK_IN_MUTE)), hInst, nullptr);
    SendMessageW(m_volChkInMute, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), FALSE);

    HWND sliders[] = { m_volSldOutMaster, m_volSldInMaster };
    for (HWND s : sliders) {
        SendMessageW(s, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
        SendMessageW(s, TBM_SETTICFREQ, 10, 0);
    }

    // --- Tab 3: Info ---
    m_infoGroup = CreateGroup(parent, hInst, m_boldFont, L"Device Info", S(24, dpi), S(46, dpi), S(444, dpi), S(246, dpi), IDC_INFO_GROUP);
    m_infoList = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_NOSORTHEADER,
        S(36, dpi), S(70, dpi), S(420, dpi), S(208, dpi),
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_INFO_LIST)), hInst, nullptr);
    SendMessageW(m_infoList, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), FALSE);
    InitInfoListView();

    // --- Tab 4: About ---
    m_abtGroup = CreateGroup(parent, hInst, m_boldFont, L"Driver Info", S(24, dpi), S(46, dpi), S(444, dpi), S(246, dpi), IDC_ABT_GROUP_DRIVER);
    m_abtValVer = CreateLabel(parent, hInst, m_boldFont, L"DS-ORCA MK3 USB Audio Driver \x2014 Version 27.1.0.0", S(40, dpi), S(74, dpi), S(410, dpi), S(22, dpi), IDC_ABT_VAL_VERSION);
#ifdef _WIN64
    m_abtValBuild = CreateLabel(parent, hInst, m_font, L"Release Build \x2014 Windows Vista SP2 / 7 / 8.1 / 10 / 11 (x64)", S(40, dpi), S(98, dpi), S(410, dpi), S(20, dpi), IDC_ABT_VAL_BUILD);
#else
    m_abtValBuild = CreateLabel(parent, hInst, m_font, L"Release Build \x2014 Windows Vista SP2 / 7 / 8.1 / 10 (x86)", S(40, dpi), S(98, dpi), S(410, dpi), S(20, dpi), IDC_ABT_VAL_BUILD);
#endif
    m_abtValLicense = CreateLabel(parent, hInst, m_font, L"Open Source Software \x2014 Licensed under the MIT License.", S(40, dpi), S(124, dpi), S(410, dpi), S(20, dpi), IDC_ABT_VAL_LICENSE);
    m_abtLinkGithub = CreateWindowExW(
        0, WC_LINK,
        L"Source & Releases: <a href=\"https://github.com/momochisoundpost/ds-orca-mk3-driver\">https://github.com/momochisoundpost/ds-orca-mk3-driver</a>",
        WS_CHILD,
        S(40, dpi), S(150, dpi), S(410, dpi), S(24, dpi),
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_ABT_LINK_GITHUB)), hInst, nullptr);
    SendMessageW(m_abtLinkGithub, WM_SETFONT, reinterpret_cast<WPARAM>(m_font), FALSE);

    m_abtAsioBadge = CreateWindowExW(
        0, L"STATIC", L"",
        WS_CHILD | SS_OWNERDRAW,
        S(40, dpi), S(186, dpi), S(164, dpi), S(46, dpi),
        parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_ABT_ASIO_BADGE)), hInst, nullptr);
    m_abtValTrademark = CreateLabel(
        parent, hInst, m_font,
        L"ASIO is a registered trademark of Steinberg Media Technologies GmbH",
        S(40, dpi), S(242, dpi), S(410, dpi), S(32, dpi), IDC_ABT_VAL_TRADEMARK);
}

void DsOrcaPanelUi::PopulateBufferCombo()
{
    for (uint32_t sz : kBufferSizes) {
        wchar_t label[32] = {};
        swprintf_s(label, L"%u samples", sz);
        LRESULT idx = SendMessageW(m_bufCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        if (idx >= 0) {
            SendMessageW(m_bufCombo, CB_SETITEMDATA, static_cast<WPARAM>(idx), static_cast<LPARAM>(sz));
        }
    }
    SendMessageW(m_bufCombo, CB_SETCURSEL, 2, 0); // 256 samples default
}

void DsOrcaPanelUi::InitInfoListView()
{
    ListView_SetExtendedListViewStyle(m_infoList, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

    int dpi = GetSystemDpi();
    LVCOLUMNW col = {};
    col.mask = LVCF_TEXT | LVCF_WIDTH;
    col.cx = S(150, dpi);
    col.pszText = const_cast<LPWSTR>(L"Property");
    ListView_InsertColumn(m_infoList, 0, &col);

    col.cx = S(264, dpi);
    col.pszText = const_cast<LPWSTR>(L"Value");
    ListView_InsertColumn(m_infoList, 1, &col);

    const wchar_t* props[] = {
        L"Manufacturer", L"Product", L"VID / PID", L"Revision", L"Serial No"
    };
    for (int i = 0; i < 5; ++i) {
        LVITEMW item = {};
        item.mask = LVIF_TEXT;
        item.iItem = i;
        item.pszText = const_cast<LPWSTR>(props[i]);
        ListView_InsertItem(m_infoList, &item);
        ListView_SetItemText(m_infoList, i, 1, const_cast<LPWSTR>(L"-"));
    }
}

void DsOrcaPanelUi::SelectTab(int tabIndex)
{
    if (tabIndex < 0 || tabIndex > 4) tabIndex = 0;
    m_currentTab = tabIndex;
    if (m_tabCtrl) {
        TabCtrl_SetCurSel(m_tabCtrl, tabIndex);
    }
    ShowTabControls(tabIndex);
}

void DsOrcaPanelUi::ShowTabControls(int tabIndex)
{
    const HWND st[] = {
        m_stGroup, m_stLblState, m_stValState, m_stLblRate, m_stValRate,
        m_stLblAsio, m_stValAsio, m_stLblWdm, m_stValWdm,
        m_stLblXruns, m_stValXruns, m_stBtnReset
    };
    const HWND buf[] = {
        m_bufGroupSet, m_bufLblSize, m_bufCombo, m_bufChkSafe,
        m_bufGroupStat, m_bufLblRate, m_bufValRate,
        m_bufLblInLat, m_bufValInLat, m_bufLblOutLat, m_bufValOutLat,
        m_bufLblDaw, m_bufValDaw
    };
    const HWND vol[] = {
        m_volGroupOut, m_volLblOutMaster, m_volSldOutMaster, m_volValOutMaster, m_volChkOutMute,
        m_volGroupIn, m_volLblInMaster, m_volSldInMaster, m_volValInMaster, m_volChkInMute
    };
    const HWND info[] = { m_infoGroup, m_infoList };
    const HWND abt[] = {
        m_abtGroup, m_abtValVer, m_abtValBuild, m_abtValLicense,
        m_abtLinkGithub, m_abtAsioBadge, m_abtValTrademark
    };

    ShowControls(st, _countof(st), tabIndex == 0 ? SW_SHOW : SW_HIDE);
    ShowControls(buf, _countof(buf), tabIndex == 1 ? SW_SHOW : SW_HIDE);
    ShowControls(vol, _countof(vol), tabIndex == 2 ? SW_SHOW : SW_HIDE);
    ShowControls(info, _countof(info), tabIndex == 3 ? SW_SHOW : SW_HIDE);
    ShowControls(abt, _countof(abt), tabIndex == 4 ? SW_SHOW : SW_HIDE);
}

void DsOrcaPanelUi::UpdateSnapshot(const DsOrcaPanelSnapshot& snap)
{
    m_updatingUi = true;
    wchar_t buf[256] = {};

    // Status tab
    SetTextIfChanged(m_stValState, snap.connected ? L"Connected (USB High-Speed)" : L"Disconnected");
    if (snap.connected && snap.sampleRate > 0) {
        swprintf_s(buf, L"%u Hz", snap.sampleRate);
    } else {
        wcscpy_s(buf, L"N/A");
    }
    SetTextIfChanged(m_stValRate, buf);

    if (!snap.connected) {
        SetTextIfChanged(m_stValAsio, L"Disconnected");
    } else if (snap.asioClientOpen) {
        const wchar_t* name = snap.asioClientName[0] ? snap.asioClientName : L"Unknown Client";
        if (snap.asioClientBits > 0) {
            swprintf_s(buf, L"Active \x2014 %s (%u-bit, PID %u)", name, snap.asioClientBits, snap.asioClientPid);
        } else {
            swprintf_s(buf, L"Active \x2014 %s (PID %u)", name, snap.asioClientPid);
        }
        SetTextIfChanged(m_stValAsio, buf);
    } else {
        SetTextIfChanged(m_stValAsio, L"ASIO not active");
    }

    if (!snap.connected) {
        SetTextIfChanged(m_stValWdm, L"Disconnected");
    } else if (snap.wavertRenderActive && snap.wavertCaptureActive) {
        SetTextIfChanged(m_stValWdm, L"Playback + Capture Active");
    } else if (snap.wavertRenderActive) {
        SetTextIfChanged(m_stValWdm, L"Playback Active");
    } else if (snap.wavertCaptureActive) {
        SetTextIfChanged(m_stValWdm, L"Capture Active");
    } else {
        SetTextIfChanged(m_stValWdm, L"Idle");
    }

    swprintf_s(buf, L"%u", snap.xrunCount);
    SetTextIfChanged(m_stValXruns, buf);
    EnableWindow(m_stBtnReset, snap.connected ? TRUE : FALSE);

    // Buffer Settings tab
    if (SendMessageW(m_bufCombo, CB_GETDROPPEDSTATE, 0, 0) == 0) {
        for (int i = 0; i < static_cast<int>(_countof(kBufferSizes)); ++i) {
            if (kBufferSizes[i] == snap.preferredBufferSamples) {
                if (SendMessageW(m_bufCombo, CB_GETCURSEL, 0, 0) != i) {
                    SendMessageW(m_bufCombo, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
                }
                break;
            }
        }
    }
    SendMessageW(m_bufChkSafe, BM_SETCHECK, snap.safeMode ? BST_CHECKED : BST_UNCHECKED, 0);

    if (snap.connected && snap.sampleRate > 0) {
        swprintf_s(buf, L"%u Hz", snap.sampleRate);
    } else {
        wcscpy_s(buf, L"N/A");
    }
    SetTextIfChanged(m_bufValRate, buf);

    DsOrcaFormatLatencyText(snap.inputLatencySamples, snap.sampleRate, buf, _countof(buf));
    SetTextIfChanged(m_bufValInLat, buf);
    DsOrcaFormatLatencyText(snap.outputLatencySamples, snap.sampleRate, buf, _countof(buf));
    SetTextIfChanged(m_bufValOutLat, buf);
    SetTextIfChanged(m_bufValDaw, snap.asioClientOpen && snap.asioClientName[0] ? snap.asioClientName : L"None");

    // Info tab
    if (snap.connected) {
        SetListRow(m_infoList, 0, L"Manufacturer", snap.manufacturer[0] ? snap.manufacturer : L"Dolphin Sound");
        SetListRow(m_infoList, 1, L"Product", snap.product[0] ? snap.product : L"DS-ORCA MK3");
        swprintf_s(buf, L"0x%04X / 0x%04X", snap.vendorId, snap.productId);
        SetListRow(m_infoList, 2, L"VID / PID", buf);
        DsOrcaFormatBcdRevision(snap.bcdDevice, buf, _countof(buf));
        SetListRow(m_infoList, 3, L"Revision", buf);
        SetListRow(m_infoList, 4, L"Serial No", snap.serialNumber[0] ? snap.serialNumber : L"(none)");
    } else {
        for (int r = 0; r < 5; ++r) {
            ListView_SetItemText(m_infoList, r, 1, const_cast<LPWSTR>(L"Disconnected"));
        }
    }

    m_updatingUi = false;
}

void DsOrcaPanelUi::UpdateVolume(const DsOrcaVolumeState& vol)
{
    m_updatingUi = true;
    wchar_t pct[32] = {};

    EnableWindow(m_volSldOutMaster, vol.renderAvailable ? TRUE : FALSE);
    EnableWindow(m_volChkOutMute, vol.renderAvailable ? TRUE : FALSE);

    int mOut = static_cast<int>(vol.renderMaster * 100.0f + 0.5f);
    SendMessageW(m_volSldOutMaster, TBM_SETPOS, TRUE, mOut);
    swprintf_s(pct, L"%d%% (%.1f dB)", mOut, static_cast<double>(vol.renderMasterDb));
    SetTextIfChanged(m_volValOutMaster, pct);
    SendMessageW(m_volChkOutMute, BM_SETCHECK, vol.renderMute ? BST_CHECKED : BST_UNCHECKED, 0);

    EnableWindow(m_volSldInMaster, vol.captureAvailable ? TRUE : FALSE);
    EnableWindow(m_volChkInMute, vol.captureAvailable ? TRUE : FALSE);
    int mIn = static_cast<int>(vol.captureMaster * 100.0f + 0.5f);
    SendMessageW(m_volSldInMaster, TBM_SETPOS, TRUE, mIn);
    swprintf_s(pct, L"%d%% (%.1f dB)", mIn, static_cast<double>(vol.captureMasterDb));
    SetTextIfChanged(m_volValInMaster, pct);
    SendMessageW(m_volChkInMute, BM_SETCHECK, vol.captureMute ? BST_CHECKED : BST_UNCHECKED, 0);

    m_updatingUi = false;
}

bool DsOrcaPanelUi::HandleNotify(NMHDR* nmhdr, DsOrcaPanelBackend& backend)
{
    (void)backend;
    if (!nmhdr) return false;

    if (nmhdr->idFrom == IDC_TAB_MAIN && nmhdr->code == TCN_SELCHANGE) {
        int sel = TabCtrl_GetCurSel(m_tabCtrl);
        SelectTab(sel);
        return true;
    }

    if (nmhdr->idFrom == IDC_ABT_LINK_GITHUB &&
        (nmhdr->code == NM_CLICK || nmhdr->code == NM_RETURN)) {
        auto* link = reinterpret_cast<NMLINK*>(nmhdr);
        ShellExecuteW(m_parent, L"open", link->item.szUrl, nullptr, nullptr, SW_SHOWNORMAL);
        return true;
    }

    return false;
}

bool DsOrcaPanelUi::HandleCommand(WORD id, WORD code, HWND ctrl,
                                  DsOrcaPanelBackend& backend,
                                  DsOrcaVolumeManager& volume)
{
    (void)ctrl;
    if (m_updatingUi) return false;

    if (id == IDC_ST_BTN_RESET_XRUN && code == BN_CLICKED) {
        backend.ResetXruns();
        return true;
    }

    if (id == IDC_BUF_COMBO_SIZE && code == CBN_SELCHANGE) {
        LRESULT sel = SendMessageW(m_bufCombo, CB_GETCURSEL, 0, 0);
        if (sel >= 0) {
            LRESULT sz = SendMessageW(m_bufCombo, CB_GETITEMDATA, static_cast<WPARAM>(sel), 0);
            if (sz >= DSORCA_MIN_BUFFER_SAMPLES && sz <= DSORCA_MAX_BUFFER_SAMPLES) {
                backend.ApplyBufferSize(static_cast<uint32_t>(sz));
            }
        }
        return true;
    }

    if (id == IDC_BUF_CHK_SAFE_MODE && code == BN_CLICKED) {
        bool checked = (SendMessageW(m_bufChkSafe, BM_GETCHECK, 0, 0) == BST_CHECKED);
        backend.ApplySafeMode(checked);
        return true;
    }

    if (id == IDC_VOL_CHK_OUT_MUTE && code == BN_CLICKED) {
        bool checked = (SendMessageW(m_volChkOutMute, BM_GETCHECK, 0, 0) == BST_CHECKED);
        volume.SetRenderMute(checked);
        return true;
    }

    if (id == IDC_VOL_CHK_IN_MUTE && code == BN_CLICKED) {
        bool checked = (SendMessageW(m_volChkInMute, BM_GETCHECK, 0, 0) == BST_CHECKED);
        volume.SetCaptureMute(checked);
        return true;
    }

    return false;
}

bool DsOrcaPanelUi::HandleHScroll(HWND ctrl, DsOrcaVolumeManager& volume)
{
    if (m_updatingUi || !ctrl) return false;
    int pos = static_cast<int>(SendMessageW(ctrl, TBM_GETPOS, 0, 0));
    float scalar = static_cast<float>(pos) / 100.0f;

    if (ctrl == m_volSldOutMaster) {
        volume.SetRenderMaster(scalar);
        return true;
    }
    if (ctrl == m_volSldOutLeft) {
        volume.SetRenderChannel(0, scalar);
        return true;
    }
    if (ctrl == m_volSldOutRight) {
        volume.SetRenderChannel(1, scalar);
        return true;
    }
    if (ctrl == m_volSldInMaster) {
        volume.SetCaptureMaster(scalar);
        return true;
    }
    return false;
}

bool DsOrcaPanelUi::HandleDrawItem(const DRAWITEMSTRUCT* dis)
{
    if (!dis || dis->CtlID != IDC_ABT_ASIO_BADGE) return false;

    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;

    HBRUSH bgBrush = CreateSolidBrush(RGB(26, 32, 44));
    FillRect(hdc, &rc, bgBrush);
    DeleteObject(bgBrush);

    HPEN borderPen = CreatePen(PS_SOLID, 1, RGB(96, 165, 250));
    HPEN oldPen = static_cast<HPEN>(SelectObject(hdc, borderPen));
    HBRUSH oldBrush = static_cast<HBRUSH>(SelectObject(hdc, GetStockObject(NULL_BRUSH)));
    Rectangle(hdc, rc.left, rc.top, rc.right, rc.bottom);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(borderPen);

    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, RGB(241, 245, 249));
    HFONT oldFont = static_cast<HFONT>(SelectObject(hdc, m_boldFont));

    int dpi = GetSystemDpi();
    RECT rcTop = rc;
    rcTop.top += S(5, dpi);
    rcTop.bottom = rc.top + S(24, dpi);
    DrawTextW(hdc, L"< ASIO >", -1, &rcTop, DT_CENTER | DT_SINGLELINE | DT_VCENTER);

    SelectObject(hdc, m_font);
    SetTextColor(hdc, RGB(147, 197, 253));
    RECT rcBot = rc;
    rcBot.top = rc.top + S(24, dpi);
    rcBot.bottom -= S(4, dpi);
    DrawTextW(hdc, L"COMPATIBLE", -1, &rcBot, DT_CENTER | DT_SINGLELINE | DT_VCENTER);

    SelectObject(hdc, oldFont);
    return true;
}
