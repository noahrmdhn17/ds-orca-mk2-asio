#pragma once

#ifndef DSORCA_VOLUME_ENDPOINT_H
#define DSORCA_VOLUME_ENDPOINT_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>

#define WM_DSORCA_VOLUME_CHANGED (WM_APP + 10)

struct DsOrcaVolumeState {
    bool  renderAvailable;
    float renderMaster;   // 0.0f .. 1.0f
    float renderMasterDb; // dB
    float renderLeft;     // 0.0f .. 1.0f
    float renderRight;    // 0.0f .. 1.0f
    bool  renderMute;

    bool  captureAvailable;
    float captureMaster;  // 0.0f .. 1.0f
    float captureMasterDb;// dB
    bool  captureMute;
};

class DsOrcaVolumeManager {
public:
    DsOrcaVolumeManager();
    ~DsOrcaVolumeManager();

    DsOrcaVolumeManager(const DsOrcaVolumeManager&) = delete;
    DsOrcaVolumeManager& operator=(const DsOrcaVolumeManager&) = delete;

    bool Initialize(HWND notifyWnd);
    void Shutdown();
    void RefreshEndpoints();

    bool GetState(DsOrcaVolumeState* out) const;
    bool SetRenderMaster(float scalar);
    bool SetRenderChannel(UINT channel, float scalar);
    bool SetRenderMute(bool mute);
    bool SetCaptureMaster(float scalar);
    bool SetCaptureMute(bool mute);

private:
    class NotificationClient;
    class VolumeCallback;

    void ReleaseEndpoints();
    bool BindEndpoint(EDataFlow flow, IAudioEndpointVolume** outVol, VolumeCallback** outCb);

    HWND                  m_notifyWnd;
    IMMDeviceEnumerator*  m_enumerator;
    NotificationClient*   m_devNotify;
    IAudioEndpointVolume* m_renderVol;
    VolumeCallback*       m_renderCb;
    IAudioEndpointVolume* m_captureVol;
    VolumeCallback*       m_captureCb;
};

#endif // DSORCA_VOLUME_ENDPOINT_H
