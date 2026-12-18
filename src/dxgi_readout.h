// Per-swapchain latency and presentation mode from DXGI frame statistics, which need no special rights.
#pragma once

#include "gpu.h"
#include "monitors.h"

#include <array>

// The first four follow DXGI_FRAME_PRESENTATION_MODE.
enum class DxgiMode
{
    Composed,
    Overlay,
    None,
    CompositionFailure,
    NoData,
    Changing,
    Failed,
};

// Guessed from timing, because DXGI does not report it for D3D12 swapchains.
enum class InferredFlip
{
    NoData,
    IndependentFlip,
    Composed,
    Tearing,
    Mixed,
};

// Measured over about one second; times are only valid when their count is not zero.
struct DxgiSwapChainInfo
{
    DxgiMode mode = DxgiMode::NoData;
    HRESULT modeResult = S_OK;
    InferredFlip inferred = InferredFlip::NoData;
    UINT inferredSamples = 0;
    double extraRefreshes = 0.0;
    bool skipsVsync = false;
    UINT presented = 0, samples = 0;
    double averageMs = 0.0, minMs = 0.0, maxMs = 0.0;
    uint64_t frameNumber = 0;
    UINT sharedFrames = 0;
    double offsetMs = 0.0;
};

// Frames that DXGI timed on all three swapchains, and how many of them were within half a refresh.
struct DxgiTogetherInfo
{
    UINT presented = 0, frames = 0, together = 0;
    double worstSpreadMs = 0.0;
};

struct DxgiStatus
{
    std::vector<DxgiSwapChainInfo> swapChains;
    DxgiTogetherInfo together;
};

class DxgiReadout
{
public:
    void SetLayout(const MonitorLayout& layout);

    // Call once per frame, right after presenting.
    void Sample(const Gpu& gpu);

    DxgiStatus Status() const;

private:
    static constexpr size_t kFrames = 512;

    struct SwapChain
    {
        UINT lastCount = 0;
        UINT modes[4] = {};
        UINT modeFailures = 0;
        HRESULT modeResult = S_OK;
        UINT presented = 0, samples = 0, early = 0;
        double sum = 0.0, low = 0.0, high = 0.0;
        uint64_t frameNumber = 0;
        UINT sharedFrames = 0;
        double offsetSum = 0.0;
        UINT shownCount = 0;
        LONGLONG shownTime = 0;
        UINT inferred = 0, independent = 0, extraSum = 0;
        DxgiSwapChainInfo info;

        void ResetCounts();
    };

    // When each swapchain showed this frame, or zero if DXGI did not say.
    struct Frame
    {
        uint64_t number = 0;
        std::array<LONGLONG, kMaxSwapChains> shown = {};
    };

    void Restart(const FramePresents& presents);
    void ReadMode(SwapChain& swapChain, IDXGISwapChain3* dxgiSwapChain);
    void CountFrame(size_t index, const FramePresents& presents, LONGLONG time);
    void InferFlip(size_t index, const FramePresents& presents, UINT presentCount, LONGLONG time, const GpuFrameTime* gpuTime);
    double Period(size_t index) const;
    void FinishPeriod(LONGLONG now);

    UINT m_swapChainSet = 0, m_count = 0;
    std::array<SwapChain, kMaxSwapChains> m_swapChains;
    std::vector<Frame> m_frames = std::vector<Frame>(kFrames);
    double m_halfRefreshMs = 0.0;
    std::vector<double> m_periods;
    double m_centrePeriod = 0.0;
    DxgiTogetherInfo m_together, m_finishedTogether;
    LONGLONG m_periodStart = 0, m_lastFinish = 0;
};
