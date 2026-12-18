// Reads every swapchain's frame statistics once per frame and sums them up per second.
#include "dxgi_readout.h"

#include <algorithm>

namespace
{
    // Results older than this are from before a pause, such as a minimised window.
    const LONGLONG kStaleSeconds = 3;

    // More frames dated before their own Present() than this share means that frames do not wait for vertical sync.
    const double kMaxEarlyShare = 0.1;

    double ToMs(LONGLONG ticks)
    {
        static const double msPerTick = 1000.0 / double(QpcFrequency());
        return double(ticks) * msPerTick;
    }
}

void DxgiReadout::SetLayout(const MonitorLayout& layout)
{
    const double refreshHz = layout.CentreMonitor().RefreshHz();
    m_halfRefreshMs = refreshHz > 0.0 ? 500.0 / refreshHz : 0.0;
    m_together = m_finishedTogether = {};
}

void DxgiReadout::SwapChain::ResetCounts()
{
    std::fill(std::begin(modes), std::end(modes), 0);
    modeFailures = presented = samples = early = sharedFrames = 0;
    sum = offsetSum = 0.0;
}

void DxgiReadout::Restart(const FramePresents& presents)
{
    // Present counts restart with new swapchains, so nothing measured so far still applies.
    m_swapChainSet = presents.swapChainSet;
    m_count = presents.count;
    m_swapChains = {};
    m_frames.assign(kFrames, {});
    m_together = m_finishedTogether = {};
    m_periodStart = m_lastFinish = 0;
}

void DxgiReadout::Sample(const Gpu& gpu)
{
    const FramePresents& presents = gpu.LastPresents();
    if (presents.swapChainSet != m_swapChainSet || presents.count != m_count)
        Restart(presents);
    m_frames[presents.frameNumber % kFrames] = { presents.frameNumber };
    ++m_together.presented;

    for (UINT i = 0; i < m_count; ++i)
    {
        SwapChain& swapChain = m_swapChains[i];
        IDXGISwapChain3* dxgiSwapChain = gpu.SwapChainAt(i);
        ++swapChain.presented;
        ReadMode(swapChain, dxgiSwapChain);

        DXGI_FRAME_STATISTICS stats = {};
        if (FAILED(dxgiSwapChain->GetFrameStatistics(&stats)) || stats.PresentCount == swapChain.lastCount)
            continue;
        swapChain.lastCount = stats.PresentCount;
        const FramePresents* frame = gpu.FindPresents(i, stats.PresentCount);
        if (!frame)
            continue;
        swapChain.frameNumber = frame->frameNumber;
        // The sync time belongs to the frame only if its refresh is also the latest one.
        if (stats.PresentRefreshCount == stats.SyncRefreshCount)
            CountFrame(i, *frame, stats.SyncQPCTime.QuadPart);
    }

    const LONGLONG now = QpcNow();
    if (!m_periodStart)
        m_periodStart = now;
    if (now - m_periodStart >= QpcFrequency())
        FinishPeriod(now);
}

void DxgiReadout::ReadMode(SwapChain& swapChain, IDXGISwapChain3* dxgiSwapChain)
{
    // Not kept between frames, because a reference would keep a released swapchain alive.
    ComPtr<IDXGISwapChainMedia> media;
    DXGI_FRAME_STATISTICS_MEDIA stats = {};
    HRESULT hr = dxgiSwapChain->QueryInterface(IID_PPV_ARGS(&media));
    if (SUCCEEDED(hr))
        hr = media->GetFrameStatisticsMedia(&stats);
    if (SUCCEEDED(hr) && UINT(stats.CompositionMode) < _countof(swapChain.modes))
    {
        ++swapChain.modes[stats.CompositionMode];
        return;
    }
    ++swapChain.modeFailures;
    swapChain.modeResult = FAILED(hr) ? hr : E_UNEXPECTED;
}

void DxgiReadout::CountFrame(size_t index, const FramePresents& presents, LONGLONG time)
{
    // Earlier than its own Present() means the frame was dated to a sync that it did not wait for.
    SwapChain& swapChain = m_swapChains[index];
    if (time < presents.presents[index].start)
    {
        ++swapChain.early;
        return;
    }

    // The frame's first Present starts the clock, so that the swapchains can be compared.
    const double ms = ToMs(time - presents.presents[0].start);
    swapChain.low = swapChain.samples ? std::min(swapChain.low, ms) : ms;
    swapChain.high = swapChain.samples ? std::max(swapChain.high, ms) : ms;
    swapChain.sum += ms;
    ++swapChain.samples;

    Frame& frame = m_frames[presents.frameNumber % kFrames];
    if (frame.number != presents.frameNumber || frame.shown[index])
        return;
    frame.shown[index] = time;

    // Offsets compare the same frame on both swapchains, whichever of them DXGI timed first.
    const size_t centre = m_count / 2;
    for (size_t i = 0; i < m_count; ++i)
    {
        if (i == centre || (index != centre && index != i) || !frame.shown[i] || !frame.shown[centre])
            continue;
        m_swapChains[i].offsetSum += ToMs(frame.shown[i] - frame.shown[centre]);
        ++m_swapChains[i].sharedFrames;
    }

    const auto [first, last] = std::minmax_element(frame.shown.begin(), frame.shown.end());
    if (m_count != frame.shown.size() || !*first || m_halfRefreshMs <= 0.0)
        return;
    const double spread = ToMs(*last - *first);
    ++m_together.frames;
    m_together.together += spread < m_halfRefreshMs;
    m_together.worstSpreadMs = std::max(m_together.worstSpreadMs, spread);
}

void DxgiReadout::FinishPeriod(LONGLONG now)
{
    // After a pause the counts mix old and new frames, so they are dropped.
    const bool paused = now - m_periodStart > 2 * QpcFrequency();
    bool skipsVsync = false;
    for (UINT i = 0; i < m_count; ++i)
    {
        SwapChain& swapChain = m_swapChains[i];
        DxgiSwapChainInfo& info = swapChain.info;
        info = {};
        info.skipsVsync = swapChain.early > (swapChain.samples + swapChain.early) * kMaxEarlyShare;
        skipsVsync |= info.skipsVsync;

        UINT modes = 0;
        size_t most = 0;
        for (size_t mode = 0; mode < _countof(swapChain.modes); ++mode)
        {
            modes += swapChain.modes[mode];
            if (swapChain.modes[mode] > swapChain.modes[most])
                most = mode;
        }
        if (modes)
            info.mode = swapChain.modes[most] > modes * 0.9 ? DxgiMode(most) : DxgiMode::Changing;
        else if (swapChain.modeFailures)
            info.mode = DxgiMode::Failed;
        info.modeResult = swapChain.modeResult;
        info.presented = swapChain.presented;
        info.samples = swapChain.samples;
        info.frameNumber = swapChain.frameNumber;
        if (swapChain.samples && !info.skipsVsync)
        {
            info.averageMs = swapChain.sum / swapChain.samples;
            info.minMs = swapChain.low;
            info.maxMs = swapChain.high;
        }
        if (swapChain.sharedFrames && !info.skipsVsync)
        {
            info.sharedFrames = swapChain.sharedFrames;
            info.offsetMs = swapChain.offsetSum / swapChain.sharedFrames;
        }
        swapChain.ResetCounts();
    }

    m_finishedTogether = m_together;
    if (skipsVsync)
        m_finishedTogether.frames = m_finishedTogether.together = 0;
    m_together = {};
    m_periodStart = now;
    m_lastFinish = paused ? 0 : now;
}

DxgiStatus DxgiReadout::Status() const
{
    DxgiStatus status;
    const bool fresh = m_lastFinish && QpcNow() - m_lastFinish < kStaleSeconds * QpcFrequency();
    for (UINT i = 0; i < m_count; ++i)
        status.swapChains.push_back(fresh ? m_swapChains[i].info : DxgiSwapChainInfo{});
    if (fresh)
        status.together = m_finishedTogether;
    return status;
}
