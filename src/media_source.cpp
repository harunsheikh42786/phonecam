// PhoneCam Windows 11 Media Foundation Virtual Camera Source
// Implements IMFMediaSourceEx + IMFMediaStream2 outputting 1280x720 @ 30 FPS (NV12 & RGB32)
// fed from Global\PhoneCam_VCam_Data_v1 created by this DLL (running inside Windows Frame
// Server with SeCreateGlobalPrivilege) and written by the non-admin PhoneCam JavaFX app.

#include <windows.h>
#include <sddl.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <ks.h>
#include <ksmedia.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

#include "shared_frame_protocol.h"

using Microsoft::WRL::ComPtr;

extern void DllAddRef();
extern void DllRelease();

static const UINT32 kDefaultWidth  = 1280;
static const UINT32 kDefaultHeight = 720;
static const UINT32 kDefaultFps    = 30;
static const UINT64 kFrameDuration = 10000000ULL / kDefaultFps; // 333,333 (100-ns units)
static const DWORD  kStreamId      = 0;

static void VcamLog(const char* msg) {
    HANDLE hFile = CreateFileW(
        L"C:\\ProgramData\\PhoneCam\\vcam.log",
        FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile != INVALID_HANDLE_VALUE) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        char line[512];
        int n = wsprintfA(line, "[%02u:%02u:%02u.%03u] %s\r\n",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
        if (n > 0) {
            DWORD written = 0;
            WriteFile(hFile, line, static_cast<DWORD>(n), &written, nullptr);
        }
        CloseHandle(hFile);
    }
}

// Grants full access to SYSTEM, Local Service, Admins, and Authenticated Users (non-admin Java app).
static SECURITY_ATTRIBUTES CreateSharedSecurityAttributes(PSECURITY_DESCRIPTOR* outSd) {
    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = FALSE;
    PSECURITY_DESCRIPTOR sd = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;BA)(A;;GA;;;AU)",
        SDDL_REVISION_1,
        &sd,
        nullptr);
    sa.lpSecurityDescriptor = sd;
    *outSd = sd;
    return sa;
}

static inline uint8_t ClampByte(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// Fast BT.601 top-down BGRA32 -> NV12 converter
static void ConvertBgraToNv12(const uint8_t* bgra, int width, int height, uint8_t* nv12) {
    uint8_t* yPlane = nv12;
    uint8_t* uvPlane = nv12 + (width * height);
    for (int y = 0; y < height; ++y) {
        const uint8_t* row = bgra + (y * width * 4);
        uint8_t* yRow = yPlane + (y * width);
        for (int x = 0; x < width; ++x) {
            int b = row[x * 4 + 0];
            int g = row[x * 4 + 1];
            int r = row[x * 4 + 2];
            int Y = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
            yRow[x] = ClampByte(Y);
        }
        if ((y & 1) == 0 && y + 1 < height) {
            const uint8_t* rowNext = row + (width * 4);
            uint8_t* uvRow = uvPlane + ((y / 2) * width);
            for (int x = 0; x + 1 < width; x += 2) {
                int b = (row[x * 4 + 0] + row[(x + 1) * 4 + 0] + rowNext[x * 4 + 0] + rowNext[(x + 1) * 4 + 0]) >> 2;
                int g = (row[x * 4 + 1] + row[(x + 1) * 4 + 1] + rowNext[x * 4 + 1] + rowNext[(x + 1) * 4 + 1]) >> 2;
                int r = (row[x * 4 + 2] + row[(x + 1) * 4 + 2] + rowNext[x * 4 + 2] + rowNext[(x + 1) * 4 + 2]) >> 2;
                int U = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
                int V = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
                uvRow[x + 0] = ClampByte(U);
                uvRow[x + 1] = ClampByte(V);
            }
        }
    }
}

class SharedFrameReader {
public:
    SharedFrameReader() = default;
    ~SharedFrameReader() { Close(); }

    void EnsureOpen() {
        if (m_view) return;
        PSECURITY_DESCRIPTOR sd = nullptr;
        SECURITY_ATTRIBUTES sa = CreateSharedSecurityAttributes(&sd);

        if (!m_mutex) {
            m_mutex = CreateMutexW(&sa, FALSE, PHONECAM_MUTEX_NAME);
        }
        if (!m_event) {
            m_event = CreateEventW(&sa, FALSE, FALSE, PHONECAM_EVENT_NAME);
        }
        if (!m_mapping) {
            m_mapping = CreateFileMappingW(
                INVALID_HANDLE_VALUE,
                &sa,
                PAGE_READWRITE,
                0,
                PHONECAM_VCAM_TOTAL_SIZE,
                PHONECAM_SHMEM_NAME);
        }
        if (sd) LocalFree(sd);

        if (m_mapping && !m_view) {
            m_view = MapViewOfFile(m_mapping, FILE_MAP_ALL_ACCESS, 0, 0, PHONECAM_VCAM_TOTAL_SIZE);
            if (m_view) {
                auto* hdr = reinterpret_cast<PhoneCamSharedHeader*>(m_view);
                if (hdr->magic != PHONECAM_VCAM_MAGIC) {
                    std::memset(hdr, 0, PHONECAM_VCAM_HEADER_SIZE);
                    hdr->magic = PHONECAM_VCAM_MAGIC;
                    hdr->version = PHONECAM_VCAM_VERSION;
                }
            }
        }
    }

    // Copies latest frame into top-down BGRA32 buffer (letterboxed to outW x outH).
    bool ReadFrameBgra(uint8_t* outBgra, UINT32 outW, UINT32 outH) {
        EnsureOpen();
        if (!m_view || !m_mutex) return false;

        DWORD wait = WaitForSingleObject(m_mutex, 15);
        if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
            return false;
        }

        bool copied = false;
        auto* hdr = reinterpret_cast<const PhoneCamSharedHeader*>(m_view);
        if (hdr->magic == PHONECAM_VCAM_MAGIC && hdr->version == PHONECAM_VCAM_VERSION
            && hdr->active == 1 && hdr->width > 0 && hdr->height > 0
            && hdr->width <= PHONECAM_VCAM_MAX_W && hdr->height <= PHONECAM_VCAM_MAX_H) {
            const uint8_t* src = reinterpret_cast<const uint8_t*>(m_view) + PHONECAM_VCAM_HEADER_SIZE;
            UINT32 srcW = hdr->width;
            UINT32 srcH = hdr->height;
            UINT32 srcStride = hdr->stride >= srcW * 4 ? hdr->stride : srcW * 4;

            if (srcW == outW && srcH == outH && srcStride == outW * 4) {
                std::memcpy(outBgra, src, static_cast<size_t>(outW) * outH * 4);
            } else {
                // Aspect-preserving letterbox onto dark background
                std::memset(outBgra, 0, static_cast<size_t>(outW) * outH * 4);
                double scale = std::min(static_cast<double>(outW) / srcW, static_cast<double>(outH) / srcH);
                UINT32 dstW = std::max(1u, static_cast<UINT32>(srcW * scale));
                UINT32 dstH = std::max(1u, static_cast<UINT32>(srcH * scale));
                UINT32 offX = (outW - dstW) / 2;
                UINT32 offY = (outH - dstH) / 2;
                for (UINT32 y = 0; y < dstH; ++y) {
                    UINT32 sy = std::min(srcH - 1, static_cast<UINT32>(y / scale));
                    const uint8_t* sRow = src + (sy * srcStride);
                    uint8_t* dRow = outBgra + ((y + offY) * outW * 4) + (offX * 4);
                    for (UINT32 x = 0; x < dstW; ++x) {
                        UINT32 sx = std::min(srcW - 1, static_cast<UINT32>(x / scale));
                        std::memcpy(dRow + x * 4, sRow + sx * 4, 4);
                    }
                }
            }
            copied = true;
        }
        ReleaseMutex(m_mutex);
        return copied;
    }

    void Close() {
        if (m_view) { UnmapViewOfFile(m_view); m_view = nullptr; }
        if (m_mapping) { CloseHandle(m_mapping); m_mapping = nullptr; }
        if (m_event) { CloseHandle(m_event); m_event = nullptr; }
        if (m_mutex) { CloseHandle(m_mutex); m_mutex = nullptr; }
    }

private:
    HANDLE m_mutex = nullptr;
    HANDLE m_event = nullptr;
    HANDLE m_mapping = nullptr;
    void* m_view = nullptr;
};

static HRESULT CreateVideoMediaType(REFGUID subtype, UINT32 w, UINT32 h, UINT32 fps, IMFMediaType** outType) {
    ComPtr<IMFMediaType> type;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr)) return hr;
    hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (FAILED(hr)) return hr;
    hr = type->SetGUID(MF_MT_SUBTYPE, subtype);
    if (FAILED(hr)) return hr;
    hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    if (FAILED(hr)) return hr;
    hr = MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, w, h);
    if (FAILED(hr)) return hr;
    hr = MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, fps, 1);
    if (FAILED(hr)) return hr;
    MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE_RANGE_MIN, fps, 1);
    MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE_RANGE_MAX, fps, 1);
    hr = MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (FAILED(hr)) return hr;
    UINT32 sampleSize = (subtype == MFVideoFormat_NV12) ? (w * h * 3 / 2) : (w * h * 4);
    hr = type->SetUINT32(MF_MT_SAMPLE_SIZE, sampleSize);
    if (FAILED(hr)) return hr;
    type->SetUINT32(MF_MT_AVG_BITRATE, sampleSize * fps * 8);
    type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    type->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
    UINT32 stride = (subtype == MFVideoFormat_NV12) ? w : (w * 4);
    type->SetUINT32(MF_MT_DEFAULT_STRIDE, stride);
    *outType = type.Detach();
    return S_OK;
}

class PhoneCamMediaSource;

class PhoneCamMediaStream final : public IMFMediaStream2 {
public:
    PhoneCamMediaStream(PhoneCamMediaSource* parent, IMFStreamDescriptor* sd)
        : m_refCount(1), m_parent(parent), m_sd(sd), m_state(MF_STREAM_STATE_STOPPED),
          m_activeFormat(MFVideoFormat_NV12), m_frameIndex(0), m_shutdown(false),
          m_bgraBuffer(static_cast<size_t>(kDefaultWidth) * kDefaultHeight * 4) {
        InitializeCriticalSection(&m_cs);
        MFCreateEventQueue(&m_eventQueue);
        MFCreateAttributes(&m_attributes, 4);
        if (m_attributes) {
            m_attributes->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
            m_attributes->SetUINT32(MF_DEVICESTREAM_STREAM_ID, kStreamId);
            m_attributes->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
            m_attributes->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);
        }
        FillStandbyFrame();
    }

    ~PhoneCamMediaStream() {
        DeleteCriticalSection(&m_cs);
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IMFMediaEventGenerator
            || riid == IID_IMFMediaStream || riid == IID_IMFMediaStream2) {
            *ppv = static_cast<IMFMediaStream2*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
    }

    STDMETHODIMP_(ULONG) Release() override {
        ULONG c = static_cast<ULONG>(InterlockedDecrement(&m_refCount));
        if (c == 0) delete this;
        return c;
    }

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** ppEvent) override {
        return m_eventQueue ? m_eventQueue->GetEvent(flags, ppEvent) : MF_E_SHUTDOWN;
    }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) override {
        return m_eventQueue ? m_eventQueue->BeginGetEvent(cb, state) : MF_E_SHUTDOWN;
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* res, IMFMediaEvent** ppEvent) override {
        return m_eventQueue ? m_eventQueue->EndGetEvent(res, ppEvent) : MF_E_SHUTDOWN;
    }
    STDMETHODIMP QueueEvent(MediaEventType met, REFGUID ext, HRESULT status, const PROPVARIANT* val) override {
        return m_eventQueue ? m_eventQueue->QueueEventParamVar(met, ext, status, val) : MF_E_SHUTDOWN;
    }

    // IMFMediaStream
    STDMETHODIMP GetMediaSource(IMFMediaSource** ppSource) override;
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** ppSD) override {
        if (!ppSD) return E_POINTER;
        EnterCriticalSection(&m_cs);
        HRESULT hr = m_shutdown ? MF_E_SHUTDOWN : m_sd.CopyTo(ppSD);
        LeaveCriticalSection(&m_cs);
        return hr;
    }

    STDMETHODIMP RequestSample(IUnknown* pToken) override {
        EnterCriticalSection(&m_cs);
        if (m_shutdown) {
            LeaveCriticalSection(&m_cs);
            return MF_E_SHUTDOWN;
        }

        if (!m_reader.ReadFrameBgra(m_bgraBuffer.data(), kDefaultWidth, kDefaultHeight)) {
            FillStandbyFrame();
        }
        if (m_frameIndex == 0) {
            VcamLog("RequestSample: delivering first frame");
        }
        // Pace output smoothly to ~30 FPS so Frame Server never spins CPU.
        ULONGLONG nowMs = GetTickCount64();
        if (m_lastSampleMs != 0 && nowMs - m_lastSampleMs < 30) {
            Sleep(static_cast<DWORD>(30 - (nowMs - m_lastSampleMs)));
        }
        m_lastSampleMs = GetTickCount64();

        ComPtr<IMFSample> sample;
        HRESULT hr = MFCreateSample(&sample);
        if (SUCCEEDED(hr)) {
            bool isNv12 = (m_activeFormat == MFVideoFormat_NV12);
            DWORD outBytes = isNv12
                ? (kDefaultWidth * kDefaultHeight * 3 / 2)
                : (kDefaultWidth * kDefaultHeight * 4);
            ComPtr<IMFMediaBuffer> buffer;
            hr = MFCreateMemoryBuffer(outBytes, &buffer);
            if (SUCCEEDED(hr)) {
                BYTE* dst = nullptr;
                hr = buffer->Lock(&dst, nullptr, nullptr);
                if (SUCCEEDED(hr)) {
                    if (isNv12) {
                        ConvertBgraToNv12(m_bgraBuffer.data(), kDefaultWidth, kDefaultHeight, dst);
                    } else {
                        std::memcpy(dst, m_bgraBuffer.data(), outBytes);
                    }
                    buffer->Unlock();
                    buffer->SetCurrentLength(outBytes);
                    sample->AddBuffer(buffer.Get());
                }
            }
            LONGLONG now = MFGetSystemTime();
            sample->SetSampleTime(now);
            sample->SetSampleDuration(kFrameDuration);
            sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            if (pToken) {
                sample->SetUnknown(MFSampleExtension_Token, pToken);
            }
            m_frameIndex++;
            if (m_eventQueue) {
                hr = m_eventQueue->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
            }
        }
        LeaveCriticalSection(&m_cs);
        return hr;
    }

    // IMFMediaStream2
    STDMETHODIMP SetStreamState(MF_STREAM_STATE state) override {
        EnterCriticalSection(&m_cs);
        if (m_shutdown) {
            LeaveCriticalSection(&m_cs);
            return MF_E_SHUTDOWN;
        }
        m_state = state;
        if (state == MF_STREAM_STATE_RUNNING) {
            m_reader.EnsureOpen();
        }
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    STDMETHODIMP GetStreamState(MF_STREAM_STATE* pState) override {
        if (!pState) return E_POINTER;
        EnterCriticalSection(&m_cs);
        *pState = m_state;
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    HRESULT Start(const PROPVARIANT* startPos) {
        EnterCriticalSection(&m_cs);
        if (m_shutdown) {
            LeaveCriticalSection(&m_cs);
            return MF_E_SHUTDOWN;
        }
        m_reader.EnsureOpen();
        m_state = MF_STREAM_STATE_RUNNING;
        ComPtr<IMFMediaTypeHandler> handler;
        if (SUCCEEDED(m_sd->GetMediaTypeHandler(&handler))) {
            ComPtr<IMFMediaType> current;
            if (SUCCEEDED(handler->GetCurrentMediaType(&current))) {
                GUID sub = {};
                if (SUCCEEDED(current->GetGUID(MF_MT_SUBTYPE, &sub))) {
                    m_activeFormat = sub;
                }
            }
        }
        HRESULT hr = m_eventQueue->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, startPos);
        LeaveCriticalSection(&m_cs);
        return hr;
    }

    HRESULT Stop() {
        EnterCriticalSection(&m_cs);
        if (m_shutdown) {
            LeaveCriticalSection(&m_cs);
            return MF_E_SHUTDOWN;
        }
        m_state = MF_STREAM_STATE_STOPPED;
        HRESULT hr = m_eventQueue->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
        LeaveCriticalSection(&m_cs);
        return hr;
    }

    HRESULT Shutdown() {
        EnterCriticalSection(&m_cs);
        m_shutdown = true;
        m_reader.Close();
        if (m_eventQueue) {
            m_eventQueue->Shutdown();
            m_eventQueue.Reset();
        }
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    IMFAttributes* Attributes() const { return m_attributes.Get(); }

private:
    void FillStandbyFrame() {
        // Subtle dark slate standby frame (#0F1115) when PhoneCam isn't sending yet.
        for (size_t i = 0; i < m_bgraBuffer.size(); i += 4) {
            m_bgraBuffer[i + 0] = 0x15; // B
            m_bgraBuffer[i + 1] = 0x11; // G
            m_bgraBuffer[i + 2] = 0x0F; // R
            m_bgraBuffer[i + 3] = 0xFF; // A
        }
    }

    LONG m_refCount;
    PhoneCamMediaSource* m_parent;
    ComPtr<IMFStreamDescriptor> m_sd;
    ComPtr<IMFMediaEventQueue> m_eventQueue;
    ComPtr<IMFAttributes> m_attributes;
    CRITICAL_SECTION m_cs;
    MF_STREAM_STATE m_state;
    GUID m_activeFormat;
    uint64_t m_frameIndex;
    ULONGLONG m_lastSampleMs = 0;
    bool m_shutdown;
    SharedFrameReader m_reader;
    std::vector<uint8_t> m_bgraBuffer;
};

class PhoneCamMediaSource final : public IMFMediaSourceEx, public IMFGetService {
public:
    PhoneCamMediaSource() : m_refCount(1), m_shutdown(false), m_started(false) {
        DllAddRef();
        InitializeCriticalSection(&m_cs);
        MFCreateEventQueue(&m_eventQueue);
        MFCreateAttributes(&m_attributes, 8);
        if (m_attributes) {
            m_attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
            m_attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_CATEGORY, KSCATEGORY_VIDEO_CAMERA);
            m_attributes->SetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, PHONECAM_VCAM_FRIENDLY_NAME);
        }
        BuildPresentationDescriptor();
        VcamLog("PhoneCamMediaSource created");
    }

    ~PhoneCamMediaSource() {
        Shutdown();
        DeleteCriticalSection(&m_cs);
        DllRelease();
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IMFMediaEventGenerator
            || riid == IID_IMFMediaSource || riid == IID_IMFMediaSourceEx) {
            *ppv = static_cast<IMFMediaSourceEx*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == IID_IMFGetService) {
            *ppv = static_cast<IMFGetService*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
    }

    STDMETHODIMP_(ULONG) Release() override {
        ULONG c = static_cast<ULONG>(InterlockedDecrement(&m_refCount));
        if (c == 0) delete this;
        return c;
    }

    // IMFMediaEventGenerator
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** ppEvent) override {
        return m_eventQueue ? m_eventQueue->GetEvent(flags, ppEvent) : MF_E_SHUTDOWN;
    }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) override {
        return m_eventQueue ? m_eventQueue->BeginGetEvent(cb, state) : MF_E_SHUTDOWN;
    }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* res, IMFMediaEvent** ppEvent) override {
        return m_eventQueue ? m_eventQueue->EndGetEvent(res, ppEvent) : MF_E_SHUTDOWN;
    }
    STDMETHODIMP QueueEvent(MediaEventType met, REFGUID ext, HRESULT status, const PROPVARIANT* val) override {
        return m_eventQueue ? m_eventQueue->QueueEventParamVar(met, ext, status, val) : MF_E_SHUTDOWN;
    }

    // IMFMediaSource
    STDMETHODIMP GetCharacteristics(DWORD* pdw) override {
        if (!pdw) return E_POINTER;
        *pdw = MFMEDIASOURCE_IS_LIVE;
        return S_OK;
    }

    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** ppPD) override {
        if (!ppPD) return E_POINTER;
        EnterCriticalSection(&m_cs);
        HRESULT hr = m_shutdown ? MF_E_SHUTDOWN : m_pd->Clone(ppPD);
        LeaveCriticalSection(&m_cs);
        return hr;
    }

    STDMETHODIMP Start(IMFPresentationDescriptor* pPD, const GUID*, const PROPVARIANT* pVarStart) override {
        if (!pPD || !pVarStart) return E_INVALIDARG;
        EnterCriticalSection(&m_cs);
        if (m_shutdown) {
            LeaveCriticalSection(&m_cs);
            return MF_E_SHUTDOWN;
        }
        VcamLog("PhoneCamMediaSource::Start called");
        MediaEventType ev = m_started ? MEUpdatedStream : MENewStream;
        m_started = true;
        HRESULT hr = m_eventQueue->QueueEventParamUnk(ev, GUID_NULL, S_OK, m_stream.Get());
        if (SUCCEEDED(hr)) {
            hr = m_eventQueue->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, pVarStart);
        }
        if (SUCCEEDED(hr)) {
            hr = m_stream->Start(pVarStart);
        }
        LeaveCriticalSection(&m_cs);
        return hr;
    }

    STDMETHODIMP Stop() override {
        EnterCriticalSection(&m_cs);
        if (m_shutdown) {
            LeaveCriticalSection(&m_cs);
            return MF_E_SHUTDOWN;
        }
        if (m_stream) m_stream->Stop();
        HRESULT hr = m_eventQueue->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
        LeaveCriticalSection(&m_cs);
        return hr;
    }

    STDMETHODIMP Pause() override {
        return MF_E_INVALID_STATE_TRANSITION;
    }

    STDMETHODIMP Shutdown() override {
        EnterCriticalSection(&m_cs);
        if (!m_shutdown) {
            m_shutdown = true;
            if (m_stream) m_stream->Shutdown();
            if (m_eventQueue) {
                m_eventQueue->Shutdown();
                m_eventQueue.Reset();
            }
        }
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    // IMFMediaSourceEx
    STDMETHODIMP GetSourceAttributes(IMFAttributes** ppAttrs) override {
        if (!ppAttrs) return E_POINTER;
        return m_attributes.CopyTo(ppAttrs);
    }

    STDMETHODIMP GetStreamAttributes(DWORD streamId, IMFAttributes** ppAttrs) override {
        if (!ppAttrs) return E_POINTER;
        if (streamId != kStreamId || !m_stream || !m_stream->Attributes()) {
            VcamLog("GetStreamAttributes: invalid streamId");
            return MF_E_INVALIDSTREAMNUMBER;
        }
        *ppAttrs = m_stream->Attributes();
        (*ppAttrs)->AddRef();
        return S_OK;
    }

    STDMETHODIMP SetD3DManager(IUnknown*) override {
        return S_OK;
    }

    // IMFGetService
    STDMETHODIMP GetService(REFGUID, REFIID, LPVOID* ppv) override {
        if (ppv) *ppv = nullptr;
        return MF_E_UNSUPPORTED_SERVICE;
    }

private:
    void BuildPresentationDescriptor() {
        ComPtr<IMFMediaType> nv12Type;
        ComPtr<IMFMediaType> rgb32Type;
        CreateVideoMediaType(MFVideoFormat_NV12, kDefaultWidth, kDefaultHeight, kDefaultFps, &nv12Type);
        CreateVideoMediaType(MFVideoFormat_RGB32, kDefaultWidth, kDefaultHeight, kDefaultFps, &rgb32Type);

        IMFMediaType* types[2] = { nv12Type.Get(), rgb32Type.Get() };
        ComPtr<IMFStreamDescriptor> sd;
        MFCreateStreamDescriptor(kStreamId, 2, types, &sd);
        if (sd) {
            ComPtr<IMFMediaTypeHandler> handler;
            if (SUCCEEDED(sd->GetMediaTypeHandler(&handler))) {
                handler->SetCurrentMediaType(nv12Type.Get());
            }
            sd->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE);
            sd->SetUINT32(MF_DEVICESTREAM_STREAM_ID, kStreamId);
            sd->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
            sd->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, MFFrameSourceTypes_Color);
        }

        IMFStreamDescriptor* sds[1] = { sd.Get() };
        MFCreatePresentationDescriptor(1, sds, &m_pd);
        if (m_pd) {
            m_pd->SelectStream(0);
        }
        m_stream.Attach(new (std::nothrow) PhoneCamMediaStream(this, sd.Get()));
        if (m_stream) {
            m_stream->SetStreamState(MF_STREAM_STATE_STOPPED);
        }
    }

    LONG m_refCount;
    CRITICAL_SECTION m_cs;
    bool m_shutdown;
    bool m_started;
    ComPtr<IMFMediaEventQueue> m_eventQueue;
    ComPtr<IMFAttributes> m_attributes;
    ComPtr<IMFPresentationDescriptor> m_pd;
    ComPtr<PhoneCamMediaStream> m_stream;
};

STDMETHODIMP PhoneCamMediaStream::GetMediaSource(IMFMediaSource** ppSource) {
    if (!ppSource) return E_POINTER;
    if (!m_parent) return E_UNEXPECTED;
    *ppSource = static_cast<IMFMediaSource*>(m_parent);
    (*ppSource)->AddRef();
    return S_OK;
}

// IMFActivate COM entry point required by Windows 11 MFCreateVirtualCamera / Frame Server.
// Forwards IMFAttributes to MFCreateAttributes() and activates PhoneCamMediaSource on demand.
class PhoneCamActivate final : public IMFActivate {
public:
    PhoneCamActivate() : m_refCount(1) {
        DllAddRef();
        InitializeCriticalSection(&m_cs);
        MFCreateAttributes(&m_attrs, 8);
    }

    ~PhoneCamActivate() {
        ShutdownObject();
        DeleteCriticalSection(&m_cs);
        DllRelease();
    }

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IMFAttributes || riid == IID_IMFActivate) {
            *ppv = static_cast<IMFActivate*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
    }

    STDMETHODIMP_(ULONG) Release() override {
        ULONG c = static_cast<ULONG>(InterlockedDecrement(&m_refCount));
        if (c == 0) delete this;
        return c;
    }

    // IMFActivate
    STDMETHODIMP ActivateObject(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        VcamLog("PhoneCamActivate::ActivateObject called");
        EnterCriticalSection(&m_cs);
        if (!m_source) {
            m_source.Attach(new (std::nothrow) PhoneCamMediaSource());
            if (!m_source) {
                LeaveCriticalSection(&m_cs);
                return E_OUTOFMEMORY;
            }
        }
        HRESULT hr = m_source->QueryInterface(riid, ppv);
        LeaveCriticalSection(&m_cs);
        return hr;
    }

    STDMETHODIMP ShutdownObject() override {
        EnterCriticalSection(&m_cs);
        if (m_source) {
            m_source->Shutdown();
            m_source.Reset();
        }
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    STDMETHODIMP DetachObject() override {
        EnterCriticalSection(&m_cs);
        m_source.Reset();
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    // IMFAttributes forwarding
    STDMETHODIMP GetItem(REFGUID k, PROPVARIANT* v) override { return m_attrs ? m_attrs->GetItem(k, v) : E_FAIL; }
    STDMETHODIMP GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE* t) override { return m_attrs ? m_attrs->GetItemType(k, t) : E_FAIL; }
    STDMETHODIMP CompareItem(REFGUID k, REFPROPVARIANT v, BOOL* r) override { return m_attrs ? m_attrs->CompareItem(k, v, r) : E_FAIL; }
    STDMETHODIMP Compare(IMFAttributes* o, MF_ATTRIBUTES_MATCH_TYPE t, BOOL* r) override { return m_attrs ? m_attrs->Compare(o, t, r) : E_FAIL; }
    STDMETHODIMP GetUINT32(REFGUID k, UINT32* v) override { return m_attrs ? m_attrs->GetUINT32(k, v) : E_FAIL; }
    STDMETHODIMP GetUINT64(REFGUID k, UINT64* v) override { return m_attrs ? m_attrs->GetUINT64(k, v) : E_FAIL; }
    STDMETHODIMP GetDouble(REFGUID k, double* v) override { return m_attrs ? m_attrs->GetDouble(k, v) : E_FAIL; }
    STDMETHODIMP GetGUID(REFGUID k, GUID* v) override { return m_attrs ? m_attrs->GetGUID(k, v) : E_FAIL; }
    STDMETHODIMP GetStringLength(REFGUID k, UINT32* l) override { return m_attrs ? m_attrs->GetStringLength(k, l) : E_FAIL; }
    STDMETHODIMP GetString(REFGUID k, LPWSTR s, UINT32 sz, UINT32* l) override { return m_attrs ? m_attrs->GetString(k, s, sz, l) : E_FAIL; }
    STDMETHODIMP GetAllocatedString(REFGUID k, LPWSTR* s, UINT32* l) override { return m_attrs ? m_attrs->GetAllocatedString(k, s, l) : E_FAIL; }
    STDMETHODIMP GetBlobSize(REFGUID k, UINT32* sz) override { return m_attrs ? m_attrs->GetBlobSize(k, sz) : E_FAIL; }
    STDMETHODIMP GetBlob(REFGUID k, UINT8* b, UINT32 sz, UINT32* out) override { return m_attrs ? m_attrs->GetBlob(k, b, sz, out) : E_FAIL; }
    STDMETHODIMP GetAllocatedBlob(REFGUID k, UINT8** b, UINT32* sz) override { return m_attrs ? m_attrs->GetAllocatedBlob(k, b, sz) : E_FAIL; }
    STDMETHODIMP GetUnknown(REFGUID k, REFIID r, LPVOID* p) override { return m_attrs ? m_attrs->GetUnknown(k, r, p) : E_FAIL; }
    STDMETHODIMP SetItem(REFGUID k, REFPROPVARIANT v) override { return m_attrs ? m_attrs->SetItem(k, v) : E_FAIL; }
    STDMETHODIMP DeleteItem(REFGUID k) override { return m_attrs ? m_attrs->DeleteItem(k) : E_FAIL; }
    STDMETHODIMP DeleteAllItems() override { return m_attrs ? m_attrs->DeleteAllItems() : E_FAIL; }
    STDMETHODIMP SetUINT32(REFGUID k, UINT32 v) override { return m_attrs ? m_attrs->SetUINT32(k, v) : E_FAIL; }
    STDMETHODIMP SetUINT64(REFGUID k, UINT64 v) override { return m_attrs ? m_attrs->SetUINT64(k, v) : E_FAIL; }
    STDMETHODIMP SetDouble(REFGUID k, double v) override { return m_attrs ? m_attrs->SetDouble(k, v) : E_FAIL; }
    STDMETHODIMP SetGUID(REFGUID k, REFGUID v) override { return m_attrs ? m_attrs->SetGUID(k, v) : E_FAIL; }
    STDMETHODIMP SetString(REFGUID k, LPCWSTR v) override { return m_attrs ? m_attrs->SetString(k, v) : E_FAIL; }
    STDMETHODIMP SetBlob(REFGUID k, const UINT8* b, UINT32 sz) override { return m_attrs ? m_attrs->SetBlob(k, b, sz) : E_FAIL; }
    STDMETHODIMP SetUnknown(REFGUID k, IUnknown* u) override { return m_attrs ? m_attrs->SetUnknown(k, u) : E_FAIL; }
    STDMETHODIMP LockStore() override { return m_attrs ? m_attrs->LockStore() : E_FAIL; }
    STDMETHODIMP UnlockStore() override { return m_attrs ? m_attrs->UnlockStore() : E_FAIL; }
    STDMETHODIMP GetCount(UINT32* c) override { return m_attrs ? m_attrs->GetCount(c) : E_FAIL; }
    STDMETHODIMP GetItemByIndex(UINT32 i, GUID* k, PROPVARIANT* v) override { return m_attrs ? m_attrs->GetItemByIndex(i, k, v) : E_FAIL; }
    STDMETHODIMP CopyAllItems(IMFAttributes* d) override { return m_attrs ? m_attrs->CopyAllItems(d) : E_FAIL; }

private:
    LONG m_refCount;
    CRITICAL_SECTION m_cs;
    ComPtr<IMFAttributes> m_attrs;
    ComPtr<PhoneCamMediaSource> m_source;
};

HRESULT CreatePhoneCamMediaSource(REFIID riid, void** ppv) {
    auto* act = new (std::nothrow) PhoneCamActivate();
    if (!act) return E_OUTOFMEMORY;
    HRESULT hr = act->QueryInterface(riid, ppv);
    act->Release();
    return hr;
}
