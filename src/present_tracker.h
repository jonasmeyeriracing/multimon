// Per-monitor flip mode from our own ETW session, plus DXGI's whole-window latency.
#pragma once

#include "gpu.h"
#include "monitors.h"

#include <evntrace.h>
#include <evntcons.h>

#include <mutex>
#include <thread>

enum class FlipMode
{
    NoData,
    Unknown,
    Composed,
    Mixed,
    InferredIndependentFlip,
};

struct DisplayPresentInfo
{
    FlipMode mode = FlipMode::NoData;
    double redrawsPerSecond = 0.0;
};

struct TrackerStatus
{
    bool running = false;
    ULONG error = ERROR_SUCCESS;
    ULONG lostEvents = 0;
    std::vector<DisplayPresentInfo> displays;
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

    TrackerStatus Status() const;

private:
    struct Display
    {
        RECT rect = {};
        double refreshHz = 0.0;
        UINT redraws = 0;
        DisplayPresentInfo info;
    };

    ULONG StartSession();
    void Start();
    void Stop();
    void OnEvent(const EVENT_RECORD& event);
    void FinishPeriod(double seconds);
    ULONG QueryLostEvents() const;

    bool m_enabled = false;
    TRACEHANDLE m_session = 0;
    TRACEHANDLE m_trace = INVALID_PROCESSTRACE_HANDLE;
    std::thread m_thread;
    LONGLONG m_periodStart = 0;

    mutable std::mutex m_mutex;
    bool m_running = false;
    ULONG m_error = ERROR_SUCCESS;
    ULONG m_lostEvents = 0;
    ULONGLONG m_lastPeriodTick = 0;
    uint64_t m_surfaceLuid = 0;
    UINT m_updates = 0;
    UINT m_independentFlips = 0;
    std::vector<Display> m_displays;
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
