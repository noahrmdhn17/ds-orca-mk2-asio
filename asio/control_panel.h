#pragma once

#include <stdint.h>
#include <windows.h>

struct DsOrcaPanelStatus {
    bool connected;
    bool streaming;
    uint32_t sampleRate;
    uint32_t hwInLatencySamples;
    uint32_t hwOutLatencySamples;
    uint32_t xrunCount;
};

typedef void (*PFN_DsOrcaQueryPanelStatus)(void* userCtx, DsOrcaPanelStatus* outStatus);
typedef void (*PFN_DsOrcaOnBufferSizeApplied)(void* userCtx, uint32_t newBufferSamples);

struct DsOrcaControlPanelContext {
    void* userCtx;
    PFN_DsOrcaQueryPanelStatus queryStatus;
    PFN_DsOrcaOnBufferSizeApplied onApplied;
    bool initialized;
    uint32_t selectedBufferSamples;
};

bool DsOrcaIsValidBufferSamples(uint32_t samples);
uint32_t DsOrcaLoadBufferSamplesFromRegistry();
bool DsOrcaSaveBufferSamplesToRegistry(uint32_t samples);
void DsOrcaSaveBufferSizeWithoutNotify(uint32_t samples);
bool DsOrcaLoadSafeModeFromRegistry();
bool DsOrcaSaveSafeModeToRegistry(bool safeMode);
uint32_t DsOrcaLoadConfigGeneration();
void DsOrcaNotifyExternalConfigChanged();
bool DsOrcaResolveInstalledPanelPath(wchar_t* outBuf, size_t cch);
INT_PTR DsOrcaShowControlPanel(HMODULE hModule, HWND hwndParent, DsOrcaControlPanelContext* ctx);
