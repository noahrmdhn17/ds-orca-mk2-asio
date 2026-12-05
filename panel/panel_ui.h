#pragma once

#ifndef DSORCA_PANEL_UI_H
#define DSORCA_PANEL_UI_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "panel_backend.h"
#include "volume_endpoint.h"

enum DsOrcaIconState {
    DSORCA_ICON_DISCONNECTED = 0,
    DSORCA_ICON_READY        = 1,
    DSORCA_ICON_ACTIVE       = 2
};

HICON DsOrcaCreateStatusIcon(int sizePx, DsOrcaIconState state);

class DsOrcaPanelUi {
public:
    DsOrcaPanelUi();
    ~DsOrcaPanelUi();

    DsOrcaPanelUi(const DsOrcaPanelUi&) = delete;
    DsOrcaPanelUi& operator=(const DsOrcaPanelUi&) = delete;

    bool CreateControls(HWND parent, HINSTANCE hInst);
    void DestroyControls();

    void SelectTab(int tabIndex);
    int  GetSelectedTab() const { return m_currentTab; }

    void UpdateSnapshot(const DsOrcaPanelSnapshot& snap);
    void UpdateVolume(const DsOrcaVolumeState& vol);

    bool HandleNotify(NMHDR* nmhdr, DsOrcaPanelBackend& backend);
    bool HandleCommand(WORD id, WORD code, HWND ctrl,
                       DsOrcaPanelBackend& backend,
                       DsOrcaVolumeManager& volume);
    bool HandleHScroll(HWND ctrl, DsOrcaVolumeManager& volume);
    bool HandleDrawItem(const DRAWITEMSTRUCT* dis);

private:
    void ShowTabControls(int tabIndex);
    void CreateTabPageControls(HWND parent, HINSTANCE hInst);
    void PopulateBufferCombo();
    void InitInfoListView();

    HWND  m_parent;
    HWND  m_tabCtrl;
    HFONT m_font;
    HFONT m_boldFont;
    int   m_currentTab;
    bool  m_updatingUi;

    // Status tab
    HWND m_stGroup, m_stLblState, m_stValState;
    HWND m_stLblRate, m_stValRate;
    HWND m_stLblAsio, m_stValAsio;
    HWND m_stLblWdm, m_stValWdm;
    HWND m_stLblXruns, m_stValXruns, m_stBtnReset;

    // Buffer Settings tab
    HWND m_bufGroupSet, m_bufLblSize, m_bufCombo, m_bufChkSafe;
    HWND m_bufGroupStat, m_bufLblRate, m_bufValRate;
    HWND m_bufLblInLat, m_bufValInLat;
    HWND m_bufLblOutLat, m_bufValOutLat;
    HWND m_bufLblDaw, m_bufValDaw;

    // Volume tab
    HWND m_volGroupOut;
    HWND m_volLblOutMaster, m_volSldOutMaster, m_volValOutMaster;
    HWND m_volLblOutLeft, m_volSldOutLeft, m_volValOutLeft;
    HWND m_volLblOutRight, m_volSldOutRight, m_volValOutRight;
    HWND m_volChkOutMute;

    HWND m_volGroupIn;
    HWND m_volLblInMaster, m_volSldInMaster, m_volValInMaster;
    HWND m_volChkInMute;

    // Info tab
    HWND m_infoGroup, m_infoList;

    // About tab
    HWND m_abtGroup, m_abtValVer, m_abtValBuild, m_abtValLicense;
    HWND m_abtLinkGithub, m_abtAsioBadge, m_abtValTrademark;
};

#endif // DSORCA_PANEL_UI_H
