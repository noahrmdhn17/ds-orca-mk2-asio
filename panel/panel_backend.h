#pragma once

#ifndef DSORCA_PANEL_BACKEND_H
#define DSORCA_PANEL_BACKEND_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#include "../shared/dsorca_ioctl.h"
#include "../shared/dsorca_panel_ipc.h"

struct DsOrcaPanelSnapshot {
    bool     connected;
    bool     streaming;
    uint32_t sampleRate;
    uint32_t bufferSamples;
    uint32_t preferredBufferSamples;
    bool     safeMode;
    uint32_t xrunCount;
    uint32_t inputLatencySamples;
    uint32_t outputLatencySamples;
    bool     asioClientOpen;
    bool     asioStreaming;
    uint32_t asioClientPid;
    uint32_t asioClientBits;
    wchar_t  asioClientName[64];
    bool     wavertRenderActive;
    bool     wavertCaptureActive;
    uint16_t vendorId;
    uint16_t productId;
    uint16_t bcdDevice;
    bool     usbSpeedHigh;
    uint32_t driverVersionPacked;
    wchar_t  manufacturer[64];
    wchar_t  product[64];
    wchar_t  serialNumber[64];
};

struct DsOrcaPanelCliOptions {
    bool minimized;
    bool exitExisting;
    bool selfTest;
    int  initialTab; // 0..4, or -1 if unspecified
};

// Pure, unit-testable formatting & CLI helpers
void DsOrcaFormatTrayTooltip(const DsOrcaPanelSnapshot& snap, wchar_t* out, size_t cch);
void DsOrcaFormatLatencyText(uint32_t samples, uint32_t sampleRate, wchar_t* out, size_t cch);
void DsOrcaFormatBcdRevision(uint16_t bcdDevice, wchar_t* out, size_t cch);
bool DsOrcaParsePanelCli(int argc, wchar_t** argv, DsOrcaPanelCliOptions* out);
bool DsOrcaIsCtrlDisconnectError(DWORD err);

class DsOrcaPanelBackend {
public:
    DsOrcaPanelBackend();
    ~DsOrcaPanelBackend();

    DsOrcaPanelBackend(const DsOrcaPanelBackend&) = delete;
    DsOrcaPanelBackend& operator=(const DsOrcaPanelBackend&) = delete;

    bool EnsureConnected(HWND notifyWnd);
    void Disconnect();
    bool IsConnected() const { return m_ctrlHandle != INVALID_HANDLE_VALUE; }
    HANDLE GetHandle() const { return m_ctrlHandle; }

    bool QuerySnapshot(DsOrcaPanelSnapshot* out);
    bool ApplyBufferSize(uint32_t bufferSamples);
    bool ApplySafeMode(bool enabled);
    bool ResetXruns();

    void ReadAsioRegistrySettings(uint32_t* outBufferSamples, bool* outSafeMode);

private:
    bool WriteAsioRegistrySettings(uint32_t bufferSamples, bool safeMode);
    void SignalConfigChangedEvent();

    HANDLE    m_ctrlHandle;
    HDEVNOTIFY m_handleNotify;
};

#endif // DSORCA_PANEL_BACKEND_H
