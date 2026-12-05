#pragma once

#ifndef DSORCA_PANEL_IPC_H
#define DSORCA_PANEL_IPC_H

// Shared IPC constants between ds_orca_asio{32,64}.dll and ds_orca_panel.exe.

#define DSORCA_PANEL_WND_CLASS       L"DsOrcaControlPanelWndClass"
#define DSORCA_PANEL_REG_PATH        L"Software\\DS-ORCA-MK3"
#define DSORCA_PANEL_REG_VALUE       L"PanelPath"

#define DSORCA_ASIO_REG_PATH         L"Software\\DS-ORCA-MK3\\ASIO"
#define DSORCA_ASIO_VAL_BUFFER       L"BufferSamples"
#define DSORCA_ASIO_VAL_SAFE_MODE    L"SafeMode"
#define DSORCA_ASIO_VAL_CONFIG_GEN   L"ConfigGeneration"

#define DSORCA_CONFIG_CHANGED_EVENT  L"Local\\DsOrcaAsioConfigChangedEvent"
#define DSORCA_WM_SHOW_PANEL_MSG     L"DsOrcaShowControlPanelMsg"

enum DsOrcaPanelTab {
    DSORCA_TAB_STATUS      = 0,
    DSORCA_TAB_BUFFER      = 1,
    DSORCA_TAB_ROUTING     = 2,
    DSORCA_TAB_DIAGNOSTICS = 3,
    DSORCA_TAB_ABOUT       = 4
};

#endif // DSORCA_PANEL_IPC_H
