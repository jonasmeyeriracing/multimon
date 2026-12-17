// D3D12 device, swapchain and frame pacing implementation.
#include "gpu.h"

#ifdef _DEBUG
#include <dxgidebug.h>
#endif

#pragma comment(lib, "d3d12")
#pragma comment(lib, "dxgi")
#pragma comment(lib, "dxguid")

Gpu::~Gpu()
{
    WaitForIdle();
    ReleaseSwapChain();
    if (m_fenceEvent)
        CloseHandle(m_fenceEvent);
}

void Gpu::Init(HWND hwnd, const LUID* preferredAdapter, const SwapChainConfig& config)
{
    m_hwnd = hwnd;
    m_config = config;
    CreateDevice(preferredAdapter);

    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    Check(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_queue)), "CreateCommandQueue");

    for (ComPtr<ID3D12CommandAllocator>& allocator : m_allocators)
        Check(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "CreateCommandAllocator");
    Check(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[0].Get(), nullptr, IID_PPV_ARGS(&m_cmd)), "CreateCommandList");
    Check(m_cmd->Close(), "Close command list");

    Check(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "CreateFence");
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent)
        throw HrError{ LastErrorHr(), "CreateEvent" };

    D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heapDesc.NumDescriptors = kMaxBackBuffers;
    Check(m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_rtvHeap)), "CreateDescriptorHeap (RTV)");
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heapDesc.NumDescriptors = 1;
    Check(m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_dsvHeap)), "CreateDescriptorHeap (DSV)");
    m_rtvSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    CreateSwapChain();
}

void Gpu::CreateDevice(const LUID* preferredAdapter)
{
    UINT factoryFlags = 0;
#ifdef _DEBUG
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
    {
        debug->EnableDebugLayer();
        factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
    }
#endif
    Check(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)), "CreateDXGIFactory2");

    ComPtr<IDXGIAdapter1> adapter;
    if (preferredAdapter)
        m_factory->EnumAdapterByLuid(*preferredAdapter, IID_PPV_ARGS(&adapter));
    if (!adapter || FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device))))
    {
        Check(m_factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)), "EnumAdapterByGpuPreference");
        Check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m_device)), "D3D12CreateDevice");
    }

    DXGI_ADAPTER_DESC1 desc = {};
    Check(adapter->GetDesc1(&desc), "GetDesc1");
    m_adapterLuid = desc.AdapterLuid;
    m_adapterName = ToUtf8(desc.Description);

    BOOL tearing = FALSE;
    if (SUCCEEDED(m_factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))))
        m_tearingSupported = tearing == TRUE;
}

void Gpu::CreateSwapChain()
{
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = m_config.width;
    desc.Height = m_config.height;
    desc.Format = kBackBufferFormat;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = m_config.bufferCount;
    desc.Scaling = DXGI_SCALING_NONE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (m_tearingSupported)
        desc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    ComPtr<IDXGISwapChain1> swapChain;
    Check(m_factory->CreateSwapChainForHwnd(m_queue.Get(), m_hwnd, &desc, nullptr, nullptr, &swapChain), "CreateSwapChainForHwnd");
    Check(swapChain.As(&m_swapChain), "IDXGISwapChain3");
    Check(m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES), "MakeWindowAssociation");
    Check(m_swapChain->SetMaximumFrameLatency(m_config.maxFrameLatency), "SetMaximumFrameLatency");
    m_latencyWaitable = m_swapChain->GetFrameLatencyWaitableObject();

    for (UINT i = 0; i < m_config.bufferCount; ++i)
    {
        Check(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])), "GetBuffer");
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += SIZE_T(i) * m_rtvSize;
        m_device->CreateRenderTargetView(m_backBuffers[i].Get(), nullptr, rtv);
    }

    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC depthDesc = {};
    depthDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    depthDesc.Width = m_config.width;
    depthDesc.Height = m_config.height;
    depthDesc.DepthOrArraySize = 1;
    depthDesc.MipLevels = 1;
    depthDesc.Format = kDepthFormat;
    depthDesc.SampleDesc.Count = 1;
    depthDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear = {};
    clear.Format = kDepthFormat;
    clear.DepthStencil.Depth = 1.0f;
    Check(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &depthDesc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear, IID_PPV_ARGS(&m_depth)), "Create depth buffer");
    m_device->CreateDepthStencilView(m_depth.Get(), nullptr, m_dsvHeap->GetCPUDescriptorHandleForHeapStart());
}

void Gpu::ReleaseSwapChain()
{
    for (ComPtr<ID3D12Resource>& buffer : m_backBuffers)
        buffer.Reset();
    m_depth.Reset();
    if (m_latencyWaitable)
        CloseHandle(m_latencyWaitable);
    m_latencyWaitable = nullptr;
    m_swapChain.Reset();
    for (PresentRecord& present : m_presents)
        present = {};
}

void Gpu::Configure(const SwapChainConfig& config)
{
    if (config == m_config)
        return;
    // Recreating also resets the latency semaphore, which ResizeBuffers does not promise.
    WaitForIdle();
    ReleaseSwapChain();
    m_config = config;
    CreateSwapChain();
}

void Gpu::WaitForFrameLatency()
{
    // Time out so that an occluded window cannot stall the message loop.
    WaitForSingleObjectEx(m_latencyWaitable, 200, FALSE);
}

FrameTargets Gpu::BeginFrame()
{
    m_slot = (m_slot + 1) % kFrameSlots;
    WaitForFence(m_slotFence[m_slot]);
    Check(m_allocators[m_slot]->Reset(), "Reset command allocator");
    Check(m_cmd->Reset(m_allocators[m_slot].Get(), nullptr), "Reset command list");

    const UINT index = m_swapChain->GetCurrentBackBufferIndex();
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Transition.pResource = m_backBuffers[index].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    m_cmd->ResourceBarrier(1, &barrier);

    FrameTargets targets;
    targets.cmd = m_cmd.Get();
    targets.rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    targets.rtv.ptr += SIZE_T(index) * m_rtvSize;
    targets.dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    targets.slot = m_slot;
    m_cmd->OMSetRenderTargets(1, &targets.rtv, FALSE, &targets.dsv);
    return targets;
}

void Gpu::EndFrame(UINT syncInterval, bool allowTearing, uint64_t frameNumber)
{
    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Transition.pResource = m_backBuffers[m_swapChain->GetCurrentBackBufferIndex()].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    m_cmd->ResourceBarrier(1, &barrier);
    Check(m_cmd->Close(), "Close command list");

    ID3D12CommandList* lists[] = { m_cmd.Get() };
    m_queue->ExecuteCommandLists(1, lists);

    const bool tear = allowTearing && m_tearingSupported && syncInterval == 0;
    LARGE_INTEGER presentTime;
    QueryPerformanceCounter(&presentTime);
    const HRESULT hr = m_swapChain->Present(syncInterval, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
    Check(hr, "Present");
    m_occluded = hr == DXGI_STATUS_OCCLUDED;

    UINT presentCount = 0;
    if (SUCCEEDED(m_swapChain->GetLastPresentCount(&presentCount)))
    {
        m_lastPresent = { presentCount, frameNumber, presentTime.QuadPart };
        m_presents[presentCount % kPresentRecords] = m_lastPresent;
    }

    Check(m_queue->Signal(m_fence.Get(), ++m_fenceValue), "Signal fence");
    m_slotFence[m_slot] = m_fenceValue;
}

bool Gpu::IsVisibleAgain()
{
    const HRESULT hr = m_swapChain->Present(0, DXGI_PRESENT_TEST);
    Check(hr, "Present (test)");
    m_occluded = hr == DXGI_STATUS_OCCLUDED;
    return !m_occluded;
}

const PresentRecord* Gpu::FindPresent(UINT presentCount) const
{
    const PresentRecord& present = m_presents[presentCount % kPresentRecords];
    return present.qpc && present.presentCount == presentCount ? &present : nullptr;
}

void Gpu::WaitForFence(UINT64 value)
{
    if (m_fence->GetCompletedValue() >= value)
        return;
    if (SUCCEEDED(m_fence->SetEventOnCompletion(value, m_fenceEvent)))
        WaitForSingleObject(m_fenceEvent, INFINITE);
}

void Gpu::WaitForIdle()
{
    if (!m_fence)
        return;
    // A removed device fails here; there is nothing left to wait for then.
    if (SUCCEEDED(m_queue->Signal(m_fence.Get(), ++m_fenceValue)))
        WaitForFence(m_fenceValue);
}

void ReportLiveObjects()
{
#ifdef _DEBUG
    ComPtr<IDXGIDebug1> debug;
    if (SUCCEEDED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&debug))))
        debug->ReportLiveObjects(DXGI_DEBUG_ALL, DXGI_DEBUG_RLO_FLAGS(DXGI_DEBUG_RLO_SUMMARY | DXGI_DEBUG_RLO_IGNORE_INTERNAL));
#endif
}
