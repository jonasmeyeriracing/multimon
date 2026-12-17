// ETW session, linking our presents to monitor flips, and DXGI latency sampling.
#include "present_tracker.h"

#include <algorithm>
#include <stddef.h>
#include <string.h>

#pragma comment(lib, "advapi32")

namespace
{
    const wchar_t kSessionName[] = L"multimon-present-tracker";
    const GUID kDxgKrnl = { 0x802EC45A, 0x1E99, 0x4B83, { 0x99, 0x20, 0x87, 0xC9, 0x82, 0x77, 0xBA, 0x9D } };
    const GUID kWin32k = { 0x8C416C79, 0xD49B, 0x4F01, { 0xA4, 0x67, 0xE5, 0x6D, 0x3A, 0xA8, 0x23, 0x4C } };
    const GUID kDwmCore = { 0x9E9BBA3C, 0x2E38, 0x40CB, { 0x99, 0xF4, 0x9E, 0x82, 0x81, 0x42, 0x51, 0x64 } };

    const USHORT kVsync = 17;
    const USHORT kQueuePacket = 178;
    const USHORT kPlaneSubmitted = 252;
    const USHORT kPlaneFlip = 259;
    const USHORT kIndependentFlip = 266;
    const USHORT kVsyncPlanes = 273;
    const USHORT kTokenSubmitted = 201;
    const USHORT kDirtyRegion = 42;
    const USHORT kSurfaceUpdate = 196;
    const ULONGLONG kDxgKrnlKeywords = 0x1;
    const ULONGLONG kWin32kKeywords = 0x1000;
    const ULONGLONG kDwmCoreKeywords = 0x81;

    const UINT kFlipWaitsForVsync = 5;
    const ULONGLONG kStaleMs = 3000;
    const ULONGLONG kHiddenCheckMs = 250;

    double ToMs(LONGLONG ticks)
    {
        static const double msPerTick = 1000.0 / double(QpcFrequency());
        return double(ticks) * msPerTick;
    }

#pragma pack(push, 1)
    // Leading fields of VSyncDPC, version 0.
    struct Vsync
    {
        uint64_t adapter;
        uint32_t target;
        uint64_t scannedAddress;
        uint32_t source, frameNumber;
        int64_t qpc;
    };

    // Leading fields of QueuePacket start, version 1.
    struct QueuePacket
    {
        uint64_t context;
        uint32_t type, sequence;
        uint64_t dmaSize;
        uint32_t allocations, patches, present;
    };

    // Leading fields of FlipMultiPlaneOverlay, version 0.
    struct PlaneSubmitted
    {
        uint32_t source, layer, enabled;
    };

    // Leading fields of MMIOFlipMultiPlaneOverlay, version 3; the sequence is in the upper half of sequenceAndIndex.
    struct PlaneFlip
    {
        uint64_t adapter;
        uint32_t source, layer;
        uint64_t sequenceAndIndex, allocation, address;
        uint32_t segment, presentId, adapterMask;
        int32_t rects[12];
        uint32_t colorSpace, status, enabled;
    };

    // Leading fields of IndependentFlip, version 3.
    struct IndependentFlip
    {
        uint64_t context;
        uint32_t sequence, source;
        uint64_t allocation;
        uint32_t interval, plane, swapChainIndex;
        uint64_t surfaceLuid, bindId;
        uint32_t presentCount;
    };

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
        uint64_t surfaceLuid, bindId, presentCount;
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

    // Reads VSyncDPCMultiPlane, version 4: the submit sequences of every flip that this vsync put on screen.
    bool ReadVsyncPlanes(const EVENT_RECORD& event, uint64_t& adapter, UINT& source, std::vector<UINT>& sequences)
    {
        const BYTE* data = static_cast<const BYTE*>(event.UserData);
        size_t left = event.UserDataLength;
        const auto read = [&](void* out, size_t size)
        {
            if (left < size)
                return false;
            memcpy(out, data, size);
            data += size;
            left -= size;
            return true;
        };

        UINT planes = 0, frameNumber = 0, flips = 0;
        uint64_t value = 0;
        if (event.EventHeader.EventDescriptor.Version != 4 || !read(&adapter, 8) || !read(&planes, 4))
            return false;
        for (UINT i = 0; i < planes; ++i)
            if (!read(&value, 8))
                return false;
        if (!read(&source, 4) || !read(&frameNumber, 4) || !read(&flips, 4))
            return false;
        for (UINT i = 0; i < flips && read(&value, 8); ++i)
            sequences.push_back(UINT(value >> 32));
        return true;
    }

    // Samples a grid, because Windows has no direct way to ask whether a window is covered.
    bool ShowsNothingOf(HWND hwnd, const RECT& rect)
    {
        const int grid = 8;
        for (int i = 0; i < grid * grid; ++i)
        {
            const LONG x = rect.left + (rect.right - rect.left) * (2 * (i % grid) + 1) / (2 * grid);
            const LONG y = rect.top + (rect.bottom - rect.top) * (2 * (i / grid) + 1) / (2 * grid);
            if (WindowFromPoint({ x, y }) == hwnd)
                return false;
        }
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
    m_dwmDrawn = m_dwmFlipped = kNone;
    const double refreshHz = layout.CentreMonitor().RefreshHz();
    m_halfRefreshMs = refreshHz > 0.0 ? 500.0 / refreshHz : 0.0;
    m_sameRefresh = m_finishedSameRefresh = {};
    for (const MonitorInfo& monitor : layout.monitors)
    {
        Display display;
        display.rect = monitor.rect;
        display.identified = monitor.hasVidPn;
        display.source = monitor.sourceId;
        display.target = monitor.targetId;
        m_displays.push_back(display);
    }
}

void PresentTracker::AddPresents(const FramePresents& presents)
{
    const std::lock_guard lock(m_mutex);
    // Present counts restart when the swapchains are recreated.
    if (presents.swapChainSet != m_swapChainSet)
        ForgetSurfaces();
    m_swapChainSet = presents.swapChainSet;
    m_swapChainCount = presents.count;
    m_presentThread = GetCurrentThreadId();
    m_newestFrame = presents.frameNumber;
    m_frames[presents.frameNumber % kPresents] = { presents };
}

void PresentTracker::UpdateHidden(HWND hwnd)
{
    const ULONGLONG now = GetTickCount64();
    if (!m_enabled || now - m_lastHiddenTick < kHiddenCheckMs)
        return;
    m_lastHiddenTick = now;
    for (Display& display : m_displays)
    {
        const bool hidden = ShowsNothingOf(hwnd, display.rect);
        const std::lock_guard lock(m_mutex);
        display.hidden = hidden;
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
    status.noDisplayEvents = fresh && m_noDisplayEvents;
    for (const Display& display : m_displays)
        status.displays.push_back(fresh ? display.info : DisplayPresentInfo{});
    if (fresh)
        status.sameRefresh = m_finishedSameRefresh;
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

    error = EnableEvents(m_session, kDxgKrnl, kDxgKrnlKeywords, { kVsync, kQueuePacket, kPlaneSubmitted, kPlaneFlip, kIndependentFlip, kVsyncPlanes });
    if (error == ERROR_SUCCESS)
        error = EnableEvents(m_session, kWin32k, kWin32kKeywords, { kTokenSubmitted });
    if (error == ERROR_SUCCESS)
        error = EnableEvents(m_session, kDwmCore, kDwmCoreKeywords, { kDirtyRegion, kSurfaceUpdate });
    if (error != ERROR_SUCCESS)
        return error;

    // Raw timestamps are QPC values, like the Present() times they are compared with.
    EVENT_TRACE_LOGFILEW log = {};
    log.LoggerName = const_cast<wchar_t*>(kSessionName);
    log.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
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
        m_sawVsync = false;
        m_dwmThread = 0;
        ForgetSurfaces();
        m_sameRefresh = {};
        for (Display& display : m_displays)
        {
            display.planesKnown = display.planesOn = 0;
            display.ResetCounts();
        }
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
    const bool kernel = IsEqualGUID(header.ProviderId, kDxgKrnl);
    const bool win32k = IsEqualGUID(header.ProviderId, kWin32k);
    if (!kernel && !win32k && !IsEqualGUID(header.ProviderId, kDwmCore))
        return;

    // Not ending a period amid a round of vsyncs keeps the monitors' frame numbers comparable.
    const LONGLONG now = header.TimeStamp.QuadPart;
    if (!m_periodStart)
        m_periodStart = now;
    if (ToMs(now - m_periodStart) >= 1000.0 && ToMs(now - m_lastVsync) > 1.0)
    {
        FinishPeriod();
        m_periodStart = now;
    }

    const std::lock_guard lock(m_mutex);
    TokenSubmitted token;
    if (kernel)
    {
        OnKernelEvent(event);
    }
    else if (!win32k)
    {
        OnDwmEvent(event);
    }
    else if (header.ProcessId == GetCurrentProcessId() && ReadEvent(event, 1, token))
    {
        OnToken(token.surfaceLuid, UINT(token.presentCount), now, header.ThreadId);
    }
}

void PresentTracker::ForgetSurfaces()
{
    m_surfaces = {};
    m_dwmDrawn = m_dwmFlipped = kNone;
    m_flips = {};
    for (Display& display : m_displays)
        display.lastShown = display.lastIndependent = 0;
}

void PresentTracker::OnToken(uint64_t surfaceLuid, UINT presentCount, LONGLONG time, DWORD thread)
{
    const size_t known = FindSurface(surfaceLuid);
    if (!surfaceLuid || !presentCount || (known != kNone && FindFrame(known, presentCount)))
        return;

    // This event was logged inside Present(), so it belongs to the last one that started before it.
    const FramePresents* frame = nullptr;
    for (uint64_t number = m_newestFrame; number && m_newestFrame - number < kPresents && !frame; --number)
    {
        const FramePresents& candidate = m_frames[number % kPresents].presents;
        if (candidate.frameNumber == number && candidate.presents[0].start <= time)
            frame = &candidate;
    }
    if (!frame || frame->swapChainSet != m_swapChainSet)
        return;
    size_t index = 0;
    while (index + 1 < frame->count && frame->presents[index + 1].start <= time)
        ++index;

    // With several swapchains the counts can be equal, so only the call itself proves which one it was.
    const PresentRecord& present = frame->presents[index];
    const bool insideCall = thread == m_presentThread && time <= present.end;
    if (present.presentCount != presentCount || (frame->count > 1 && !insideCall))
        return;

    Surface& surface = m_surfaces[index];
    if (surface.luid && surface.luid != surfaceLuid)
        ForgetSurfaces();
    surface.luid = surfaceLuid;
    surface.frameOffset = frame->frameNumber - presentCount;
}

size_t PresentTracker::FindSurface(uint64_t surfaceLuid) const
{
    for (size_t i = 0; i < m_surfaces.size(); ++i)
        if (surfaceLuid && m_surfaces[i].luid == surfaceLuid)
            return i;
    return kNone;
}

size_t PresentTracker::SurfaceOf(const Display& display) const
{
    // Swapchain i fills monitor i; a single monitor that shows all three follows the centre one.
    if (m_swapChainCount == 1)
        return 0;
    return m_displays.size() == m_swapChainCount ? size_t(&display - m_displays.data()) : m_swapChainCount / 2;
}

PresentTracker::Frame* PresentTracker::FindFrame(size_t surface, UINT presentCount)
{
    if (!m_surfaces[surface].frameOffset)
        return nullptr;
    const uint64_t frameNumber = *m_surfaces[surface].frameOffset + presentCount;
    Frame& frame = m_frames[frameNumber % kPresents];
    const bool found = frame.presents.frameNumber == frameNumber && frame.presents.swapChainSet == m_swapChainSet && frame.presents.presents[surface].presentCount == presentCount;
    return found ? &frame : nullptr;
}

void PresentTracker::OnDwmEvent(const EVENT_RECORD& event)
{
    SurfaceUpdate update;
    DirtyRegion region;
    const USHORT id = event.EventHeader.EventDescriptor.Id;
    if (id == kSurfaceUpdate && ReadEvent(event, 0, update))
    {
        const size_t surface = FindSurface(update.surfaceLuid);
        if (surface != kNone)
            m_surfaces[surface].dwmPresent = UINT(update.presentCount);
    }
    else if (id == kDirtyRegion && ReadEvent(event, 0, region))
    {
        // DWM reports what it redraws one monitor at a time, just before it flips that monitor.
        m_dwmThread = event.EventHeader.ThreadId;
        m_dwmDrawn = kNone;
        const RECT rect = { LONG(region.left), LONG(region.top), LONG(region.right), LONG(region.bottom) };
        for (size_t i = 0; i < m_displays.size(); ++i)
        {
            RECT overlap;
            if (IntersectRect(&overlap, &rect, &m_displays[i].rect))
                m_dwmDrawn = i;
        }
    }
}

void PresentTracker::OnKernelEvent(const EVENT_RECORD& event)
{
    const LONGLONG now = event.EventHeader.TimeStamp.QuadPart;
    const bool dwm = m_dwmThread && event.EventHeader.ThreadId == m_dwmThread;
    switch (event.EventHeader.EventDescriptor.Id)
    {
    case kVsync:
    {
        Vsync vsync;
        if (!ReadEvent(event, 0, vsync))
            break;
        for (Display& display : m_displays)
        {
            // Kernel events name the adapter only by address; this ties the address to the monitor.
            if (!display.identified || vsync.source != display.source || vsync.target != display.target)
                continue;
            display.adapter = vsync.adapter;
            display.vsync = vsync.qpc;
            m_lastVsync = now;
            m_sawVsync = true;
        }
        break;
    }
    case kVsyncPlanes:
    {
        uint64_t adapter = 0;
        UINT source = 0;
        std::vector<UINT> sequences;
        if (!ReadVsyncPlanes(event, adapter, source, sequences))
            break;
        if (Display* display = FindDisplay(adapter, source))
            for (const UINT sequence : sequences)
                FlipShown(*display, sequence, display->vsync, false);
        break;
    }
    case kPlaneFlip:
    {
        PlaneFlip flip;
        if (!ReadEvent(event, 3, flip) || flip.layer >= 32)
            break;
        if (Display* display = FindDisplay(flip.adapter, flip.source))
        {
            const UINT plane = 1u << flip.layer;
            display->planesKnown |= plane;
            display->planesOn = flip.enabled ? display->planesOn | plane : display->planesOn & ~plane;
            if (flip.enabled && flip.status != kFlipWaitsForVsync)
                FlipShown(*display, UINT(flip.sequenceAndIndex >> 32), now, true);
        }
        break;
    }
    case kIndependentFlip:
    {
        IndependentFlip flip;
        if (!ReadEvent(event, 3, flip))
            break;
        const size_t surface = FindSurface(flip.surfaceLuid);
        if (surface == kNone)
            break;
        AddFlip({ flip.source, flip.sequence, flip.presentCount, flip.plane, false, surface });
        for (Display& display : m_displays)
            if (display.source == flip.source && SurfaceOf(display) == surface)
                display.lastIndependent = flip.presentCount;
        break;
    }
    case kPlaneSubmitted:
    {
        // A DWM flip that follows no redraw of that monitor repeats the previous picture.
        PlaneSubmitted plane;
        if (!dwm || !ReadEvent(event, 0, plane) || plane.layer != 0)
            break;
        const bool drawn = plane.enabled && m_dwmDrawn != kNone && m_displays[m_dwmDrawn].source == plane.source;
        m_dwmFlipped = drawn ? m_dwmDrawn : kNone;
        m_dwmDrawn = kNone;
        break;
    }
    case kQueuePacket:
    {
        QueuePacket packet;
        if (!dwm || m_dwmFlipped == kNone || !ReadEvent(event, 1, packet) || !packet.present)
            break;
        // DWM does not draw frames that this monitor already got by independent flip.
        const Display& display = m_displays[m_dwmFlipped];
        const size_t surface = SurfaceOf(display);
        const UINT presentCount = m_surfaces[surface].dwmPresent;
        if (presentCount > display.lastIndependent)
            AddFlip({ display.source, packet.sequence, presentCount, 0, true, surface });
        m_dwmFlipped = kNone;
        break;
    }
    }
}

void PresentTracker::AddFlip(const Flip& flip)
{
    m_flips[m_nextFlip] = flip;
    m_nextFlip = (m_nextFlip + 1) % kFlips;
}

PresentTracker::Display* PresentTracker::FindDisplay(uint64_t adapter, UINT source)
{
    for (Display& display : m_displays)
        if (display.adapter && display.adapter == adapter && display.source == source)
            return &display;
    return nullptr;
}

void PresentTracker::FlipShown(Display& display, UINT sequence, LONGLONG time, bool tearing)
{
    const auto flip = std::find_if(m_flips.begin(), m_flips.end(), [&](const Flip& f)
    {
        return f.presentCount && f.source == display.source && f.sequence == sequence && f.surface == SurfaceOf(display);
    });
    if (flip == m_flips.end())
        return;

    FlipMode mode = FlipMode::ComposedFlip;
    if (!flip->composed)
    {
        const UINT ours = 1u << flip->layer;
        if (display.planesOn & ~ours)
            mode = FlipMode::HardwareComposedIndependentFlip;
        else
            mode = (display.planesKnown | ours) & 1 ? FlipMode::HardwareIndependentFlip : FlipMode::IndependentFlip;
    }
    ++display.modes[size_t(mode)];
    display.tears += tearing;
    CountFrame(display, flip->presentCount, time);
    *flip = {};
}

void PresentTracker::CountFrame(Display& display, UINT presentCount, LONGLONG time)
{
    // Only the first time that a frame appears on a monitor counts.
    const size_t surface = SurfaceOf(display);
    Frame* frame = FindFrame(surface, presentCount);
    if (presentCount <= display.lastShown || !frame || time < frame->presents.presents[surface].start)
        return;
    display.lastShown = presentCount;
    display.frameNumber = frame->presents.frameNumber;

    // The frame's first Present starts the clock, so that the monitors can be compared.
    const double ms = ToMs(time - frame->presents.presents[0].start);
    display.low = display.samples ? std::min(display.low, ms) : ms;
    display.high = display.samples ? std::max(display.high, ms) : ms;
    display.sum += ms;
    ++display.samples;

    // Offsets compare the same frame on both monitors, whichever of them shows it first.
    const size_t index = &display - m_displays.data();
    const size_t centre = m_displays.size() / 2;
    frame->shown[index] = time;
    for (size_t i = 0; i < m_displays.size(); ++i)
    {
        if (i == centre || (index != centre && index != i) || !frame->shown[i] || !frame->shown[centre])
            continue;
        m_displays[i].offsetSum += ToMs(frame->shown[i] - frame->shown[centre]);
        ++m_displays[i].sharedFrames;
    }

    const auto [first, last] = std::minmax_element(frame->shown.begin(), frame->shown.end());
    if (m_displays.size() != frame->shown.size() || !*first || m_halfRefreshMs <= 0.0)
        return;
    const double spread = ToMs(*last - *first);
    ++m_sameRefresh.frames;
    m_sameRefresh.together += spread < m_halfRefreshMs;
    m_sameRefresh.worstSpreadMs = std::max(m_sameRefresh.worstSpreadMs, spread);
}

ULONG PresentTracker::QueryLostEvents() const
{
    SessionProperties session = MakeSessionProperties();
    if (ControlTraceW(m_session, nullptr, &session.properties, EVENT_TRACE_CONTROL_QUERY) != ERROR_SUCCESS)
        return 0;
    return session.properties.EventsLost + session.properties.RealTimeBuffersLost;
}

void PresentTracker::Display::ResetCounts()
{
    std::fill(std::begin(modes), std::end(modes), 0);
    tears = samples = sharedFrames = 0;
    sum = offsetSum = 0.0;
}

void PresentTracker::FinishPeriod()
{
    const ULONG lostEvents = QueryLostEvents();
    const std::lock_guard lock(m_mutex);
    m_lostEvents = std::max(m_lostEvents, lostEvents);
    m_noDisplayEvents = !m_sawVsync;
    m_sawVsync = false;
    // A covered monitor shows nothing of our window, so its times do not count.
    const bool hidden = std::any_of(m_displays.begin(), m_displays.end(), [](const Display& display) { return display.hidden; });
    m_finishedSameRefresh = hidden ? SameRefreshInfo{} : m_sameRefresh;
    m_sameRefresh = {};
    for (Display& display : m_displays)
    {
        UINT flips = 0;
        size_t most = 0;
        for (size_t i = 0; i < _countof(display.modes); ++i)
        {
            flips += display.modes[i];
            if (display.modes[i] > display.modes[most])
                most = i;
        }

        DisplayPresentInfo& info = display.info;
        info = {};
        if (display.hidden)
        {
            info.mode = FlipMode::Hidden;
        }
        else if (flips)
        {
            info.mode = display.modes[most] > flips * 0.9 ? FlipMode(most) : FlipMode::Changing;
            info.tearing = display.tears > flips / 2;
            info.samples = display.samples;
            info.frameNumber = display.frameNumber;
            info.sharedFrames = display.sharedFrames;
            if (display.samples)
            {
                info.averageMs = display.sum / display.samples;
                info.minMs = display.low;
                info.maxMs = display.high;
            }
            if (display.sharedFrames)
                info.offsetMs = display.offsetSum / display.sharedFrames;
        }

        display.ResetCounts();
    }
    m_lastPeriodTick = GetTickCount64();
}

void WindowLatency::Sample(const Gpu& gpu)
{
    const LONGLONG now = QpcNow();

    // The sync time belongs to the frame only if its refresh is also the latest one.
    DXGI_FRAME_STATISTICS stats = {};
    if (SUCCEEDED(gpu.CentreSwapChain()->GetFrameStatistics(&stats)) && stats.PresentCount != m_lastCount && stats.PresentRefreshCount == stats.SyncRefreshCount)
    {
        if (const FramePresents* frame = gpu.FindPresents(stats.PresentCount))
        {
            const double ms = ToMs(stats.SyncQPCTime.QuadPart - frame->presents[0].start);
            // Negative means the frame was dated to a sync that began before Present was called.
            m_sawNegative |= ms < 0.0;
            m_low = m_samples ? std::min(m_low, ms) : ms;
            m_high = m_samples ? std::max(m_high, ms) : ms;
            m_sum += ms;
            ++m_samples;
            m_lastFrame = frame->frameNumber;
        }
        m_lastCount = stats.PresentCount;
    }

    if (now - m_periodStart >= QpcFrequency())
    {
        m_skipsVsync = m_sawNegative;
        m_valid = m_samples > 0 && !m_sawNegative;
        if (m_valid)
        {
            m_averageMs = m_sum / m_samples;
            m_minMs = m_low;
            m_maxMs = m_high;
        }
        m_periodStart = now;
        m_samples = 0;
        m_sum = 0.0;
        m_sawNegative = false;
    }
}
