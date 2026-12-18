// D3D12 device, one spanning swapchain or one per view, and frame pacing.
#pragma once

#include "common.h"

#include <dcomp.h>

constexpr UINT kFrameSlots = 4;
constexpr UINT kMaxBackBuffers = 4;
constexpr UINT kMaxSwapChains = 3;
constexpr UINT kPresentRecords = 256;
constexpr DXGI_FORMAT kBackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;

// The part of the window that one swapchain fills.
struct SwapChainArea
{
    LONG x = 0, y = 0;
    UINT width = 0, height = 0;

    bool operator==(const SwapChainArea&) const = default;
};

struct SwapChainConfig
{
    std::vector<SwapChainArea> areas;
    bool composition = false;
    UINT bufferCount = 3;
    UINT maxFrameLatency = 1;

    bool operator==(const SwapChainConfig&) const = default;
};

// The rectangle is the target's place in the window.
struct RenderTarget
{
    RECT rect = {};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {};
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = {};
};

struct FrameTargets
{
    ID3D12GraphicsCommandList* cmd = nullptr;
    UINT slot = 0;
    std::vector<RenderTarget> targets;
};

// One Present call, with DXGI's own count for that swapchain, or zero if unknown.
struct PresentRecord
{
    UINT presentCount = 0;
    LONGLONG start = 0, end = 0;
};

// Every Present call of one frame; the set number changes when the swapchains are recreated.
struct FramePresents
{
    uint64_t frameNumber = 0;
    UINT swapChainSet = 0;
    UINT count = 0;
    UINT syncInterval = 0;
    PresentRecord presents[kMaxSwapChains];
};

// QPC times at which a frame's command list was submitted and the GPU finished drawing it.
struct GpuFrameTime
{
    uint64_t frameNumber = 0;
    LONGLONG submitted = 0, done = 0;
};

// What the newer Composition Swapchain API reports for our device.
struct CompositionSwapChainSupport
{
    HRESULT factoryResult = E_FAIL;
    bool supported = false;
    bool independentFlip = false;
};

class Gpu
{
public:
    ~Gpu();

    void Init(HWND hwnd, const LUID* preferredAdapter, const SwapChainConfig& config);

    // Does nothing if the config already matches.
    void Configure(const SwapChainConfig& config);

    // Use these two around replacing the window.
    void ReleaseWindow();
    void AttachWindow(HWND hwnd, const SwapChainConfig& config);

    void WaitForFrameLatency();
    FrameTargets BeginFrame();
    void Submit();
    void Present(UINT syncInterval, bool allowTearing, uint64_t frameNumber);
    void WaitForIdle();

    // True once a hidden window becomes visible again.
    bool IsVisibleAgain();

    const FramePresents& LastPresents() const { return m_lastPresents; }

    // Looks up one swapchain's count; null if it is too old or from an earlier swapchain.
    const FramePresents* FindPresents(UINT swapChain, UINT presentCount) const;

    // Null until the GPU has finished the frame and its timestamp has been read.
    const GpuFrameTime* FindGpuTime(uint64_t frameNumber) const;

    ID3D12Device* Device() const { return m_device.Get(); }
    ID3D12CommandQueue* Queue() const { return m_queue.Get(); }
    UINT SwapChainCount() const { return UINT(m_config.areas.size()); }
    IDXGISwapChain3* SwapChainAt(UINT index) const { return m_swapChains[index].swapChain.Get(); }
    IDXGISwapChain3* CentreSwapChain() const { return SwapChainAt(SwapChainCount() / 2); }
    const LUID& AdapterLuid() const { return m_adapterLuid; }
    const std::string& AdapterName() const { return m_adapterName; }
    bool TearingSupported() const { return m_tearingSupported; }
    bool Occluded() const { return m_occluded; }
    const CompositionSwapChainSupport& CompositionSupport() const { return m_compositionSupport; }

private:
    struct SwapChain
    {
        ComPtr<IDXGISwapChain3> swapChain;
        HANDLE latencyWaitable = nullptr;
        ComPtr<ID3D12Resource> backBuffers[kMaxBackBuffers];
        ComPtr<ID3D12Resource> depth;
    };

    void CreateDevice(const LUID* preferredAdapter);
    void CreateTimestamps();
    void ProbeCompositionSwapChains();
    void CreateSwapChains();
    void CreateSwapChain(UINT index);
    void CreateCompositionTree();
    void ReleaseSwapChains();
    void TransitionBackBuffers(D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);
    D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT swapChain, UINT buffer) const;
    D3D12_CPU_DESCRIPTOR_HANDLE Dsv(UINT swapChain) const;
    void WaitForFence(UINT64 value);
    void ReadGpuTime(UINT slot);
    void ReadFinishedGpuTimes();

    HWND m_hwnd = nullptr;
    SwapChainConfig m_config;
    LUID m_adapterLuid = {};
    std::string m_adapterName;
    bool m_tearingSupported = false;
    bool m_occluded = false;
    CompositionSwapChainSupport m_compositionSupport;

    ComPtr<IDXGIFactory6> m_factory;
    ComPtr<ID3D12Device> m_device;
    ComPtr<ID3D12CommandQueue> m_queue;
    ComPtr<ID3D12CommandAllocator> m_allocators[kFrameSlots];
    ComPtr<ID3D12GraphicsCommandList> m_cmd;
    UINT m_slot = 0;

    ComPtr<ID3D12Fence> m_fence;
    HANDLE m_fenceEvent = nullptr;
    UINT64 m_fenceValue = 0;
    UINT64 m_slotFence[kFrameSlots] = {};

    // One end-of-frame timestamp per slot, converted to QPC with a clock calibration.
    ComPtr<ID3D12QueryHeap> m_timestampHeap;
    ComPtr<ID3D12Resource> m_timestampReadback;
    UINT64 m_timestampFrequency = 0;
    UINT64 m_calibrationGpu = 0, m_calibrationQpc = 0;
    LONGLONG m_calibratedAt = 0;
    bool m_slotTimed[kFrameSlots] = {};
    GpuFrameTime m_slotTimes[kFrameSlots];
    GpuFrameTime m_gpuTimes[kPresentRecords];

    SwapChain m_swapChains[kMaxSwapChains];
    UINT m_swapChainSet = 0;
    ComPtr<IDCompositionDesktopDevice> m_composition;
    ComPtr<IDCompositionTarget> m_compositionTarget;
    ComPtr<IDCompositionVisual2> m_compositionRoot;
    FramePresents m_presents[kMaxSwapChains][kPresentRecords];
    FramePresents m_lastPresents;
    ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
    ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
    UINT m_rtvSize = 0, m_dsvSize = 0;
};

// Prints leaked D3D/DXGI objects to the debugger; Debug builds only.
void ReportLiveObjects();
