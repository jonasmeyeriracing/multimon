// One thread per monitor records vertical sync times.
#include "vsync_clock.h"

#include <algorithm>
#include <math.h>

namespace
{
    const double kMaxHoldMs = 4.0;
    const double kAfterVsyncMs = 0.1;
    const double kStaleMs = 100.0;
    const DWORD kRetryMs = 20;
    const DWORD kStopMs = 200;

    double TicksPerMs()
    {
        static const double ticks = double(QpcFrequency()) / 1000.0;
        return ticks;
    }

    ComPtr<IDXGIOutput> FindOutput(HMONITOR monitor)
    {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
            return nullptr;
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT a = 0; SUCCEEDED(factory->EnumAdapters1(a, &adapter)); ++a)
        {
            ComPtr<IDXGIOutput> output;
            for (UINT o = 0; SUCCEEDED(adapter->EnumOutputs(o, &output)); ++o)
            {
                DXGI_OUTPUT_DESC desc = {};
                if (SUCCEEDED(output->GetDesc(&desc)) && desc.Monitor == monitor)
                    return output;
            }
        }
        return nullptr;
    }
}

VsyncClock::~VsyncClock()
{
    Stop();
}

void VsyncClock::SetEnabled(bool enabled)
{
    if (enabled == m_enabled)
        return;
    m_enabled = enabled;
    if (enabled)
        Start();
    else
        Stop();
}

void VsyncClock::SetLayout(const MonitorLayout& layout)
{
    Stop();
    m_sources.clear();
    for (const MonitorInfo& monitor : layout.monitors)
        m_sources.push_back({ monitor.handle, monitor.RefreshHz() });
    if (m_enabled)
        Start();
}

void VsyncClock::Start()
{
    for (const Source& source : m_sources)
    {
        const auto output = std::make_shared<Output>();
        m_outputs.push_back(output);
        output->output = FindOutput(source.monitor);
        // Without both, the monitor stays unknown and nothing is held.
        if (!output->output || source.refreshHz <= 0.0)
            continue;
        output->period = double(QpcFrequency()) / source.refreshHz;
        m_threads.emplace_back([output] { Watch(output); });
    }
}

void VsyncClock::Stop()
{
    for (const std::shared_ptr<Output>& output : m_outputs)
        output->stop = true;
    for (std::thread& thread : m_threads)
    {
        // WaitForVBlank has no timeout of its own, so do not let it block the exit.
        if (WaitForSingleObject(thread.native_handle(), kStopMs) == WAIT_OBJECT_0)
            thread.join();
        else
            thread.detach();
    }
    m_threads.clear();
    m_outputs.clear();
}

void VsyncClock::Watch(const std::shared_ptr<Output>& output)
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    while (!output->stop)
    {
        const LONGLONG before = QpcNow();
        const HRESULT hr = output->output->WaitForVBlank();
        const LONGLONG now = QpcNow();
        // A sleeping monitor can make the call fail or return at once, so pause instead of spinning.
        if (FAILED(hr) || double(now - before) < output->period / 8.0)
            Sleep(kRetryMs);
        else
            output->lastVsync = now;
    }
}

bool VsyncClock::Known() const
{
    const LONGLONG now = QpcNow();
    return !m_outputs.empty() && std::all_of(m_outputs.begin(), m_outputs.end(), [&](const std::shared_ptr<Output>& output)
    {
        const LONGLONG last = output->lastVsync;
        return last && double(now - last) < kStaleMs * TicksPerMs();
    });
}

double VsyncClock::HoldUntil(double guardMs) const
{
    if (!Known())
        return 0.0;

    const double now = double(QpcNow());
    std::vector<double> vsyncs;
    for (const std::shared_ptr<Output>& output : m_outputs)
    {
        const double last = double(output->lastVsync);
        vsyncs.push_back(last + (floor((now - last) / output->period) + 1.0) * output->period);
    }
    std::sort(vsyncs.begin(), vsyncs.end());

    // Each vsync within the guard of the previous one extends the wait, up to the limit.
    const double guard = guardMs * TicksPerMs(), limit = now + kMaxHoldMs * TicksPerMs();
    double until = now;
    for (const double vsync : vsyncs)
        if (vsync - until < guard && vsync < limit)
            until = vsync;
    return until > now ? until + kAfterVsyncMs * TicksPerMs() : 0.0;
}
