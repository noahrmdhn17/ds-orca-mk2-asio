#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0603
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x06030000
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>
#include <initguid.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <propidl.h>
#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <string>
#include <vector>

static void FailCheck(const char* expr, const char* file, int line) {
    std::fprintf(stderr, "FAIL: %s (%s:%d)\n", expr, file, line);
    std::fflush(stderr);
    std::exit(1);
}

#define TEST_ASSERT(cond) \
    do { \
        if (!(cond)) { \
            FailCheck(#cond, __FILE__, __LINE__); \
        } \
    } while (0)

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ~ComPtr() { Reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            Reset();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    void Reset() {
        if (ptr_ != nullptr) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

    T** Put() {
        Reset();
        return &ptr_;
    }

    void** PutVoid() {
        return reinterpret_cast<void**>(Put());
    }

    T* Get() const { return ptr_; }
    T* operator->() const { return ptr_; }
    explicit operator bool() const { return ptr_ != nullptr; }

private:
    T* ptr_ = nullptr;
};

struct CoTaskMemFreeGuard {
    void* ptr = nullptr;
    ~CoTaskMemFreeGuard() {
        if (ptr != nullptr) {
            CoTaskMemFree(ptr);
        }
    }
};

struct PropVariantGuard {
    PROPVARIANT pv{};
    PropVariantGuard() { PropVariantInit(&pv); }
    ~PropVariantGuard() { PropVariantClear(&pv); }
};

enum class MixSampleKind {
    Unsupported = 0,
    Float32,
    Pcm16,
    Pcm24Packed,
    Pcm24In32,
    Pcm32
};

struct MixFormatInfo {
    MixSampleKind kind = MixSampleKind::Unsupported;
    uint16_t channels = 0;
    uint32_t sampleRate = 0;
    uint16_t bitsPerSample = 0;
    uint16_t validBitsPerSample = 0;
    uint16_t blockAlign = 0;
};

enum class PlayerCommand {
    None = 0,
    SelfTest,
    CheckEndpoints,
    VerifyCaptureLive,
    Play
};

struct CliOptions {
    PlayerCommand cmd = PlayerCommand::None;
    std::wstring matchSubstr = L"DS-ORCA MK3";
    uint32_t seconds = 10;
    bool secondsExplicit = false;
    double freqHz = 440.0;
    double amplitude = 0.25;
    std::wstring readyFile;
};

static double ClampUnit(double v) {
    if (v > 1.0) return 1.0;
    if (v < -1.0) return -1.0;
    return v;
}

static bool ParseMixFormat(const WAVEFORMATEX* wfx, MixFormatInfo& outInfo) {
    outInfo = MixFormatInfo{};
    if (wfx == nullptr || wfx->nChannels == 0 || wfx->nSamplesPerSec == 0) {
        return false;
    }
    if ((wfx->wBitsPerSample % 8u) != 0u || wfx->wBitsPerSample == 0u) {
        return false;
    }
    const uint16_t expectedBlockAlign = static_cast<uint16_t>(wfx->nChannels * (wfx->wBitsPerSample / 8u));
    if (wfx->nBlockAlign != expectedBlockAlign) {
        return false;
    }

    MixSampleKind kind = MixSampleKind::Unsupported;
    uint16_t validBits = wfx->wBitsPerSample;

    if (wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        if (wfx->wBitsPerSample == 32u) {
            kind = MixSampleKind::Float32;
        }
    } else if (wfx->wFormatTag == WAVE_FORMAT_PCM) {
        if (wfx->wBitsPerSample == 16u) {
            kind = MixSampleKind::Pcm16;
        } else if (wfx->wBitsPerSample == 24u) {
            kind = MixSampleKind::Pcm24Packed;
        } else if (wfx->wBitsPerSample == 32u) {
            kind = MixSampleKind::Pcm32;
        }
    } else if (wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        if (wfx->cbSize < (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
            return false;
        }
        const auto* wfxt = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wfx);
        if (wfxt->Samples.wValidBitsPerSample != 0u) {
            validBits = wfxt->Samples.wValidBitsPerSample;
        }
        if (validBits > wfx->wBitsPerSample) {
            return false;
        }
        if (IsEqualGUID(wfxt->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) {
            if (wfx->wBitsPerSample == 32u && validBits == 32u) {
                kind = MixSampleKind::Float32;
            }
        } else if (IsEqualGUID(wfxt->SubFormat, KSDATAFORMAT_SUBTYPE_PCM)) {
            if (wfx->wBitsPerSample == 16u && validBits == 16u) {
                kind = MixSampleKind::Pcm16;
            } else if (wfx->wBitsPerSample == 24u && validBits == 24u) {
                kind = MixSampleKind::Pcm24Packed;
            } else if (wfx->wBitsPerSample == 32u && validBits == 24u) {
                kind = MixSampleKind::Pcm24In32;
            } else if (wfx->wBitsPerSample == 32u && validBits == 32u) {
                kind = MixSampleKind::Pcm32;
            }
        }
    }

    if (kind == MixSampleKind::Unsupported) {
        return false;
    }

    outInfo.kind = kind;
    outInfo.channels = wfx->nChannels;
    outInfo.sampleRate = wfx->nSamplesPerSec;
    outInfo.bitsPerSample = wfx->wBitsPerSample;
    outInfo.validBitsPerSample = validBits;
    outInfo.blockAlign = wfx->nBlockAlign;
    return true;
}

static const char* MixKindName(MixSampleKind kind) {
    switch (kind) {
    case MixSampleKind::Float32:     return "IEEE_FLOAT 32-bit";
    case MixSampleKind::Pcm16:       return "PCM 16-bit";
    case MixSampleKind::Pcm24Packed: return "PCM 24-bit packed";
    case MixSampleKind::Pcm24In32:   return "PCM 24-in-32";
    case MixSampleKind::Pcm32:       return "PCM 32-bit";
    default:                         return "Unsupported";
    }
}

static int32_t QuantizeSigned(double unitSample, int64_t minVal, int64_t maxVal, double fullScale) {
    const double clamped = ClampUnit(unitSample);
    long long scaled = std::llround(clamped * fullScale);
    if (scaled < minVal) scaled = minVal;
    if (scaled > maxVal) scaled = maxVal;
    return static_cast<int32_t>(scaled);
}

static bool EncodeChannelSample(MixSampleKind kind, double unitSample, uint8_t* dst) {
    switch (kind) {
    case MixSampleKind::Float32: {
        const float f = static_cast<float>(ClampUnit(unitSample));
        std::memcpy(dst, &f, sizeof(f));
        return true;
    }
    case MixSampleKind::Pcm16: {
        const int16_t s = static_cast<int16_t>(QuantizeSigned(unitSample, -32768LL, 32767LL, 32768.0));
        std::memcpy(dst, &s, sizeof(s));
        return true;
    }
    case MixSampleKind::Pcm24Packed: {
        const int32_t s = QuantizeSigned(unitSample, -8388608LL, 8388607LL, 8388608.0);
        const uint32_t u = static_cast<uint32_t>(s);
        dst[0] = static_cast<uint8_t>(u & 0xFFu);
        dst[1] = static_cast<uint8_t>((u >> 8) & 0xFFu);
        dst[2] = static_cast<uint8_t>((u >> 16) & 0xFFu);
        return true;
    }
    case MixSampleKind::Pcm24In32: {
        const int32_t s = QuantizeSigned(unitSample, -8388608LL, 8388607LL, 8388608.0);
        const uint32_t shifted = static_cast<uint32_t>(s) << 8;
        std::memcpy(dst, &shifted, sizeof(shifted));
        return true;
    }
    case MixSampleKind::Pcm32: {
        const int32_t s = QuantizeSigned(unitSample, -2147483648LL, 2147483647LL, 2147483648.0);
        std::memcpy(dst, &s, sizeof(s));
        return true;
    }
    default:
        return false;
    }
}

static bool DecodeChannelSampleAbs(MixSampleKind kind, const uint8_t* src, double& outAbs, bool& outNonZero) {
    switch (kind) {
    case MixSampleKind::Float32: {
        float f = 0.0f;
        std::memcpy(&f, src, sizeof(f));
        outNonZero = (f != 0.0f);
        outAbs = std::fabs(static_cast<double>(f));
        return true;
    }
    case MixSampleKind::Pcm16: {
        int16_t s = 0;
        std::memcpy(&s, src, sizeof(s));
        outNonZero = (s != 0);
        outAbs = std::fabs(static_cast<double>(s) / 32768.0);
        return true;
    }
    case MixSampleKind::Pcm24Packed: {
        uint32_t u = static_cast<uint32_t>(src[0]) |
                     (static_cast<uint32_t>(src[1]) << 8) |
                     (static_cast<uint32_t>(src[2]) << 16);
        if (u & 0x00800000u) {
            u |= 0xFF000000u;
        }
        const int32_t s = static_cast<int32_t>(u);
        outNonZero = (s != 0);
        outAbs = std::fabs(static_cast<double>(s) / 8388608.0);
        return true;
    }
    case MixSampleKind::Pcm24In32: {
        int32_t raw = 0;
        std::memcpy(&raw, src, sizeof(raw));
        const int32_t s = raw >> 8;
        outNonZero = (s != 0);
        outAbs = std::fabs(static_cast<double>(s) / 8388608.0);
        return true;
    }
    case MixSampleKind::Pcm32: {
        int32_t s = 0;
        std::memcpy(&s, src, sizeof(s));
        outNonZero = (s != 0);
        outAbs = std::fabs(static_cast<double>(s) / 2147483648.0);
        return true;
    }
    default:
        return false;
    }
}

static bool EncodeStereoSineFrame(const MixFormatInfo& fmt, double sampleL, double sampleR, uint8_t* dstFrame) {
    if (dstFrame == nullptr || fmt.kind == MixSampleKind::Unsupported || fmt.channels == 0u) {
        return false;
    }
    const size_t bytesPerSample = static_cast<size_t>(fmt.bitsPerSample / 8u);
    if (bytesPerSample == 0u || fmt.blockAlign != bytesPerSample * fmt.channels) {
        return false;
    }
    for (uint16_t ch = 0; ch < fmt.channels; ++ch) {
        const double val = (ch == 0u) ? sampleL : ((ch == 1u) ? sampleR : 0.0);
        if (!EncodeChannelSample(fmt.kind, val, dstFrame + ch * bytesPerSample)) {
            return false;
        }
    }
    return true;
}

static double RenderSineBlock(
    const MixFormatInfo& fmt,
    double freqHz,
    double amplitude,
    double phaseRad,
    uint32_t frameCount,
    uint8_t* dstBuffer) {
    const double kTwoPi = 6.28318530717958647692;
    if (dstBuffer == nullptr || fmt.sampleRate == 0u || fmt.kind == MixSampleKind::Unsupported) {
        return phaseRad;
    }
    const double dPhase = kTwoPi * freqHz / static_cast<double>(fmt.sampleRate);
    for (uint32_t i = 0; i < frameCount; ++i) {
        const double sample = amplitude * std::sin(phaseRad);
        EncodeStereoSineFrame(fmt, sample, sample, dstBuffer + static_cast<size_t>(i) * fmt.blockAlign);
        phaseRad = std::fmod(phaseRad + dPhase, kTwoPi);
        if (phaseRad < 0.0) {
            phaseRad += kTwoPi;
        }
    }
    return phaseRad;
}

static bool MeasureBufferPeak(
    const MixFormatInfo& fmt,
    const uint8_t* buffer,
    uint32_t frameCount,
    double& outPeakAbs,
    uint64_t& outNonZeroSamples) {
    outPeakAbs = 0.0;
    outNonZeroSamples = 0;
    if (buffer == nullptr || fmt.kind == MixSampleKind::Unsupported || fmt.channels == 0u) {
        return false;
    }
    const size_t bytesPerSample = static_cast<size_t>(fmt.bitsPerSample / 8u);
    for (uint32_t f = 0; f < frameCount; ++f) {
        const uint8_t* frame = buffer + static_cast<size_t>(f) * fmt.blockAlign;
        for (uint16_t ch = 0; ch < fmt.channels; ++ch) {
            double absVal = 0.0;
            bool nonZero = false;
            if (!DecodeChannelSampleAbs(fmt.kind, frame + ch * bytesPerSample, absVal, nonZero)) {
                return false;
            }
            if (nonZero) {
                ++outNonZeroSamples;
            }
            if (absVal > outPeakAbs) {
                outPeakAbs = absVal;
            }
        }
    }
    return true;
}

static bool ContainsInsensitive(const wchar_t* haystack, const wchar_t* needle) {
    if (haystack == nullptr || needle == nullptr || needle[0] == L'\0') {
        return false;
    }
    const size_t nLen = std::wcslen(needle);
    const size_t hLen = std::wcslen(haystack);
    if (nLen > hLen) {
        return false;
    }
    for (size_t i = 0; i <= hLen - nLen; ++i) {
        bool match = true;
        for (size_t j = 0; j < nLen; ++j) {
            if (std::towlower(haystack[i + j]) != std::towlower(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

static bool IsMatchingEndpoint(
    const wchar_t* friendlyName,
    const wchar_t* ifaceFriendlyName,
    const wchar_t* deviceDesc,
    DWORD state,
    const wchar_t* matchSubstr) {
    if (state != DEVICE_STATE_ACTIVE || matchSubstr == nullptr || matchSubstr[0] == L'\0') {
        return false;
    }
    return ContainsInsensitive(friendlyName, matchSubstr) ||
           ContainsInsensitive(ifaceFriendlyName, matchSubstr) ||
           ContainsInsensitive(deviceDesc, matchSubstr);
}

static bool ParseCliArgs(int argc, wchar_t* argv[], CliOptions& outOpts, std::string& outError) {
    outOpts = CliOptions{};
    outError.clear();

    for (int i = 1; i < argc; ++i) {
        const wchar_t* arg = argv[i];
        if (std::wcscmp(arg, L"--self-test") == 0) {
            outOpts.cmd = PlayerCommand::SelfTest;
        } else if (std::wcscmp(arg, L"--check-endpoints") == 0) {
            outOpts.cmd = PlayerCommand::CheckEndpoints;
        } else if (std::wcscmp(arg, L"--verify-capture-live") == 0) {
            outOpts.cmd = PlayerCommand::VerifyCaptureLive;
            if (!outOpts.secondsExplicit) {
                outOpts.seconds = 2;
            }
        } else if (std::wcscmp(arg, L"--play") == 0) {
            outOpts.cmd = PlayerCommand::Play;
            if (!outOpts.secondsExplicit) {
                outOpts.seconds = 10;
            }
        } else if (std::wcscmp(arg, L"--seconds") == 0 && i + 1 < argc) {
            long val = std::wcstol(argv[++i], nullptr, 10);
            if (val <= 0 || val > 86400) {
                outError = "Invalid --seconds value (expected 1..86400)";
                return false;
            }
            outOpts.seconds = static_cast<uint32_t>(val);
            outOpts.secondsExplicit = true;
        } else if (std::wcscmp(arg, L"--match") == 0 && i + 1 < argc) {
            outOpts.matchSubstr = argv[++i];
            if (outOpts.matchSubstr.empty()) {
                outError = "Empty --match value";
                return false;
            }
        } else if (std::wcscmp(arg, L"--freq") == 0 && i + 1 < argc) {
            double f = std::wcstod(argv[++i], nullptr);
            if (!(f > 0.0 && f < 100000.0)) {
                outError = "Invalid --freq value";
                return false;
            }
            outOpts.freqHz = f;
        } else if (std::wcscmp(arg, L"--amp") == 0 && i + 1 < argc) {
            double a = std::wcstod(argv[++i], nullptr);
            if (!(a >= 0.0 && a <= 1.0)) {
                outError = "Invalid --amp value (expected 0.0..1.0)";
                return false;
            }
            outOpts.amplitude = a;
        } else if (std::wcscmp(arg, L"--ready-file") == 0 && i + 1 < argc) {
            outOpts.readyFile = argv[++i];
        } else {
            outError = "Unknown or incomplete argument";
            return false;
        }
    }

    if (outOpts.cmd == PlayerCommand::None) {
        outError = "Specify one of --self-test, --check-endpoints, --verify-capture-live, or --play";
        return false;
    }
    return true;
}

static WAVEFORMATEXTENSIBLE MakeWaveFmtExt(
    const GUID& subFormat,
    uint16_t channels,
    uint32_t sampleRate,
    uint16_t bitsPerSample,
    uint16_t validBitsPerSample) {
    WAVEFORMATEXTENSIBLE wfxt{};
    wfxt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wfxt.Format.nChannels = channels;
    wfxt.Format.nSamplesPerSec = sampleRate;
    wfxt.Format.wBitsPerSample = bitsPerSample;
    wfxt.Format.nBlockAlign = static_cast<WORD>(channels * (bitsPerSample / 8u));
    wfxt.Format.nAvgBytesPerSec = sampleRate * wfxt.Format.nBlockAlign;
    wfxt.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wfxt.Samples.wValidBitsPerSample = validBitsPerSample;
    wfxt.dwChannelMask = (channels == 1u) ? SPEAKER_FRONT_CENTER : (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT);
    wfxt.SubFormat = subFormat;
    return wfxt;
}

static int RunSelfTests() {
    std::printf("=== DS-ORCA MK3 WASAPI Player Offline Self-Test ===\n");

    // 1. ParseMixFormat tests for all Windows 8.1 Shared Mix Formats
    {
        WAVEFORMATEXTENSIBLE f32 = MakeWaveFmtExt(KSDATAFORMAT_SUBTYPE_IEEE_FLOAT, 2, 48000, 32, 32);
        MixFormatInfo info{};
        TEST_ASSERT(ParseMixFormat(&f32.Format, info));
        TEST_ASSERT(info.kind == MixSampleKind::Float32);
        TEST_ASSERT(info.channels == 2 && info.sampleRate == 48000 && info.blockAlign == 8);

        WAVEFORMATEX legacyF32{};
        legacyF32.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        legacyF32.nChannels = 2;
        legacyF32.nSamplesPerSec = 44100;
        legacyF32.wBitsPerSample = 32;
        legacyF32.nBlockAlign = 8;
        legacyF32.nAvgBytesPerSec = 44100u * 8u;
        TEST_ASSERT(ParseMixFormat(&legacyF32, info));
        TEST_ASSERT(info.kind == MixSampleKind::Float32 && info.sampleRate == 44100);

        WAVEFORMATEXTENSIBLE p16 = MakeWaveFmtExt(KSDATAFORMAT_SUBTYPE_PCM, 2, 48000, 16, 16);
        TEST_ASSERT(ParseMixFormat(&p16.Format, info));
        TEST_ASSERT(info.kind == MixSampleKind::Pcm16 && info.blockAlign == 4);

        WAVEFORMATEXTENSIBLE p24 = MakeWaveFmtExt(KSDATAFORMAT_SUBTYPE_PCM, 2, 96000, 24, 24);
        TEST_ASSERT(ParseMixFormat(&p24.Format, info));
        TEST_ASSERT(info.kind == MixSampleKind::Pcm24Packed && info.blockAlign == 6);

        WAVEFORMATEXTENSIBLE p24in32 = MakeWaveFmtExt(KSDATAFORMAT_SUBTYPE_PCM, 2, 48000, 32, 24);
        TEST_ASSERT(ParseMixFormat(&p24in32.Format, info));
        TEST_ASSERT(info.kind == MixSampleKind::Pcm24In32 && info.blockAlign == 8);

        WAVEFORMATEXTENSIBLE p32 = MakeWaveFmtExt(KSDATAFORMAT_SUBTYPE_PCM, 2, 192000, 32, 32);
        TEST_ASSERT(ParseMixFormat(&p32.Format, info));
        TEST_ASSERT(info.kind == MixSampleKind::Pcm32 && info.blockAlign == 8);

        WAVEFORMATEX bad{};
        bad.wFormatTag = WAVE_FORMAT_ALAW;
        bad.nChannels = 2;
        bad.nSamplesPerSec = 8000;
        bad.wBitsPerSample = 8;
        bad.nBlockAlign = 2;
        TEST_ASSERT(!ParseMixFormat(&bad, info));
    }
    std::printf("[PASS] Mix format detection (Float32, PCM 16/24/24-in-32/32, invalid reject)\n");

    // 2. Sample encoding, clamping, bit-exactness, and sine continuity across formats
    {
        const double kTwoPi = 6.28318530717958647692;
        MixFormatInfo f32Info{ MixSampleKind::Float32, 2, 48000, 32, 32, 8 };
        uint8_t frameF32[8]{};
        TEST_ASSERT(EncodeStereoSineFrame(f32Info, 0.5, -0.25, frameF32));
        float fl = 0.0f, fr = 0.0f;
        std::memcpy(&fl, frameF32, 4);
        std::memcpy(&fr, frameF32 + 4, 4);
        TEST_ASSERT(std::fabs(fl - 0.5f) < 1e-6f);
        TEST_ASSERT(std::fabs(fr + 0.25f) < 1e-6f);

        // 24-in-32 must leave low 8 bits zero and clamp cleanly
        MixFormatInfo p24in32Info{ MixSampleKind::Pcm24In32, 2, 48000, 32, 24, 8 };
        uint8_t frame24in32[8]{};
        TEST_ASSERT(EncodeStereoSineFrame(p24in32Info, 1.5, -1.5, frame24in32));
        int32_t sL = 0, sR = 0;
        std::memcpy(&sL, frame24in32, 4);
        std::memcpy(&sR, frame24in32 + 4, 4);
        TEST_ASSERT((sL & 0xFF) == 0 && (sR & 0xFF) == 0);
        TEST_ASSERT(sL == 0x7FFFFF00);
        TEST_ASSERT(sR == static_cast<int32_t>(0x80000000u));

        // Packed 24-bit positive/negative encoding
        MixFormatInfo p24Info{ MixSampleKind::Pcm24Packed, 2, 48000, 24, 24, 6 };
        uint8_t frame24[6]{};
        TEST_ASSERT(EncodeStereoSineFrame(p24Info, 1.0, -1.0, frame24));
        TEST_ASSERT(frame24[0] == 0xFF && frame24[1] == 0xFF && frame24[2] == 0x7F);
        TEST_ASSERT(frame24[3] == 0x00 && frame24[4] == 0x00 && frame24[5] == 0x80);

        // Sine block rendering & peak round-trip across all supported formats
        const MixFormatInfo formats[] = {
            { MixSampleKind::Float32,     2, 48000, 32, 32, 8 },
            { MixSampleKind::Pcm16,       2, 48000, 16, 16, 4 },
            { MixSampleKind::Pcm24Packed, 2, 48000, 24, 24, 6 },
            { MixSampleKind::Pcm24In32,   2, 48000, 32, 24, 8 },
            { MixSampleKind::Pcm32,       2, 48000, 32, 32, 8 },
        };
        for (const auto& fmt : formats) {
            std::vector<uint8_t> buf(480u * fmt.blockAlign);
            double phase = RenderSineBlock(fmt, 440.0, 0.25, 0.0, 240u, buf.data());
            TEST_ASSERT(phase >= 0.0 && phase < kTwoPi);
            double phase2 = RenderSineBlock(fmt, 440.0, 0.25, phase, 240u, buf.data() + 240u * fmt.blockAlign);
            TEST_ASSERT(phase2 >= 0.0 && phase2 < kTwoPi);
            double peak = 0.0;
            uint64_t nonZero = 0;
            TEST_ASSERT(MeasureBufferPeak(fmt, buf.data(), 480u, peak, nonZero));
            TEST_ASSERT(peak > 0.24 && peak < 0.26);
            TEST_ASSERT(nonZero > 900u);
        }
    }
    std::printf("[PASS] Sine generation & PCM/Float mix-format encoding round-trip\n");

    // 3. Endpoint matching tests
    {
        TEST_ASSERT(IsMatchingEndpoint(
            L"Speakers (DS-ORCA MK3 USB Audio 2.0)", L"DS-ORCA MK3 USB Audio 2.0", L"Speakers",
            DEVICE_STATE_ACTIVE, L"DS-ORCA MK3"));
        TEST_ASSERT(IsMatchingEndpoint(
            L"2- Line (DS-ORCA MK3)", L"DS-ORCA MK3 Audio Topology", L"Line",
            DEVICE_STATE_ACTIVE, L"DS-ORCA MK3"));
        TEST_ASSERT(!IsMatchingEndpoint(
            L"Speakers (DS-ORCA MK3)", L"DS-ORCA MK3", L"Speakers",
            DEVICE_STATE_UNPLUGGED, L"DS-ORCA MK3"));
        TEST_ASSERT(!IsMatchingEndpoint(
            L"Speakers (Realtek High Definition Audio)", L"Realtek High Definition Audio", L"Speakers",
            DEVICE_STATE_ACTIVE, L"DS-ORCA MK3"));
    }
    std::printf("[PASS] Endpoint matching and DEVICE_STATE_ACTIVE filtering\n");

    // 4. CLI argument parser tests
    {
        wchar_t arg0[] = L"wasapi_player64.exe";
        wchar_t arg1[] = L"--verify-capture-live";
        wchar_t arg2[] = L"--seconds";
        wchar_t arg3[] = L"3";
        wchar_t* argv[] = { arg0, arg1, arg2, arg3 };
        CliOptions opts{};
        std::string err;
        TEST_ASSERT(ParseCliArgs(4, argv, opts, err));
        TEST_ASSERT(opts.cmd == PlayerCommand::VerifyCaptureLive);
        TEST_ASSERT(opts.seconds == 3u);

        wchar_t badArg[] = L"--bogus-flag";
        wchar_t* badArgv[] = { arg0, badArg };
        CliOptions badOpts{};
        TEST_ASSERT(!ParseCliArgs(2, badArgv, badOpts, err));
    }
    std::printf("[PASS] CLI parser validation\n");
    std::printf("PASS\n");
    return 0;
}

struct EndpointEntry {
    EDataFlow flow = eRender;
    DWORD state = 0;
    std::wstring id;
    std::wstring friendlyName;
    std::wstring ifaceFriendlyName;
    std::wstring deviceDesc;
    ComPtr<IMMDevice> device;
};

static std::wstring ReadPropString(IPropertyStore* props, const PROPERTYKEY& key) {
    if (props == nullptr) {
        return L"";
    }
    PropVariantGuard guard;
    if (SUCCEEDED(props->GetValue(key, &guard.pv)) && guard.pv.vt == VT_LPWSTR && guard.pv.pwszVal != nullptr) {
        return std::wstring(guard.pv.pwszVal);
    }
    return L"";
}

static const char* StateToString(DWORD state) {
    switch (state) {
    case DEVICE_STATE_ACTIVE:     return "ACTIVE";
    case DEVICE_STATE_DISABLED:   return "DISABLED";
    case DEVICE_STATE_NOTPRESENT: return "NOTPRESENT";
    case DEVICE_STATE_UNPLUGGED:  return "UNPLUGGED";
    default:                      return "UNKNOWN";
    }
}

static bool EnumerateFlowEndpoints(
    IMMDeviceEnumerator* enumerator,
    EDataFlow flow,
    std::vector<EndpointEntry>& outEntries) {
    outEntries.clear();
    ComPtr<IMMDeviceCollection> collection;
    HRESULT hr = enumerator->EnumAudioEndpoints(flow, DEVICE_STATEMASK_ALL, collection.Put());
    if (FAILED(hr)) {
        std::fprintf(stderr, "EnumAudioEndpoints failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return false;
    }

    UINT count = 0;
    hr = collection->GetCount(&count);
    if (FAILED(hr)) {
        return false;
    }

    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> dev;
        if (FAILED(collection->Item(i, dev.Put())) || !dev) {
            continue;
        }
        EndpointEntry e{};
        e.flow = flow;
        dev->GetState(&e.state);

        LPWSTR rawId = nullptr;
        if (SUCCEEDED(dev->GetId(&rawId)) && rawId != nullptr) {
            CoTaskMemFreeGuard idGuard{ rawId };
            e.id = rawId;
        }

        ComPtr<IPropertyStore> props;
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, props.Put())) && props) {
            e.friendlyName = ReadPropString(props.Get(), PKEY_Device_FriendlyName);
            e.ifaceFriendlyName = ReadPropString(props.Get(), PKEY_DeviceInterface_FriendlyName);
            e.deviceDesc = ReadPropString(props.Get(), PKEY_Device_DeviceDesc);
        }
        e.device = std::move(dev);
        outEntries.push_back(std::move(e));
    }
    return true;
}

static bool FindActiveEndpoint(
    IMMDeviceEnumerator* enumerator,
    EDataFlow flow,
    const wchar_t* matchSubstr,
    EndpointEntry& outMatch,
    bool verboseDumpOnFailure) {
    std::vector<EndpointEntry> entries;
    if (!EnumerateFlowEndpoints(enumerator, flow, entries)) {
        return false;
    }

    for (auto& e : entries) {
        if (IsMatchingEndpoint(
                e.friendlyName.c_str(),
                e.ifaceFriendlyName.c_str(),
                e.deviceDesc.c_str(),
                e.state,
                matchSubstr)) {
            outMatch = std::move(e);
            return true;
        }
    }

    if (verboseDumpOnFailure) {
        const char* flowLabel = (flow == eRender) ? "Render" : "Capture";
        std::fprintf(stderr, "No ACTIVE %s endpoint matching '%ls'. Enumerated %zu %s endpoint(s):\n",
            flowLabel, matchSubstr, entries.size(), flowLabel);
        for (const auto& e : entries) {
            std::fprintf(stderr, "  [%s] Friendly='%ls' Interface='%ls' Desc='%ls' Id='%ls'\n",
                StateToString(e.state),
                e.friendlyName.c_str(),
                e.ifaceFriendlyName.c_str(),
                e.deviceDesc.c_str(),
                e.id.c_str());
        }
    }
    return false;
}

static bool QueryActiveMixFormat(IMMDevice* dev, ComPtr<IAudioClient>& outClient, MixFormatInfo& outInfo, CoTaskMemFreeGuard& outMixMem, WAVEFORMATEX** outMixPtr) {
    HRESULT hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, outClient.PutVoid());
    if (FAILED(hr) || !outClient) {
        std::fprintf(stderr, "IMMDevice::Activate(IID_IAudioClient) failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return false;
    }

    WAVEFORMATEX* mixFmt = nullptr;
    hr = outClient->GetMixFormat(&mixFmt);
    if (FAILED(hr) || mixFmt == nullptr) {
        std::fprintf(stderr, "IAudioClient::GetMixFormat failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return false;
    }
    outMixMem.ptr = mixFmt;
    *outMixPtr = mixFmt;

    if (!ParseMixFormat(mixFmt, outInfo)) {
        std::fprintf(stderr, "Unsupported shared mix format: tag=0x%04X ch=%u rate=%lu bits=%u align=%u\n",
            static_cast<unsigned>(mixFmt->wFormatTag),
            static_cast<unsigned>(mixFmt->nChannels),
            static_cast<unsigned long>(mixFmt->nSamplesPerSec),
            static_cast<unsigned>(mixFmt->wBitsPerSample),
            static_cast<unsigned>(mixFmt->nBlockAlign));
        return false;
    }
    return true;
}

static int RunCheckEndpoints(IMMDeviceEnumerator* enumerator, const CliOptions& opts) {
    std::printf("=== DS-ORCA MK3 WASAPI Endpoint Check ===\n");
    std::fflush(stdout);

    EndpointEntry renderEp;
    EndpointEntry captureEp;
    bool renderOk = FindActiveEndpoint(enumerator, eRender, opts.matchSubstr.c_str(), renderEp, true);
    bool captureOk = FindActiveEndpoint(enumerator, eCapture, opts.matchSubstr.c_str(), captureEp, true);
    if (!renderOk || !captureOk) {
        return 1;
    }

    const EndpointEntry* eps[2] = { &renderEp, &captureEp };
    const char* labels[2] = { "Render", "Capture" };
    for (int i = 0; i < 2; ++i) {
        ComPtr<IAudioClient> client;
        MixFormatInfo fmt{};
        CoTaskMemFreeGuard mixMem;
        WAVEFORMATEX* mixPtr = nullptr;
        if (!QueryActiveMixFormat(eps[i]->device.Get(), client, fmt, mixMem, &mixPtr)) {
            return 1;
        }

        WAVEFORMATEX* closest = nullptr;
        HRESULT supHr = client->IsFormatSupported(AUDCLNT_SHAREMODE_SHARED, mixPtr, &closest);
        if (closest != nullptr) {
            CoTaskMemFree(closest);
        }
        if (FAILED(supHr)) {
            std::fprintf(stderr, "%s IsFormatSupported(SHARED) failed: hr=0x%08lX\n",
                labels[i], static_cast<unsigned long>(supHr));
            return 1;
        }

        std::printf("[PASS] %s endpoint ACTIVE: '%ls' | iface='%ls' | mix=%s %uch %luHz\n",
            labels[i],
            eps[i]->friendlyName.c_str(),
            eps[i]->ifaceFriendlyName.c_str(),
            MixKindName(fmt.kind),
            static_cast<unsigned>(fmt.channels),
            static_cast<unsigned long>(fmt.sampleRate));
    }
    std::printf("PASS\n");
    return 0;
}

static int RunVerifyCaptureLive(IMMDeviceEnumerator* enumerator, const CliOptions& opts) {
    std::printf("=== DS-ORCA MK3 WASAPI Live Capture Verification (%lu s) ===\n",
        static_cast<unsigned long>(opts.seconds));
    std::fflush(stdout);

    EndpointEntry captureEp;
    if (!FindActiveEndpoint(enumerator, eCapture, opts.matchSubstr.c_str(), captureEp, true)) {
        return 1;
    }

    ComPtr<IAudioClient> client;
    MixFormatInfo fmt{};
    CoTaskMemFreeGuard mixMem;
    WAVEFORMATEX* mixPtr = nullptr;
    if (!QueryActiveMixFormat(captureEp.device.Get(), client, fmt, mixMem, &mixPtr)) {
        return 1;
    }

    std::printf("[INFO] Capture endpoint: '%ls' (%s, %uch, %lu Hz)\n",
        captureEp.friendlyName.c_str(),
        MixKindName(fmt.kind),
        static_cast<unsigned>(fmt.channels),
        static_cast<unsigned long>(fmt.sampleRate));

    // 100 ms shared-mode buffer; StreamFlags = 0 (strict Windows 8.1 compatibility, no Win10 AUTOCONVERTPCM)
    const REFERENCE_TIME hnsBufferDuration = 1000000;
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, hnsBufferDuration, 0, mixPtr, nullptr);
    if (FAILED(hr)) {
        std::fprintf(stderr, "IAudioClient::Initialize(capture) failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    ComPtr<IAudioCaptureClient> capClient;
    hr = client->GetService(__uuidof(IAudioCaptureClient), capClient.PutVoid());
    if (FAILED(hr) || !capClient) {
        std::fprintf(stderr, "GetService(IID_IAudioCaptureClient) failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    hr = client->Start();
    if (FAILED(hr)) {
        std::fprintf(stderr, "Capture IAudioClient::Start failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    const ULONGLONG startTick = GetTickCount64();
    const ULONGLONG durationMs = static_cast<ULONGLONG>(opts.seconds) * 1000ULL;
    ULONGLONG lastPacketTick = startTick;

    uint64_t packets = 0;
    uint64_t frames = 0;
    uint64_t silentPackets = 0;
    uint64_t discontinuities = 0;
    uint64_t nonZeroSamples = 0;
    double peakAbs = 0.0;
    bool haveDevPos = false;
    UINT64 firstDevPos = 0;
    UINT64 lastDevPos = 0;

    while (true) {
        const ULONGLONG now = GetTickCount64();
        if ((now - startTick) >= durationMs) {
            break;
        }

        UINT32 packetLen = 0;
        hr = capClient->GetNextPacketSize(&packetLen);
        if (FAILED(hr)) {
            std::fprintf(stderr, "Capture GetNextPacketSize failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
            client->Stop();
            return 1;
        }

        while (packetLen > 0) {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD flags = 0;
            UINT64 devPos = 0;
            UINT64 qpcPos = 0;
            hr = capClient->GetBuffer(&data, &numFrames, &flags, &devPos, &qpcPos);
            if (FAILED(hr)) {
                std::fprintf(stderr, "Capture GetBuffer failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
                client->Stop();
                return 1;
            }

            if (numFrames > 0) {
                ++packets;
                frames += numFrames;
                lastPacketTick = GetTickCount64();
                if (!haveDevPos) {
                    haveDevPos = true;
                    firstDevPos = devPos;
                }
                lastDevPos = devPos;

                if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    ++silentPackets;
                } else if (data != nullptr) {
                    double pktPeak = 0.0;
                    uint64_t pktNonZero = 0;
                    MeasureBufferPeak(fmt, data, numFrames, pktPeak, pktNonZero);
                    nonZeroSamples += pktNonZero;
                    if (pktPeak > peakAbs) {
                        peakAbs = pktPeak;
                    }
                }
                if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) {
                    ++discontinuities;
                }
            }

            hr = capClient->ReleaseBuffer(numFrames);
            if (FAILED(hr)) {
                std::fprintf(stderr, "Capture ReleaseBuffer failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
                client->Stop();
                return 1;
            }

            hr = capClient->GetNextPacketSize(&packetLen);
            if (FAILED(hr)) {
                std::fprintf(stderr, "Capture GetNextPacketSize failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
                client->Stop();
                return 1;
            }
        }

        if ((GetTickCount64() - lastPacketTick) > 1500ULL) {
            std::fprintf(stderr, "FAIL: Capture stalled - no packets arrived within 1500ms (possible EP 0x81 stall)\n");
            client->Stop();
            return 1;
        }
        Sleep(5);
    }

    client->Stop();

    const uint64_t minExpectedPackets = (opts.seconds >= 1u) ? 10ULL : 1ULL;
    const uint64_t minExpectedFrames = static_cast<uint64_t>(fmt.sampleRate) * opts.seconds / 2ULL;
    std::printf("[INFO] Capture summary: packets=%llu frames=%llu silentPkts=%llu discontinuities=%llu nonZeroSamples=%llu peak=%.6f devPos=(%llu->%llu)\n",
        static_cast<unsigned long long>(packets),
        static_cast<unsigned long long>(frames),
        static_cast<unsigned long long>(silentPackets),
        static_cast<unsigned long long>(discontinuities),
        static_cast<unsigned long long>(nonZeroSamples),
        peakAbs,
        static_cast<unsigned long long>(firstDevPos),
        static_cast<unsigned long long>(lastDevPos));

    if (packets < minExpectedPackets || frames < minExpectedFrames) {
        std::fprintf(stderr, "FAIL: Insufficient capture delivery (packets=%llu < %llu or frames=%llu < %llu)\n",
            static_cast<unsigned long long>(packets),
            static_cast<unsigned long long>(minExpectedPackets),
            static_cast<unsigned long long>(frames),
            static_cast<unsigned long long>(minExpectedFrames));
        return 1;
    }

    std::printf("[PASS] Live capture verified (real packets arriving continuously)\n");
    std::printf("PASS\n");
    return 0;
}

static void WriteReadyFile(const std::wstring& path) {
    if (path.empty()) {
        return;
    }
    HANDLE hFile = CreateFileW(
        path.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile != INVALID_HANDLE_VALUE) {
        const char msg[] = "READY\r\n";
        DWORD written = 0;
        WriteFile(hFile, msg, static_cast<DWORD>(sizeof(msg) - 1u), &written, nullptr);
        CloseHandle(hFile);
    }
}

static int RunPlay(IMMDeviceEnumerator* enumerator, const CliOptions& opts) {
    std::printf("=== DS-ORCA MK3 WASAPI Shared Playback (%lu s, %.1f Hz tone) ===\n",
        static_cast<unsigned long>(opts.seconds),
        opts.freqHz);
    std::fflush(stdout);

    EndpointEntry renderEp;
    if (!FindActiveEndpoint(enumerator, eRender, opts.matchSubstr.c_str(), renderEp, true)) {
        return 1;
    }

    ComPtr<IAudioClient> client;
    MixFormatInfo fmt{};
    CoTaskMemFreeGuard mixMem;
    WAVEFORMATEX* mixPtr = nullptr;
    if (!QueryActiveMixFormat(renderEp.device.Get(), client, fmt, mixMem, &mixPtr)) {
        return 1;
    }

    std::printf("[INFO] Render endpoint: '%ls' (%s, %uch, %lu Hz)\n",
        renderEp.friendlyName.c_str(),
        MixKindName(fmt.kind),
        static_cast<unsigned>(fmt.channels),
        static_cast<unsigned long>(fmt.sampleRate));

    // 100 ms shared-mode buffer; StreamFlags = 0 (strict Windows 8.1 compatibility, no Win10 AUTOCONVERTPCM)
    const REFERENCE_TIME hnsBufferDuration = 1000000;
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, hnsBufferDuration, 0, mixPtr, nullptr);
    if (FAILED(hr)) {
        std::fprintf(stderr, "IAudioClient::Initialize(render) failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    UINT32 bufferFrames = 0;
    hr = client->GetBufferSize(&bufferFrames);
    if (FAILED(hr) || bufferFrames == 0u) {
        std::fprintf(stderr, "IAudioClient::GetBufferSize failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    ComPtr<IAudioRenderClient> renderClient;
    hr = client->GetService(__uuidof(IAudioRenderClient), renderClient.PutVoid());
    if (FAILED(hr) || !renderClient) {
        std::fprintf(stderr, "GetService(IID_IAudioRenderClient) failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    double phase = 0.0;
    {
        BYTE* data = nullptr;
        hr = renderClient->GetBuffer(bufferFrames, &data);
        if (FAILED(hr) || data == nullptr) {
            std::fprintf(stderr, "Initial render GetBuffer failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
            return 1;
        }
        phase = RenderSineBlock(fmt, opts.freqHz, opts.amplitude, phase, bufferFrames, data);
        hr = renderClient->ReleaseBuffer(bufferFrames, 0);
        if (FAILED(hr)) {
            std::fprintf(stderr, "Initial render ReleaseBuffer failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
            return 1;
        }
    }

    hr = client->Start();
    if (FAILED(hr)) {
        std::fprintf(stderr, "Render IAudioClient::Start failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }

    WriteReadyFile(opts.readyFile);
    std::printf("[INFO] WASAPI shared playback streaming started (buffer=%u frames)\n", bufferFrames);
    std::fflush(stdout);

    const ULONGLONG startTick = GetTickCount64();
    const ULONGLONG durationMs = static_cast<ULONGLONG>(opts.seconds) * 1000ULL;
    ULONGLONG lastProgressTick = startTick;
    uint64_t totalFramesWritten = bufferFrames;
    uint64_t pumpCycles = 0;

    while (true) {
        const ULONGLONG now = GetTickCount64();
        if ((now - startTick) >= durationMs) {
            break;
        }

        UINT32 padding = 0;
        hr = client->GetCurrentPadding(&padding);
        if (FAILED(hr)) {
            std::fprintf(stderr, "Render GetCurrentPadding failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
            client->Stop();
            return 1;
        }

        const UINT32 avail = (bufferFrames > padding) ? (bufferFrames - padding) : 0u;
        if (avail > 0u) {
            BYTE* data = nullptr;
            hr = renderClient->GetBuffer(avail, &data);
            if (FAILED(hr) || data == nullptr) {
                std::fprintf(stderr, "Render GetBuffer failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
                client->Stop();
                return 1;
            }
            phase = RenderSineBlock(fmt, opts.freqHz, opts.amplitude, phase, avail, data);
            hr = renderClient->ReleaseBuffer(avail, 0);
            if (FAILED(hr)) {
                std::fprintf(stderr, "Render ReleaseBuffer failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
                client->Stop();
                return 1;
            }
            totalFramesWritten += avail;
            lastProgressTick = GetTickCount64();
            ++pumpCycles;
        } else if ((now - lastProgressTick) > 2000ULL) {
            std::fprintf(stderr, "FAIL: Render stream stalled - audio engine did not consume frames for >2000ms\n");
            client->Stop();
            return 1;
        }

        Sleep(5);
    }

    client->Stop();

    const uint64_t minExpectedFrames = static_cast<uint64_t>(fmt.sampleRate) * opts.seconds * 3ULL / 4ULL;
    std::printf("[INFO] Playback summary: frames=%llu pumpCycles=%llu rate=%lu Hz\n",
        static_cast<unsigned long long>(totalFramesWritten),
        static_cast<unsigned long long>(pumpCycles),
        static_cast<unsigned long>(fmt.sampleRate));

    if (totalFramesWritten < minExpectedFrames) {
        std::fprintf(stderr, "FAIL: Render under-delivered frames (%llu < %llu)\n",
            static_cast<unsigned long long>(totalFramesWritten),
            static_cast<unsigned long long>(minExpectedFrames));
        return 1;
    }

    std::printf("[PASS] Continuous WASAPI shared playback completed cleanly\n");
    std::printf("PASS\n");
    return 0;
}

int wmain(int argc, wchar_t* argv[]) {
    CliOptions opts{};
    std::string parseErr;
    if (!ParseCliArgs(argc, argv, opts, parseErr)) {
        std::fprintf(stderr, "Error: %s\n", parseErr.c_str());
        std::fprintf(stderr,
            "Usage: wasapi_player64 [--self-test | --check-endpoints | --verify-capture-live | --play]\n"
            "                      [--seconds <N>] [--match <substr>] [--freq <Hz>] [--amp <0..1>] [--ready-file <path>]\n");
        return 2;
    }

    if (opts.cmd == PlayerCommand::SelfTest) {
        return RunSelfTests();
    }

    HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (comHr == RPC_E_CHANGED_MODE) {
        comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    }
    if (FAILED(comHr)) {
        std::fprintf(stderr, "CoInitializeEx failed: hr=0x%08lX\n", static_cast<unsigned long>(comHr));
        return 1;
    }

    int rc = 1;
    {
        ComPtr<IMMDeviceEnumerator> enumerator;
        HRESULT hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr,
            CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator),
            enumerator.PutVoid());
        if (FAILED(hr) || !enumerator) {
            std::fprintf(stderr, "CoCreateInstance(MMDeviceEnumerator) failed: hr=0x%08lX\n", static_cast<unsigned long>(hr));
        } else {
            switch (opts.cmd) {
            case PlayerCommand::CheckEndpoints:
                rc = RunCheckEndpoints(enumerator.Get(), opts);
                break;
            case PlayerCommand::VerifyCaptureLive:
                rc = RunVerifyCaptureLive(enumerator.Get(), opts);
                break;
            case PlayerCommand::Play:
                rc = RunPlay(enumerator.Get(), opts);
                break;
            default:
                rc = 2;
                break;
            }
        }
    }

    CoUninitialize();
    return rc;
}
