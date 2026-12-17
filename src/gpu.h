// D3D12 device, the single spanning swapchain and frame pacing.
#pragma once

#include "common.h"

constexpr UINT kFrameSlots = 4;
constexpr UINT kMaxBackBuffers = 4;
constexpr UINT kPresentRecords = 256;
constexpr DXGI_FORMAT kBackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr DXGI_FORMAT kDepthFormat = DXGI_FORMAT_D32_FLOAT;

struct SwapChainConfig
{
    UINT width = 0;
    UINT height = 0;
    UINT bufferCount = 3;
    UINT maxFrameLatency = 1;

    bool operator==(const SwapChainConfig&) const = default;
};

struct FrameTargets
{
    ID3D12GraphicsCommandList* cmd = nullptr;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {};
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = {};
    UINT slot = 0;
};

// Links DXGI's present count to our frame number and the time Present was called.
struct PresentRecord
{
    UINT presentCount = 0;
    uint64_t frameNumber = 0;
    LONGLONG qpc = 0;
};

class Gpu
{
public:
    ~Gpu();

    void Init(HWND hwnd, const LUID* preferredAdapter, const SwapChainConfig& config);

    // Does nothing if the config already matches.
    void Configure(const SwapChainConfig& config);

    void WaitForFrameLatency();
    FrameTargets BeginFrame();
    void EndFrame(UINT syncInterval, bool allowTearing, uint64_t frameNumber);
    void WaitForIdle();

    // True once a hidden window becomes visible again.
    bool IsVisibleAgain();

    const PresentRecord& LastPresent() const { return m_lastPresent; }

    // Returns null if the present is too old or from an earlier swapchain.
    const PresentRecord* FindPresent(UINT presentCount) const;

    ID3D12Device* Device() const { return m_device.Get(); }
    ID3D12CommandQueue* Queue() const { return m_queue.Get(); }
    IDXGISwapChain3* SwapChain() const { return m_swapChain.Get(); }
    const LUID& AdapterLuid() const { return m_adapterLuid; }
    const std::string& AdapterName() const { return m_adapterName; }
    bool TearingSupported() const { return m_tearingSupported; }
    bool Occluded() const { return m_occluded; }

private:
    void CreateDevice(const LUID* preferredAdapter);
    void CreateSwapChain();
    void ReleaseSwapChain();
    void WaitForFence(UINT64 value);

    HWND m_hwnd = nullptr;
    SwapChainConfig m_config;
    LUID m_adapterLuid = {};
    std::string m_adapterName;
    bool m_tearingSupported = false;
    bool m_occluded = false;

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

    ComPtr<IDXGISwapChain3> m_swapChain;
    HANDLE m_latencyWaitable = nullptr;
    PresentRecord m_presents[kPresentRecords] = {};
    PresentRecord m_lastPresent;
    ComPtr<ID3D12Resource> m_backBuffers[kMaxBackBuffers];
    ComPtr<ID3D12Resource> m_depth;
    ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
    ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
    UINT m_rtvSize = 0;
};

// Prints leaked D3D/DXGI objects to the debugger; Debug builds only.
void ReportLiveObjects();
