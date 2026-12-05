#include "volume_endpoint.h"

#include <functiondiscoverykeys_devpkey.h>
#include <propvarutil.h>
#include <wchar.h>

class DsOrcaVolumeManager::VolumeCallback : public IAudioEndpointVolumeCallback {
public:
    explicit VolumeCallback(HWND notifyWnd)
        : m_ref(1)
        , m_notifyWnd(notifyWnd)
    {
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IAudioEndpointVolumeCallback)) {
            *ppv = static_cast<IAudioEndpointVolumeCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override
    {
        return static_cast<ULONG>(InterlockedIncrement(&m_ref));
    }

    STDMETHODIMP_(ULONG) Release() override
    {
        LONG c = InterlockedDecrement(&m_ref);
        if (c == 0) delete this;
        return static_cast<ULONG>(c);
    }

    STDMETHODIMP OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA pNotify) override
    {
        (void)pNotify;
        if (m_notifyWnd && IsWindow(m_notifyWnd)) {
            PostMessageW(m_notifyWnd, WM_DSORCA_VOLUME_CHANGED, 0, 0);
        }
        return S_OK;
    }

private:
    LONG m_ref;
    HWND m_notifyWnd;
};

class DsOrcaVolumeManager::NotificationClient : public IMMNotificationClient {
public:
    explicit NotificationClient(HWND notifyWnd)
        : m_ref(1)
        , m_notifyWnd(notifyWnd)
    {
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override
    {
        return static_cast<ULONG>(InterlockedIncrement(&m_ref));
    }

    STDMETHODIMP_(ULONG) Release() override
    {
        LONG c = InterlockedDecrement(&m_ref);
        if (c == 0) delete this;
        return static_cast<ULONG>(c);
    }

    STDMETHODIMP OnDeviceStateChanged(LPCWSTR pwstrDeviceId, DWORD dwNewState) override
    {
        (void)pwstrDeviceId;
        (void)dwNewState;
        PostChange();
        return S_OK;
    }

    STDMETHODIMP OnDeviceAdded(LPCWSTR pwstrDeviceId) override
    {
        (void)pwstrDeviceId;
        PostChange();
        return S_OK;
    }

    STDMETHODIMP OnDeviceRemoved(LPCWSTR pwstrDeviceId) override
    {
        (void)pwstrDeviceId;
        PostChange();
        return S_OK;
    }

    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR pwstrDefaultDeviceId) override
    {
        (void)flow;
        (void)role;
        (void)pwstrDefaultDeviceId;
        return S_OK;
    }

    STDMETHODIMP OnPropertyValueChanged(LPCWSTR pwstrDeviceId, const PROPERTYKEY key) override
    {
        (void)pwstrDeviceId;
        (void)key;
        return S_OK;
    }

private:
    void PostChange()
    {
        if (m_notifyWnd && IsWindow(m_notifyWnd)) {
            PostMessageW(m_notifyWnd, WM_DSORCA_VOLUME_CHANGED, 1, 0);
        }
    }

    LONG m_ref;
    HWND m_notifyWnd;
};

DsOrcaVolumeManager::DsOrcaVolumeManager()
    : m_notifyWnd(nullptr)
    , m_enumerator(nullptr)
    , m_devNotify(nullptr)
    , m_renderVol(nullptr)
    , m_renderCb(nullptr)
    , m_captureVol(nullptr)
    , m_captureCb(nullptr)
{
}

DsOrcaVolumeManager::~DsOrcaVolumeManager()
{
    Shutdown();
}

bool DsOrcaVolumeManager::Initialize(HWND notifyWnd)
{
    m_notifyWnd = notifyWnd;
    HRESULT hr = CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(&m_enumerator));
    if (FAILED(hr) || !m_enumerator) {
        return false;
    }

    m_devNotify = new NotificationClient(notifyWnd);
    m_enumerator->RegisterEndpointNotificationCallback(m_devNotify);
    RefreshEndpoints();
    return true;
}

void DsOrcaVolumeManager::Shutdown()
{
    ReleaseEndpoints();
    if (m_enumerator) {
        if (m_devNotify) {
            m_enumerator->UnregisterEndpointNotificationCallback(m_devNotify);
        }
        m_enumerator->Release();
        m_enumerator = nullptr;
    }
    if (m_devNotify) {
        m_devNotify->Release();
        m_devNotify = nullptr;
    }
    m_notifyWnd = nullptr;
}

void DsOrcaVolumeManager::ReleaseEndpoints()
{
    if (m_renderVol) {
        if (m_renderCb) {
            m_renderVol->UnregisterControlChangeNotify(m_renderCb);
        }
        m_renderVol->Release();
        m_renderVol = nullptr;
    }
    if (m_renderCb) {
        m_renderCb->Release();
        m_renderCb = nullptr;
    }

    if (m_captureVol) {
        if (m_captureCb) {
            m_captureVol->UnregisterControlChangeNotify(m_captureCb);
        }
        m_captureVol->Release();
        m_captureVol = nullptr;
    }
    if (m_captureCb) {
        m_captureCb->Release();
        m_captureCb = nullptr;
    }
}

bool DsOrcaVolumeManager::BindEndpoint(EDataFlow flow, IAudioEndpointVolume** outVol, VolumeCallback** outCb)
{
    if (!m_enumerator || !outVol || !outCb) return false;
    *outVol = nullptr;
    *outCb = nullptr;

    IMMDeviceCollection* col = nullptr;
    HRESULT hr = m_enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &col);
    if (FAILED(hr) || !col) return false;

    UINT count = 0;
    col->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(col->Item(i, &dev)) || !dev) continue;

        IPropertyStore* props = nullptr;
        bool matched = false;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
            PROPVARIANT var;
            PropVariantInit(&var);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &var)) &&
                var.vt == VT_LPWSTR && var.pwszVal) {
                if (wcsstr(var.pwszVal, L"DS-ORCA MK3") != nullptr) {
                    matched = true;
                }
            }
            PropVariantClear(&var);
            props->Release();
        }

        if (matched) {
            IAudioEndpointVolume* vol = nullptr;
            if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL,
                                        nullptr, reinterpret_cast<void**>(&vol))) && vol) {
                auto* cb = new VolumeCallback(m_notifyWnd);
                vol->RegisterControlChangeNotify(cb);
                *outVol = vol;
                *outCb = cb;
                dev->Release();
                col->Release();
                return true;
            }
        }
        dev->Release();
    }

    col->Release();
    return false;
}

void DsOrcaVolumeManager::RefreshEndpoints()
{
    ReleaseEndpoints();
    BindEndpoint(eRender, &m_renderVol, &m_renderCb);
    BindEndpoint(eCapture, &m_captureVol, &m_captureCb);
}

bool DsOrcaVolumeManager::GetState(DsOrcaVolumeState* out) const
{
    if (!out) return false;
    ZeroMemory(out, sizeof(*out));

    if (m_renderVol) {
        out->renderAvailable = true;
        m_renderVol->GetMasterVolumeLevelScalar(&out->renderMaster);
        m_renderVol->GetMasterVolumeLevel(&out->renderMasterDb);
        UINT ch = 0;
        if (SUCCEEDED(m_renderVol->GetChannelCount(&ch)) && ch >= 2) {
            m_renderVol->GetChannelVolumeLevelScalar(0, &out->renderLeft);
            m_renderVol->GetChannelVolumeLevelScalar(1, &out->renderRight);
        } else {
            out->renderLeft = out->renderMaster;
            out->renderRight = out->renderMaster;
        }
        BOOL muted = FALSE;
        m_renderVol->GetMute(&muted);
        out->renderMute = (muted != FALSE);
    }

    if (m_captureVol) {
        out->captureAvailable = true;
        m_captureVol->GetMasterVolumeLevelScalar(&out->captureMaster);
        m_captureVol->GetMasterVolumeLevel(&out->captureMasterDb);
        BOOL muted = FALSE;
        m_captureVol->GetMute(&muted);
        out->captureMute = (muted != FALSE);
    }

    return out->renderAvailable || out->captureAvailable;
}

bool DsOrcaVolumeManager::SetRenderMaster(float scalar)
{
    if (!m_renderVol) return false;
    return SUCCEEDED(m_renderVol->SetMasterVolumeLevelScalar(scalar, nullptr));
}

bool DsOrcaVolumeManager::SetRenderChannel(UINT channel, float scalar)
{
    if (!m_renderVol) return false;
    UINT ch = 0;
    if (FAILED(m_renderVol->GetChannelCount(&ch)) || channel >= ch) return false;
    return SUCCEEDED(m_renderVol->SetChannelVolumeLevelScalar(channel, scalar, nullptr));
}

bool DsOrcaVolumeManager::SetRenderMute(bool mute)
{
    if (!m_renderVol) return false;
    return SUCCEEDED(m_renderVol->SetMute(mute ? TRUE : FALSE, nullptr));
}

bool DsOrcaVolumeManager::SetCaptureMaster(float scalar)
{
    if (!m_captureVol) return false;
    return SUCCEEDED(m_captureVol->SetMasterVolumeLevelScalar(scalar, nullptr));
}

bool DsOrcaVolumeManager::SetCaptureMute(bool mute)
{
    if (!m_captureVol) return false;
    return SUCCEEDED(m_captureVol->SetMute(mute ? TRUE : FALSE, nullptr));
}
