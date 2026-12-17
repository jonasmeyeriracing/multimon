// ETW session, event handling and DXGI latency sampling.
#include "present_tracker.h"

#include <algorithm>
#include <stddef.h>
#include <string.h>

#pragma comment(lib, "advapi32")

namespace
{
    const wchar_t kSessionName[] = L"multimon-present-tracker";
    const GUID kWin32k = { 0x8C416C79, 0xD49B, 0x4F01, { 0xA4, 0x67, 0xE5, 0x6D, 0x3A, 0xA8, 0x23, 0x4C } };
    const GUID kDwmCore = { 0x9E9BBA3C, 0x2E38, 0x40CB, { 0x99, 0xF4, 0x9E, 0x82, 0x81, 0x42, 0x51, 0x64 } };

    const USHORT kTokenSubmitted = 201;
    const USHORT kDirtyRegion = 42;
    const USHORT kSurfaceUpdate = 196;
    const ULONGLONG kWin32kKeywords = 0x1000;
    const ULONGLONG kDwmCoreKeywords = 0x81;

    // Event timestamps are in units of 100 ns.
    const LONGLONG kPeriod = 10'000'000;
    const ULONGLONG kStaleMs = 3000;

#pragma pack(push, 1)
    // Leading fields of TokenCompositionSurfaceObject, version 1.
    struct TokenSubmitted
    {
        uint64_t token, surfaceObject;
        uint32_t swapChainIndex;
        uint64_t presentCount, surfaceLuid;
    };

    // Leading fields of SCHEDULE_SURFACEUPDATE, version 0.
    struct SurfaceUpdate
    {
        uint64_t surfaceLuid, bindId, presentCount, fenceValue;
        uint32_t directFlip, alphaMode;
        uint64_t monitorAssociation;
        uint32_t stereoPreferRight, temporaryMono, swapPool, contentType, independentFlip;
    };

    // ETWGUID_DIRTYREGIONEVENT, version 0, in desktop coordinates.
    struct DirtyRegion
    {
        uint32_t id, z;
        float left, top, right, bottom;
    };
#pragma pack(pop)

    struct SessionProperties
    {
        EVENT_TRACE_PROPERTIES properties;
        wchar_t name[_countof(kSessionName)];
    };

    SessionProperties MakeSessionProperties()
    {
        SessionProperties session = {};
        session.properties.Wnode.BufferSize = sizeof(session);
        session.properties.Wnode.Flags = WNODE_FLAG_TRACED_GUID;
        session.properties.Wnode.ClientContext = 1;
        session.properties.BufferSize = 64;
        session.properties.MinimumBuffers = 32;
        session.properties.MaximumBuffers = 128;
        session.properties.FlushTimer = 1;
        session.properties.LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
        session.properties.LoggerNameOffset = offsetof(SessionProperties, name);
        return session;
    }

    ULONG EnableEvents(TRACEHANDLE session, const GUID& provider, ULONGLONG keywords, std::initializer_list<USHORT> ids)
    {
        std::vector<BYTE> storage(offsetof(EVENT_FILTER_EVENT_ID, Events) + ids.size() * sizeof(USHORT));
        EVENT_FILTER_EVENT_ID* filter = reinterpret_cast<EVENT_FILTER_EVENT_ID*>(storage.data());
        filter->FilterIn = TRUE;
        filter->Count = USHORT(ids.size());
        std::copy(ids.begin(), ids.end(), filter->Events);

        EVENT_FILTER_DESCRIPTOR descriptor = {};
        descriptor.Ptr = reinterpret_cast<ULONGLONG>(filter);
        descriptor.Size = ULONG(storage.size());
        descriptor.Type = EVENT_FILTER_TYPE_EVENT_ID;
        ENABLE_TRACE_PARAMETERS parameters = {};
        parameters.Version = ENABLE_TRACE_PARAMETERS_VERSION_2;
        parameters.EnableFilterDesc = &descriptor;
        parameters.FilterDescCount = 1;
        return EnableTraceEx2(session, &provider, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_INFORMATION, keywords, 0, 0, &parameters);
    }

    template <typename T>
    bool ReadEvent(const EVENT_RECORD& event, UCHAR version, T& data)
    {
        if (event.EventHeader.EventDescriptor.Version != version || event.UserDataLength < sizeof(T))
            return false;
        memcpy(&data, event.UserData, sizeof(T));
        return true;
    }
}

PresentTracker::~PresentTracker()
{
    Stop();
}

void PresentTracker::SetEnabled(bool enabled)
{
    if (enabled == m_enabled)
        return;
    m_enabled = enabled;
    if (enabled)
        Start();
    else
        Stop();
}

void PresentTracker::SetLayout(const MonitorLayout& layout)
{
    const std::lock_guard lock(m_mutex);
    m_displays.clear();
    for (const MonitorInfo& monitor : layout.monitors)
    {
        Display display;
        display.rect = monitor.rect;
        display.refreshHz = monitor.RefreshHz();
        m_displays.push_back(display);
    }
}

TrackerStatus PresentTracker::Status() const
{
    const std::lock_guard lock(m_mutex);
    TrackerStatus status;
    status.running = m_running;
    status.error = m_error;
    status.lostEvents = m_lostEvents;
    const bool fresh = m_running && GetTickCount64() - m_lastPeriodTick < kStaleMs;
    for (const Display& display : m_displays)
        status.displays.push_back(fresh ? display.info : DisplayPresentInfo{});
    return status;
}

ULONG PresentTracker::StartSession()
{
    SessionProperties session = MakeSessionProperties();
    ULONG error = StartTraceW(&m_session, kSessionName, &session.properties);
    if (error == ERROR_ALREADY_EXISTS)
    {
        // A crashed run leaves its session behind, and only this app uses this name.
        session = MakeSessionProperties();
        ControlTraceW(0, kSessionName, &session.properties, EVENT_TRACE_CONTROL_STOP);
        session = MakeSessionProperties();
        error = StartTraceW(&m_session, kSessionName, &session.properties);
    }
    if (error != ERROR_SUCCESS)
    {
        m_session = 0;
        return error;
    }

    error = EnableEvents(m_session, kWin32k, kWin32kKeywords, { kTokenSubmitted });
    if (error == ERROR_SUCCESS)
        error = EnableEvents(m_session, kDwmCore, kDwmCoreKeywords, { kDirtyRegion, kSurfaceUpdate });
    if (error != ERROR_SUCCESS)
        return error;

    EVENT_TRACE_LOGFILEW log = {};
    log.LoggerName = const_cast<wchar_t*>(kSessionName);
    log.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    log.EventRecordCallback = [](EVENT_RECORD* event) { static_cast<PresentTracker*>(event->UserContext)->OnEvent(*event); };
    log.Context = this;
    m_trace = OpenTraceW(&log);
    return m_trace == INVALID_PROCESSTRACE_HANDLE ? GetLastError() : ERROR_SUCCESS;
}

void PresentTracker::Start()
{
    {
        const std::lock_guard lock(m_mutex);
        m_lostEvents = 0;
        m_lastPeriodTick = 0;
        m_surfaceLuid = 0;
        m_updates = m_independentFlips = 0;
        for (Display& display : m_displays)
            display.redraws = 0;
    }
    m_periodStart = 0;

    const ULONG error = StartSession();
    if (error != ERROR_SUCCESS)
        Stop();
    {
        const std::lock_guard lock(m_mutex);
        m_error = error;
        m_running = error == ERROR_SUCCESS;
    }
    if (error != ERROR_SUCCESS)
        return;

    m_thread = std::thread([this]
    {
        ProcessTrace(&m_trace, 1, nullptr, nullptr);
        // Also reached if something else stops the session.
        const std::lock_guard lock(m_mutex);
        m_running = false;
    });
}

void PresentTracker::Stop()
{
    if (m_session)
    {
        SessionProperties session = MakeSessionProperties();
        ControlTraceW(m_session, nullptr, &session.properties, EVENT_TRACE_CONTROL_STOP);
    }
    if (m_trace != INVALID_PROCESSTRACE_HANDLE)
        CloseTrace(m_trace);
    if (m_thread.joinable())
        m_thread.join();
    m_session = 0;
    m_trace = INVALID_PROCESSTRACE_HANDLE;
}

void PresentTracker::OnEvent(const EVENT_RECORD& event)
{
    const EVENT_HEADER& header = event.EventHeader;
    const bool win32k = IsEqualGUID(header.ProviderId, kWin32k);
    if (!win32k && !IsEqualGUID(header.ProviderId, kDwmCore))
        return;

    const LONGLONG now = header.TimeStamp.QuadPart;
    if (!m_periodStart)
        m_periodStart = now;
    if (now - m_periodStart >= kPeriod)
    {
        FinishPeriod(double(now - m_periodStart) / kPeriod);
        m_periodStart = now;
    }

    const std::lock_guard lock(m_mutex);
    if (win32k)
    {
        // Always taking the newest surface follows the swapchain when it is recreated.
        TokenSubmitted token;
        if (header.EventDescriptor.Id == kTokenSubmitted && header.ProcessId == GetCurrentProcessId() && ReadEvent(event, 1, token))
            m_surfaceLuid = token.surfaceLuid;
        return;
    }

    SurfaceUpdate update;
    if (header.EventDescriptor.Id == kSurfaceUpdate && ReadEvent(event, 0, update))
    {
        if (m_surfaceLuid && update.surfaceLuid == m_surfaceLuid)
        {
            ++m_updates;
            m_independentFlips += update.independentFlip != 0;
        }
        return;
    }

    DirtyRegion region;
    if (header.EventDescriptor.Id == kDirtyRegion && ReadEvent(event, 0, region))
    {
        const RECT rect = { LONG(region.left), LONG(region.top), LONG(region.right), LONG(region.bottom) };
        for (Display& display : m_displays)
            display.redraws += EqualRect(&rect, &display.rect) != FALSE;
    }
}

ULONG PresentTracker::QueryLostEvents() const
{
    SessionProperties session = MakeSessionProperties();
    if (ControlTraceW(m_session, nullptr, &session.properties, EVENT_TRACE_CONTROL_QUERY) != ERROR_SUCCESS)
        return 0;
    return session.properties.EventsLost + session.properties.RealTimeBuffersLost;
}

void PresentTracker::FinishPeriod(double seconds)
{
    const ULONG lostEvents = QueryLostEvents();
    const std::lock_guard lock(m_mutex);
    m_lostEvents = std::max(m_lostEvents, lostEvents);
    for (Display& display : m_displays)
    {
        // DWM redraws at most once per refresh, however many frames were presented.
        const double expected = std::min(double(m_updates), display.refreshHz * seconds);
        const double share = expected > 0.0 ? display.redraws / expected : 0.0;

        display.info.redrawsPerSecond = display.redraws / seconds;
        if (expected <= 0.0)
            display.info.mode = FlipMode::NoData;
        else if (share > 0.9)
            display.info.mode = FlipMode::Composed;
        else if (share >= 0.1)
            display.info.mode = FlipMode::Mixed;
        else
            display.info.mode = m_independentFlips > m_updates * 0.9 ? FlipMode::InferredIndependentFlip : FlipMode::Unknown;
        display.redraws = 0;
    }
    m_updates = m_independentFlips = 0;
    m_lastPeriodTick = GetTickCount64();
}

void WindowLatency::Sample(const Gpu& gpu)
{
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);

    // The sync time belongs to the frame only if its refresh is also the latest one.
    DXGI_FRAME_STATISTICS stats = {};
    if (SUCCEEDED(gpu.SwapChain()->GetFrameStatistics(&stats)) && stats.PresentCount != m_lastCount && stats.PresentRefreshCount == stats.SyncRefreshCount)
    {
        if (const PresentRecord* present = gpu.FindPresent(stats.PresentCount))
        {
            const double ms = double(stats.SyncQPCTime.QuadPart - present->qpc) * 1000.0 / double(frequency.QuadPart);
            // Negative means the frame was dated to a sync that began before Present was called.
            m_sawNegative |= ms < 0.0;
            m_low = m_samples ? std::min(m_low, ms) : ms;
            m_high = m_samples ? std::max(m_high, ms) : ms;
            m_sum += ms;
            ++m_samples;
            m_lastFrame = present->frameNumber;
        }
        m_lastCount = stats.PresentCount;
    }

    if (now.QuadPart - m_periodStart >= frequency.QuadPart)
    {
        m_skipsVsync = m_sawNegative;
        m_valid = m_samples > 0 && !m_sawNegative;
        if (m_valid)
        {
            m_averageMs = m_sum / m_samples;
            m_minMs = m_low;
            m_maxMs = m_high;
        }
        m_periodStart = now.QuadPart;
        m_samples = 0;
        m_sum = 0.0;
        m_sawNegative = false;
    }
}
