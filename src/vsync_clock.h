// Predicts each monitor's next vertical sync from WaitForVBlank; assumes fixed refresh rates.
#pragma once

#include "monitors.h"

#include <atomic>
#include <memory>
#include <thread>

class VsyncClock
{
public:
    VsyncClock() = default;
    ~VsyncClock();
    VsyncClock(const VsyncClock&) = delete;
    VsyncClock& operator=(const VsyncClock&) = delete;

    // Cheap to call every frame; starts or stops the threads when the value changes.
    void SetEnabled(bool enabled);

    void SetLayout(const MonitorLayout& layout);

    // True if every monitor has a recent vsync time.
    bool Known() const;

    // QPC time just after the vsyncs that are too close, or zero if there is nothing to wait for.
    double HoldUntil(double guardMs) const;

private:
    // Shared with the thread, so that a thread stuck in the driver can be left behind.
    struct Output
    {
        ComPtr<IDXGIOutput> output;
        double period = 0.0;
        std::atomic<LONGLONG> lastVsync = 0;
        std::atomic<bool> stop = false;
    };

    struct Source
    {
        HMONITOR monitor = nullptr;
        double refreshHz = 0.0;
    };

    static void Watch(const std::shared_ptr<Output>& output);
    void Start();
    void Stop();

    bool m_enabled = false;
    std::vector<Source> m_sources;
    std::vector<std::shared_ptr<Output>> m_outputs;
    std::vector<std::thread> m_threads;
};
