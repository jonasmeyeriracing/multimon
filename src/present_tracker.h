// Per-monitor latency and flip mode from our own ETW session, plus DXGI's own latency figure.
#pragma once

#include "gpu.h"
#include "monitors.h"

#include <evntrace.h>
#include <evntcons.h>

#include <array>
#include <mutex>
#include <optional>
#include <thread>

enum class FlipMode
{
    NoData,
    Hidden,
    Changing,
    ComposedFlip,
    IndependentFlip,
    HardwareIndependentFlip,
    HardwareComposedIndependentFlip,
    Count,
};

// Measured over about one second; times are only valid when their count is not zero.
struct DisplayPresentInfo
{
    FlipMode mode = FlipMode::NoData;
    bool tearing = false;
    UINT samples = 0;
    double averageMs = 0.0, minMs = 0.0, maxMs = 0.0;
    uint64_t frameNumber = 0;
    UINT sharedFrames = 0;
    double offsetMs = 0.0;
};

// Frames that were shown on all three monitors, and how many reached them within half a refresh.
struct SameRefreshInfo
{
    UINT frames = 0, together = 0;
    double worstSpreadMs = 0.0;
};

struct TrackerStatus
{
    bool running = false;
    ULONG error = ERROR_SUCCESS;
    ULONG lostEvents = 0;
    bool noDisplayEvents = false;
    std::vector<DisplayPresentInfo> displays;
    SameRefreshInfo sameRefresh;
};

class PresentTracker
{
public:
    PresentTracker() = default;
    ~PresentTracker();
    PresentTracker(const PresentTracker&) = delete;
    PresentTracker& operator=(const PresentTracker&) = delete;

    // Cheap to call every frame; starts or stops the session when the value changes.
    void SetEnabled(bool enabled);

    void SetLayout(const MonitorLayout& layout);

    // Call after every frame's presents, so that events can be matched to our frame numbers.
    void AddPresents(const FramePresents& presents);

    // Cheap to call every frame; notes which monitors show nothing of our window.
    void UpdateHidden(HWND hwnd);

    TrackerStatus Status() const;

private:
    static constexpr size_t kPresents = 8192;
    static constexpr size_t kFlips = 64;
    static constexpr size_t kNone = SIZE_MAX;

    struct Frame
    {
        FramePresents presents;
        std::array<LONGLONG, 3> shown = {};
    };

    // One swapchain as ETW sees it, and what DWM last took from it.
    struct Surface
    {
        uint64_t luid = 0;
        std::optional<uint64_t> frameOffset;
        UINT dwmPresent = 0;
    };

    // A flip on its way to a monitor, identified by the kernel's submit sequence.
    struct Flip
    {
        UINT source = 0, sequence = 0;
        UINT presentCount = 0;
        UINT layer = 0;
        bool composed = false;
        size_t surface = 0;
    };

    struct Display
    {
        RECT rect = {};
        bool identified = false;
        UINT source = 0, target = 0;
        uint64_t adapter = 0;
        LONGLONG vsync = 0;
        UINT planesKnown = 0, planesOn = 0;
        UINT lastShown = 0, lastIndependent = 0;
        bool hidden = false;

        UINT modes[size_t(FlipMode::Count)] = {};
        UINT tears = 0;
        uint64_t frameNumber = 0;
        UINT samples = 0;
        double sum = 0.0, low = 0.0, high = 0.0;
        UINT sharedFrames = 0;
        double offsetSum = 0.0;
        DisplayPresentInfo info;

        void ResetCounts();
    };

    ULONG StartSession();
    void Start();
    void Stop();
    void OnEvent(const EVENT_RECORD& event);
    void OnKernelEvent(const EVENT_RECORD& event);
    void OnDwmEvent(const EVENT_RECORD& event);
    void ForgetSurfaces();
    void OnToken(uint64_t surfaceLuid, UINT presentCount, LONGLONG time, DWORD thread);
    size_t FindSurface(uint64_t surfaceLuid) const;
    size_t SurfaceOf(const Display& display) const;
    Frame* FindFrame(size_t surface, UINT presentCount);
    void AddFlip(const Flip& flip);
    Display* FindDisplay(uint64_t adapter, UINT source);
    void FlipShown(Display& display, UINT sequence, LONGLONG time, bool tearing);
    void CountFrame(Display& display, UINT presentCount, LONGLONG time);
    void FinishPeriod();
    ULONG QueryLostEvents() const;

    bool m_enabled = false;
    TRACEHANDLE m_session = 0;
    TRACEHANDLE m_trace = INVALID_PROCESSTRACE_HANDLE;
    std::thread m_thread;
    LONGLONG m_periodStart = 0, m_lastVsync = 0;

    mutable std::mutex m_mutex;
    bool m_running = false;
    ULONG m_error = ERROR_SUCCESS;
    ULONG m_lostEvents = 0;
    bool m_sawVsync = false, m_noDisplayEvents = false;
    ULONGLONG m_lastPeriodTick = 0, m_lastHiddenTick = 0;
    std::array<Surface, kMaxSwapChains> m_surfaces;
    UINT m_swapChainSet = 0, m_swapChainCount = 1;

    // What DWM last drew and flipped, all on its one render thread.
    DWORD m_dwmThread = 0;
    size_t m_dwmDrawn = kNone, m_dwmFlipped = kNone;

    std::vector<Display> m_displays;
    double m_halfRefreshMs = 0.0;
    SameRefreshInfo m_sameRefresh, m_finishedSameRefresh;

    std::vector<Frame> m_frames = std::vector<Frame>(kPresents);
    uint64_t m_newestFrame = 0;
    DWORD m_presentThread = 0;
    std::array<Flip, kFlips> m_flips = {};
    size_t m_nextFlip = 0;
};

// Average, minimum and maximum over about one second of DXGI frame statistics.
class WindowLatency
{
public:
    void Sample(const Gpu& gpu);

    bool Valid() const { return m_valid; }
    bool SkipsVsync() const { return m_skipsVsync; }
    double AverageMs() const { return m_averageMs; }
    double MinMs() const { return m_minMs; }
    double MaxMs() const { return m_maxMs; }
    uint64_t LastFrame() const { return m_lastFrame; }

private:
    LONGLONG m_periodStart = 0;
    UINT m_lastCount = 0;
    uint64_t m_lastFrame = 0;
    UINT m_samples = 0;
    double m_sum = 0.0, m_low = 0.0, m_high = 0.0;
    bool m_sawNegative = false;
    bool m_valid = false, m_skipsVsync = false;
    double m_averageMs = 0.0, m_minMs = 0.0, m_maxMs = 0.0;
};
