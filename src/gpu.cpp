// D3D12 device, swapchains and frame pacing implementation.
#include "gpu.h"

#include <math.h>
#include <presentation.h>

#ifdef _DEBUG
#include <dxgidebug.h>
#endif

#pragma comment(lib, "d3d12")
#pragma comment(lib, "dcomp")
#pragma comment(lib, "dxgi")
#pragma comment(lib, "dxguid")

Gpu::~Gpu()
{
    ReleaseWindow();
    if (m_fenceEvent)
        CloseHandle(m_fenceEvent);
}

void Gpu::Init(HWND hwnd, const LUID* preferredAdapter, const SwapChainConfig& config)
{
    CreateDevice(preferredAdapter);
    ProbeCompositionSwapChains();

    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    Check(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_queue)), "CreateCommandQueue");
    CreateTimestamps();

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
    heapDesc.NumDescriptors = kMaxSwapChains * kMaxBackBuffers;
    Check(m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_rtvHeap)), "CreateDescriptorHeap (RTV)");
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    heapDesc.NumDescriptors = kMaxSwapChains;
    Check(m_device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_dsvHeap)), "CreateDescriptorHeap (DSV)");
    m_rtvSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    m_dsvSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

    AttachWindow(hwnd, config);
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

void Gpu::CreateTimestamps()
{
    // Optional: without them the GPU's finishing times are simply unknown.
    if (FAILED(m_queue->GetTimestampFrequency(&m_timestampFrequency)) || !m_timestampFrequency)
        return;
    D3D12_QUERY_HEAP_DESC heapDesc = {};
    heapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    heapDesc.Count = kFrameSlots;
    Check(m_device->CreateQueryHeap(&heapDesc, IID_PPV_ARGS(&m_timestampHeap)), "CreateQueryHeap");

    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = kFrameSlots * sizeof(UINT64);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Check(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_timestampReadback)), "Create timestamp readback buffer");
}

void Gpu::ProbeCompositionSwapChains()
{
    const HMODULE module = LoadLibraryExW(L"dcomp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto create = module ? reinterpret_cast<decltype(&CreatePresentationFactory)>(GetProcAddress(module, "CreatePresentationFactory")) : nullptr;
    if (!create)
    {
        m_compositionSupport.factoryResult = LastErrorHr();
        return;
    }
    ComPtr<IPresentationFactory> factory;
    m_compositionSupport.factoryResult = create(m_device.Get(), IID_PPV_ARGS(&factory));
    if (FAILED(m_compositionSupport.factoryResult) || !factory)
        return;
    m_compositionSupport.supported = factory->IsPresentationSupported();
    m_compositionSupport.independentFlip = factory->IsPresentationSupportedWithIndependentFlip();
}

void Gpu::CreateSwapChains()
{
    ++m_swapChainSet;
    for (UINT i = 0; i < m_config.areas.size(); ++i)
        CreateSwapChain(i);
    if (m_config.composition)
        CreateCompositionTree();
}

void Gpu::CreateSwapChain(UINT index)
{
    SwapChain& target = m_swapChains[index];
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = m_config.areas[index].width;
    desc.Height = m_config.areas[index].height;
    desc.Format = kBackBufferFormat;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = m_config.bufferCount;
    desc.Scaling = m_config.composition ? DXGI_SCALING_STRETCH : DXGI_SCALING_NONE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    if (m_tearingSupported)
        desc.Flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    ComPtr<IDXGISwapChain1> swapChain;
    if (m_config.composition)
    {
        Check(m_factory->CreateSwapChainForComposition(m_queue.Get(), &desc, nullptr, &swapChain), "CreateSwapChainForComposition");
    }
    else
    {
        Check(m_factory->CreateSwapChainForHwnd(m_queue.Get(), m_hwnd, &desc, nullptr, nullptr, &swapChain), "CreateSwapChainForHwnd");
        Check(m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES), "MakeWindowAssociation");
    }
    Check(swapChain.As(&target.swapChain), "IDXGISwapChain3");
    Check(target.swapChain->SetMaximumFrameLatency(m_config.maxFrameLatency), "SetMaximumFrameLatency");
    target.latencyWaitable = target.swapChain->GetFrameLatencyWaitableObject();

    for (UINT i = 0; i < m_config.bufferCount; ++i)
    {
        Check(target.swapChain->GetBuffer(i, IID_PPV_ARGS(&target.backBuffers[i])), "GetBuffer");
        m_device->CreateRenderTargetView(target.backBuffers[i].Get(), nullptr, Rtv(index, i));
    }

    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC depthDesc = {};
    depthDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    depthDesc.Width = desc.Width;
    depthDesc.Height = desc.Height;
    depthDesc.DepthOrArraySize = 1;
    depthDesc.MipLevels = 1;
    depthDesc.Format = kDepthFormat;
    depthDesc.SampleDesc.Count = 1;
    depthDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear = {};
    clear.Format = kDepthFormat;
    clear.DepthStencil.Depth = 1.0f;
    Check(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &depthDesc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear, IID_PPV_ARGS(&target.depth)), "Create depth buffer");
    m_device->CreateDepthStencilView(target.depth.Get(), nullptr, Dsv(index));
}

void Gpu::CreateCompositionTree()
{
    // A window can have only one composition target, so this one is kept until the window goes.
    if (!m_compositionRoot)
    {
        Check(DCompositionCreateDevice2(nullptr, IID_PPV_ARGS(&m_composition)), "DCompositionCreateDevice2");
        Check(m_composition->CreateTargetForHwnd(m_hwnd, TRUE, &m_compositionTarget), "CreateTargetForHwnd");
        Check(m_composition->CreateVisual(&m_compositionRoot), "CreateVisual");
        Check(m_compositionTarget->SetRoot(m_compositionRoot.Get()), "SetRoot");
    }
    for (size_t i = 0; i < m_config.areas.size(); ++i)
    {
        ComPtr<IDCompositionVisual2> visual;
        Check(m_composition->CreateVisual(&visual), "CreateVisual");
        Check(visual->SetOffsetX(float(m_config.areas[i].x)), "SetOffsetX");
        Check(visual->SetOffsetY(float(m_config.areas[i].y)), "SetOffsetY");
        Check(visual->SetContent(m_swapChains[i].swapChain.Get()), "SetContent");
        Check(m_compositionRoot->AddVisual(visual.Get(), TRUE, nullptr), "AddVisual");
    }
    Check(m_composition->Commit(), "DirectComposition Commit");
}

void Gpu::ReleaseSwapChains()
{
    if (m_compositionRoot)
        m_compositionRoot->RemoveAllVisuals();
    for (SwapChain& target : m_swapChains)
    {
        for (ComPtr<ID3D12Resource>& buffer : target.backBuffers)
            buffer.Reset();
        target.depth.Reset();
        if (target.latencyWaitable)
            CloseHandle(target.latencyWaitable);
        target.latencyWaitable = nullptr;
        target.swapChain.Reset();
    }
    for (auto& records : m_presents)
        for (FramePresents& presents : records)
            presents = {};
    m_occluded = false;
}

void Gpu::ReleaseWindow()
{
    WaitForIdle();
    ReleaseSwapChains();
    m_compositionRoot.Reset();
    m_compositionTarget.Reset();
    m_composition.Reset();
}

void Gpu::AttachWindow(HWND hwnd, const SwapChainConfig& config)
{
    m_hwnd = hwnd;
    m_config = config;
    CreateSwapChains();
}

void Gpu::Configure(const SwapChainConfig& config)
{
    if (config == m_config)
        return;
    // Recreating also resets the latency semaphore, which ResizeBuffers does not promise.
    WaitForIdle();
    ReleaseSwapChains();
    m_config = config;
    CreateSwapChains();
}

void Gpu::WaitForFrameLatency()
{
    // Time out so that an occluded window cannot stall the message loop.
    HANDLE waitables[kMaxSwapChains];
    const DWORD count = DWORD(m_config.areas.size());
    for (DWORD i = 0; i < count; ++i)
        waitables[i] = m_swapChains[i].latencyWaitable;
    if (WaitForMultipleObjects(count, waitables, TRUE, 200) != WAIT_TIMEOUT)
        return;
    // A wait-all that times out takes nothing, so take from the ready swapchains before they present again.
    for (DWORD i = 0; i < count; ++i)
        WaitForSingleObject(waitables[i], 0);
}

FrameTargets Gpu::BeginFrame()
{
    m_slot = (m_slot + 1) % kFrameSlots;
    WaitForFence(m_slotFence[m_slot]);
    ReadGpuTime(m_slot);
    Check(m_allocators[m_slot]->Reset(), "Reset command allocator");
    Check(m_cmd->Reset(m_allocators[m_slot].Get(), nullptr), "Reset command list");

    TransitionBackBuffers(D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);

    FrameTargets frame;
    frame.cmd = m_cmd.Get();
    frame.slot = m_slot;
    for (UINT i = 0; i < m_config.areas.size(); ++i)
    {
        const SwapChainArea& area = m_config.areas[i];
        const RECT rect = { area.x, area.y, area.x + LONG(area.width), area.y + LONG(area.height) };
        frame.targets.push_back({ rect, Rtv(i, m_swapChains[i].swapChain->GetCurrentBackBufferIndex()), Dsv(i) });
    }
    return frame;
}

void Gpu::TransitionBackBuffers(D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barriers[kMaxSwapChains] = {};
    const UINT count = UINT(m_config.areas.size());
    for (UINT i = 0; i < count; ++i)
    {
        const SwapChain& target = m_swapChains[i];
        barriers[i].Transition.pResource = target.backBuffers[target.swapChain->GetCurrentBackBufferIndex()].Get();
        barriers[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barriers[i].Transition.StateBefore = before;
        barriers[i].Transition.StateAfter = after;
    }
    m_cmd->ResourceBarrier(count, barriers);
}

D3D12_CPU_DESCRIPTOR_HANDLE Gpu::Rtv(UINT swapChain, UINT buffer) const
{
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += SIZE_T(swapChain * kMaxBackBuffers + buffer) * m_rtvSize;
    return rtv;
}

D3D12_CPU_DESCRIPTOR_HANDLE Gpu::Dsv(UINT swapChain) const
{
    D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
    dsv.ptr += SIZE_T(swapChain) * m_dsvSize;
    return dsv;
}

void Gpu::Submit()
{
    TransitionBackBuffers(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    // After the barrier, so that the timestamp follows the last write to the back buffers.
    if (m_timestampHeap)
    {
        m_cmd->EndQuery(m_timestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, m_slot);
        m_cmd->ResolveQueryData(m_timestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, m_slot, 1, m_timestampReadback.Get(), m_slot * sizeof(UINT64));
    }
    Check(m_cmd->Close(), "Close command list");

    ID3D12CommandList* lists[] = { m_cmd.Get() };
    m_slotTimes[m_slot] = { 0, QpcNow() };
    m_queue->ExecuteCommandLists(1, lists);
}

void Gpu::Present(UINT syncInterval, bool allowTearing, uint64_t frameNumber)
{
    const bool tear = allowTearing && m_tearingSupported && syncInterval == 0;
    const UINT count = UINT(m_config.areas.size());
    FramePresents frame = { frameNumber, m_swapChainSet, count, syncInterval };
    HRESULT results[kMaxSwapChains];
    // Keep slow work out of this loop, so that the presents stay close together.
    for (UINT i = 0; i < count; ++i)
    {
        frame.presents[i].start = QpcNow();
        results[i] = m_swapChains[i].swapChain->Present(syncInterval, tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
        frame.presents[i].end = QpcNow();
    }

    m_occluded = true;
    for (UINT i = 0; i < count; ++i)
    {
        Check(results[i], "Present");
        m_occluded &= results[i] == DXGI_STATUS_OCCLUDED;
        UINT presentCount = 0;
        if (SUCCEEDED(m_swapChains[i].swapChain->GetLastPresentCount(&presentCount)))
            frame.presents[i].presentCount = presentCount;
    }
    m_lastPresents = frame;
    for (UINT i = 0; i < count; ++i)
        m_presents[i][frame.presents[i].presentCount % kPresentRecords] = frame;

    Check(m_queue->Signal(m_fence.Get(), ++m_fenceValue), "Signal fence");
    m_slotFence[m_slot] = m_fenceValue;
    m_slotTimes[m_slot].frameNumber = frameNumber;
    m_slotTimed[m_slot] = m_timestampHeap != nullptr;
    ReadFinishedGpuTimes();
}

bool Gpu::IsVisibleAgain()
{
    m_occluded = true;
    for (size_t i = 0; i < m_config.areas.size(); ++i)
    {
        const HRESULT hr = m_swapChains[i].swapChain->Present(0, DXGI_PRESENT_TEST);
        Check(hr, "Present (test)");
        m_occluded &= hr == DXGI_STATUS_OCCLUDED;
    }
    return !m_occluded;
}

const FramePresents* Gpu::FindPresents(UINT swapChain, UINT presentCount) const
{
    if (swapChain >= kMaxSwapChains || !presentCount)
        return nullptr;
    const FramePresents& frame = m_presents[swapChain][presentCount % kPresentRecords];
    return swapChain < frame.count && frame.presents[swapChain].presentCount == presentCount ? &frame : nullptr;
}

const GpuFrameTime* Gpu::FindGpuTime(uint64_t frameNumber) const
{
    const GpuFrameTime& time = m_gpuTimes[frameNumber % kPresentRecords];
    return time.frameNumber == frameNumber && time.done ? &time : nullptr;
}

void Gpu::ReadGpuTime(UINT slot)
{
    if (!m_slotTimed[slot] || m_fence->GetCompletedValue() < m_slotFence[slot])
        return;
    m_slotTimed[slot] = false;

    // Recalibrated once a second, in case the two clocks drift apart.
    const LONGLONG now = QpcNow();
    if (!m_calibratedAt || now - m_calibratedAt >= QpcFrequency())
    {
        if (FAILED(m_queue->GetClockCalibration(&m_calibrationGpu, &m_calibrationQpc)))
            return;
        m_calibratedAt = now;
    }

    const D3D12_RANGE read = { slot * sizeof(UINT64), (slot + 1) * sizeof(UINT64) };
    void* data = nullptr;
    if (FAILED(m_timestampReadback->Map(0, &read, &data)))
        return;
    const UINT64 timestamp = static_cast<const UINT64*>(data)[slot];
    const D3D12_RANGE written = {};
    m_timestampReadback->Unmap(0, &written);

    GpuFrameTime time = m_slotTimes[slot];
    const double ticks = double(INT64(timestamp - m_calibrationGpu)) * double(QpcFrequency()) / double(m_timestampFrequency);
    time.done = LONGLONG(m_calibrationQpc) + llround(ticks);
    m_gpuTimes[time.frameNumber % kPresentRecords] = time;
}

void Gpu::ReadFinishedGpuTimes()
{
    for (UINT slot = 0; slot < kFrameSlots; ++slot)
        ReadGpuTime(slot);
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
