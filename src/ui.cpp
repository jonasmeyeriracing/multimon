// ImGui backend glue and all debug window contents.
#include "ui.h"

#include <algorithm>
#include <math.h>
#include <stdio.h>

#include "imgui.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

namespace
{
    const ImVec4 kWarningColour = { 1.0f, 0.45f, 0.25f, 1.0f };

    void Warning(const char* text)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, kWarningColour);
        ImGui::TextWrapped("WARNING: %s", text);
        ImGui::PopStyleColor();
    }

    // Black on light colours, white on dark ones.
    ImU32 ContrastingTextColour(const float colour[3])
    {
        const float luminance = 0.2126f * powf(colour[0], 2.2f) + 0.7152f * powf(colour[1], 2.2f) + 0.0722f * powf(colour[2], 2.2f);
        return luminance > 0.18f ? IM_COL32_BLACK : IM_COL32_WHITE;
    }

    const char* FlipModeName(FlipMode mode)
    {
        switch (mode)
        {
        case FlipMode::Hidden: return "No data (hidden)";
        case FlipMode::Changing: return "Changing";
        case FlipMode::ComposedFlip: return "Composed: Flip";
        case FlipMode::IndependentFlip: return "Independent Flip";
        case FlipMode::HardwareIndependentFlip: return "Hardware: Independent Flip";
        case FlipMode::HardwareComposedIndependentFlip: return "Hardware Composed: Independent Flip";
        default: return "No data";
        }
    }

    // DXGI's own names; D3D12 swapchains never reported one on the test PC, so they are not matched to ETW's.
    const char* DxgiModeName(DxgiMode mode)
    {
        switch (mode)
        {
        case DxgiMode::Composed: return "COMPOSED";
        case DxgiMode::Overlay: return "OVERLAY";
        case DxgiMode::None: return "NONE";
        case DxgiMode::CompositionFailure: return "COMPOSITION_FAILURE";
        case DxgiMode::Changing: return "Changing";
        default: return "No data";
        }
    }

    const char* InferredFlipName(InferredFlip mode)
    {
        switch (mode)
        {
        case InferredFlip::IndependentFlip: return "Independent flip";
        case InferredFlip::Composed: return "Composed";
        case InferredFlip::Tearing: return "Tearing, so independent flip";
        case InferredFlip::Mixed: return "Mixed";
        default: return "No data";
        }
    }

    void TrackerProblem(const TrackerStatus& status)
    {
        if (status.error == ERROR_ACCESS_DENIED)
            Warning("Windows denied access to ETW. Add your user to the \"Performance Log Users\" group in lusrmgr.msc or compmgmt.msc, then sign out and back in.");
        else if (status.error == ERROR_NO_SYSTEM_RESOURCES)
            Warning("Windows has no free ETW session. Close another tracing or monitoring tool, then turn this off and on.");
        else if (status.error != ERROR_SUCCESS)
        {
            Warning("The ETW session failed to start.");
            ImGui::Text("Error %lu", status.error);
        }
        else if (!status.running)
            Warning("The ETW session was stopped from outside, for example by a second copy of this program. Turn this off and on to restart it.");
        if (status.lostEvents || status.noDisplayEvents)
        {
            Warning(status.noDisplayEvents ? "Windows delivers no display events, so there is no data." : "ETW events were lost, so these readings may be wrong.");
            ImGui::Text("Lost: %lu", status.lostEvents);
            ImGui::TextWrapped("A likely cause is an abandoned ETW session that is full and also subscribed to DxgKrnl. \"logman query -ets\" lists the sessions; the README explains how to find it.");
        }
    }

    const char* YesNo(bool value)
    {
        return value ? "yes" : "no";
    }

    void CompositionSupport(const CompositionSwapChainSupport& support)
    {
        if (FAILED(support.factoryResult))
            ImGui::TextWrapped("Composition Swapchain API: no factory (0x%08X)", unsigned(support.factoryResult));
        else
            ImGui::TextWrapped("Composition Swapchain API: reported as supported: %s, with independent flip: %s. This does not test presenting, which returned E_NOTIMPL with D3D12 on the test PC (Windows build 26300); see the README.", YesNo(support.supported), YesNo(support.independentFlip));
    }

    void PresentStatistics(IDXGISwapChain3* swapChain)
    {
        UINT lastPresent = 0;
        swapChain->GetLastPresentCount(&lastPresent);

        DXGI_FRAME_STATISTICS stats = {};
        const HRESULT hr = swapChain->GetFrameStatistics(&stats);
        if (hr == DXGI_ERROR_FRAME_STATISTICS_DISJOINT)
        {
            ImGui::TextUnformatted("Present stats: disjoint (counters were reset)");
        }
        else if (FAILED(hr))
        {
            ImGui::Text("Present stats: not available (0x%08X)", unsigned(hr));
        }
        else
        {
            ImGui::Text("Presents: %u submitted, %u displayed, %d queued", lastPresent, stats.PresentCount, int(lastPresent - stats.PresentCount));
            ImGui::Text("Displayed at refresh %u, latest refresh %u", stats.PresentRefreshCount, stats.SyncRefreshCount);
            ImGui::Text("Latest refresh QPC: %lld", stats.SyncQPCTime.QuadPart);
        }
    }
}

Ui::~Ui()
{
    if (!m_initialised)
        return;
    ImGui_ImplDX12_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
}

void Ui::Init(HWND hwnd, const Gpu& gpu)
{
    const UINT srvCount = 64;
    D3D12_DESCRIPTOR_HEAP_DESC heapDesc = {};
    heapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heapDesc.NumDescriptors = srvCount;
    heapDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    Check(gpu.Device()->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&m_srvHeap)), "CreateDescriptorHeap (ImGui)");
    m_srvSize = gpu.Device()->GetDescriptorHandleIncrementSize(heapDesc.Type);
    for (UINT i = 0; i < srvCount; ++i)
        m_freeSrvs.push_back(srvCount - 1 - i);

    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().Fonts->AddFontDefaultVector();
    ImGui_ImplWin32_Init(hwnd);

    ImGui_ImplDX12_InitInfo info;
    info.Device = gpu.Device();
    info.CommandQueue = gpu.Queue();
    // The backend moves to its next buffers on every draw, so count one per target.
    info.NumFramesInFlight = kFrameSlots * kMaxSwapChains;
    info.RTVFormat = kBackBufferFormat;
    info.DSVFormat = kDepthFormat;
    info.UserData = this;
    info.SrvDescriptorHeap = m_srvHeap.Get();
    info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* init, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpuHandle)
    {
        Ui& ui = *static_cast<Ui*>(init->UserData);
        if (ui.m_freeSrvs.empty())
            throw HrError{ E_OUTOFMEMORY, "ImGui descriptor heap is full" };
        const UINT index = ui.m_freeSrvs.back();
        ui.m_freeSrvs.pop_back();
        cpu->ptr = ui.m_srvHeap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(index) * ui.m_srvSize;
        gpuHandle->ptr = ui.m_srvHeap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(index) * ui.m_srvSize;
    };
    info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo* init, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
    {
        Ui& ui = *static_cast<Ui*>(init->UserData);
        ui.m_freeSrvs.push_back(UINT((cpu.ptr - ui.m_srvHeap->GetCPUDescriptorHandleForHeapStart().ptr) / ui.m_srvSize));
    };
    ImGui_ImplDX12_Init(&info);
    m_initialised = true;
}

void Ui::SetWindow(HWND hwnd)
{
    ImGui_ImplWin32_Shutdown();
    ImGui_ImplWin32_Init(hwnd);
}

void Ui::SetLayout(const MonitorLayout& layout)
{
    m_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(layout.CentreMonitor().handle);
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    style.ScaleAllSizes(m_scale);
    style.FontScaleDpi = m_scale;
    ImGui::GetStyle() = style;
    m_placeWindow = true;
}

void Ui::Build(Settings& settings, const MonitorLayout& layout, const Gpu& gpu, const FrameTimings& timings, const FeatureStatus& features, const PresentTracker& tracker, const DxgiReadout& dxgi)
{
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    if (settings.showUi)
    {
        if (m_placeWindow)
        {
            const RECT& view = layout.viewRects[1];
            const float margin = 24.0f * m_scale;
            const float maxWidth = float(view.right - view.left) - 2.0f * margin;
            const float maxHeight = float(view.bottom - view.top) - 2.0f * margin;
            ImGui::SetNextWindowPos({ float(view.left) + margin, float(view.top) + margin });
            ImGui::SetNextWindowSize({ std::min(480.0f * m_scale, maxWidth), std::min(1020.0f * m_scale, maxHeight) });
            m_placeWindow = false;
        }
        if (ImGui::Begin("multimon (F1 hides, Esc exits)", nullptr, ImGuiWindowFlags_NoCollapse))
        {
            ImGui::PushItemWidth(ImGui::GetFontSize() * 15.0f);
            if (layout.splitSingleMonitor)
                Warning("Fewer than 3 side-by-side monitors found. Showing 3 views on the primary monitor instead.");
            DisplaysSection(settings, layout, gpu, tracker, dxgi);
            PresentSection(settings, gpu, timings, features);
            ViewsSection(settings);
            SceneSection(settings);
            SyncLineSection(settings, layout, timings);
            InfoSection(settings, layout, gpu, timings);
            ImGui::PopItemWidth();
        }
        ImGui::End();
    }
}

void Ui::AddFrameNumber(uint64_t number, const RECT& bar, const float barColour[3], const MonitorLayout& layout)
{
    // Zero-padded and monospaced, so the digits stay in place as they change.
    char text[24];
    snprintf(text, sizeof(text), "%06llu", number);

    ImFont* font = ImGui::GetFont();
    ImDrawList* drawList = ImGui::GetBackgroundDrawList();
    const ImU32 colour = ContrastingTextColour(barColour);
    const float barHeight = float(bar.bottom - bar.top);
    const float spacing = 1.3f;
    for (const RECT& view : layout.viewRects)
    {
        // Capping the width leaves room for at least three numbers per view on thick bars.
        const float viewWidth = float(view.right - view.left);
        const float widthPerSize = font->CalcTextSizeA(100.0f, FLT_MAX, 0.0f, text).x / 100.0f;
        const float size = floorf(std::min(barHeight * 1.2f, viewWidth / (3.0f * spacing * widthPerSize)));
        if (size < 8.0f)
            continue;

        const float width = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
        const ImFontGlyph* digit = font->GetFontBaked(size)->FindGlyph('0');
        const float y = float(bar.top) + floorf((barHeight - digit->Y0 - digit->Y1) * 0.5f);
        const int count = std::clamp(int(viewWidth / (width * spacing)), 3, 4);
        for (int i = 0; i < count; ++i)
        {
            const float centre = float(view.left) + viewWidth * (float(i) + 0.5f) / float(count);
            drawList->AddText(font, size, { centre - width * 0.5f, y }, colour, text);
        }
    }
}

void Ui::Render(const FrameTargets& frame)
{
    ImGui::Render();
    ID3D12DescriptorHeap* heaps[] = { m_srvHeap.Get() };
    frame.cmd->SetDescriptorHeaps(1, heaps);

    ImDrawData& drawData = *ImGui::GetDrawData();
    const ImVec2 displayPos = drawData.DisplayPos, displaySize = drawData.DisplaySize;
    std::vector<ImVec4> clipRects;
    for (const ImDrawList* list : drawData.CmdLists)
        for (const ImDrawCmd& command : list->CmdBuffer)
            clipRects.push_back(command.ClipRect);

    for (const RenderTarget& target : frame.targets)
    {
        const ImVec4 area = { float(target.rect.left), float(target.rect.top), float(target.rect.right), float(target.rect.bottom) };
        drawData.DisplayPos = { area.x, area.y };
        drawData.DisplaySize = { area.z - area.x, area.w - area.y };
        // The backend does not clip to the target, which would give negative scissor rectangles.
        size_t next = 0;
        for (ImDrawList* list : drawData.CmdLists)
        {
            for (ImDrawCmd& command : list->CmdBuffer)
            {
                const ImVec4& clip = clipRects[next++];
                command.ClipRect = { std::max(clip.x, area.x), std::max(clip.y, area.y), std::min(clip.z, area.z), std::min(clip.w, area.w) };
            }
        }
        frame.cmd->OMSetRenderTargets(1, &target.rtv, FALSE, &target.dsv);
        ImGui_ImplDX12_RenderDrawData(&drawData, frame.cmd);
    }

    drawData.DisplayPos = displayPos;
    drawData.DisplaySize = displaySize;
    size_t next = 0;
    for (ImDrawList* list : drawData.CmdLists)
        for (ImDrawCmd& command : list->CmdBuffer)
            command.ClipRect = clipRects[next++];
}

void Ui::DisplaysSection(Settings& settings, const MonitorLayout& layout, const Gpu& gpu, const PresentTracker& tracker, const DxgiReadout& dxgi)
{
    if (!ImGui::CollapsingHeader("Displays", ImGuiTreeNodeFlags_DefaultOpen))
        return;
    ImGui::Checkbox("Track with ETW", &settings.trackDisplays);
    ImGui::SameLine();
    ImGui::TextDisabled("(about these values)");
    ImGui::SetItemTooltip("%s",
        "Averages over one second, shown up to two seconds late.\n"
        "Latency: from calling Present() to the vertical sync that starts this frame's scanout, with the range below it.\n"
        "With three swapchains it starts at the first of the frame's three Present() calls, so that the monitors can be compared.\n"
        "With tearing there is no vertical sync to wait for, so it ends when the display switches to the new frame.\n"
        "vs centre: how much later (+) or earlier (-) the same frame reaches this monitor than the centre one.\n"
        "Frame: the frame number on each monitor at one moment.\n"
        "None of these include the panel's own response time.");

    const TrackerStatus status = tracker.Status();
    if (settings.trackDisplays)
        TrackerProblem(status);

    const size_t count = layout.monitors.size();
    if (ImGui::BeginTable("displays", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableSetupColumn("Monitor");
        ImGui::TableSetupColumn("Flip mode", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Latency (ms)");
        ImGui::TableSetupColumn("vs centre");
        ImGui::TableSetupColumn("Frame");
        ImGui::TableHeadersRow();
        const char* names[] = { "Left", "Centre", "Right" };
        for (size_t i = 0; i < count; ++i)
        {
            const DisplayPresentInfo info = i < status.displays.size() ? status.displays[i] : DisplayPresentInfo{};
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(count == _countof(names) ? names[i] : "Primary");
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s%s", FlipModeName(info.mode), info.tearing ? ", tearing" : "");
            ImGui::TableNextColumn();
            if (info.samples)
                ImGui::Text("%.2f\n%.2f - %.2f", info.averageMs, info.minMs, info.maxMs);
            ImGui::TableNextColumn();
            if (info.sharedFrames)
                ImGui::Text("%+.2f", info.offsetMs);
            ImGui::TableNextColumn();
            if (info.samples)
                ImGui::Text("%06llu", info.frameNumber);
        }
        ImGui::EndTable();
    }

    const SameRefreshInfo& same = status.sameRefresh;
    if (same.frames)
        ImGui::TextWrapped("All three within half a refresh: %.1f%% of frames, worst spread %.2f ms", 100.0 * same.together / same.frames, same.worstSpreadMs);
    else
        ImGui::TextWrapped("All three within half a refresh: no data");

    DxgiTable(gpu, dxgi);
}

void Ui::DxgiTable(const Gpu& gpu, const DxgiReadout& dxgi)
{
    ImGui::Spacing();
    ImGui::TextUnformatted("DXGI (no special rights)");
    ImGui::SameLine();
    ImGui::TextDisabled("(about these values)");
    ImGui::SetItemTooltip("%s",
        "From each swapchain's own frame statistics, read once per frame. Works without ETW.\n"
        "Averages over one second, like the ETW table.\n"
        "Mode: the presentation mode from IDXGISwapChainMedia, which D3D12 swapchains do not offer.\n"
        "Inferred: guessed from timing, not reported by Windows. A frame shown at the first vsync after the GPU finished it\n"
        "and Present() was called counts as independent flip; a refresh or more later counts as composed by DWM.\n"
        "\"extra\" is the average number of refreshes later. 90% of frames must agree, otherwise it says Mixed.\n"
        "Frames that skip vsync are tearing, which DWM never does. Max frame latency above 1 lets frames queue, which looks composed.\n"
        "With one swapchain it only sees the monitor that DXGI times, the independently flipped one on the test PC,\n"
        "so it cannot detect the composed monitors in that mode. Frames that DWM puts on an overlay plane may look like independent flip.\n"
        "Latency: from the frame's first Present() call to the vertical sync at which DXGI says it was shown.\n"
        "A frame is only timed if DXGI still reports it at that same vertical sync.\n"
        "Without vertical sync, DXGI's times are stale, so there are none.\n"
        "vs centre: how much later (+) or earlier (-) the same frame was shown by this swapchain than the centre one.\n"
        "Frame: the frame number that each swapchain showed last, at one moment.\n"
        "Sampled: the share of presented frames that were timed.\n"
        "With one swapchain, DXGI does not say which monitor it timed; on the test PC it was the one with independent flip.\n"
        "It cannot see flip modes directly, nor covered monitors.");

    const DxgiStatus status = dxgi.Status();
    const UINT count = gpu.SwapChainCount();
    bool skipsVsync = false;
    HRESULT modeResult = S_OK;
    if (ImGui::BeginTable("dxgi", 7, ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit))
    {
        ImGui::TableSetupColumn("Swapchain");
        ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Inferred", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Latency (ms)");
        ImGui::TableSetupColumn("vs centre");
        ImGui::TableSetupColumn("Frame");
        ImGui::TableSetupColumn("Sampled");
        ImGui::TableHeadersRow();
        const char* names[] = { "Left", "Centre", "Right" };
        for (UINT i = 0; i < count; ++i)
        {
            const DxgiSwapChainInfo info = i < status.swapChains.size() ? status.swapChains[i] : DxgiSwapChainInfo{};
            skipsVsync |= info.skipsVsync;
            if (info.mode == DxgiMode::Failed)
                modeResult = info.modeResult;
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(count == _countof(names) ? names[i] : "Whole window");
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", info.mode == DxgiMode::Failed ? "n/a" : DxgiModeName(info.mode));
            ImGui::TableNextColumn();
            if (info.inferred == InferredFlip::NoData || info.inferred == InferredFlip::Tearing)
                ImGui::TextWrapped("%s", InferredFlipName(info.inferred));
            else
                ImGui::TextWrapped("%s\n%.2f extra", InferredFlipName(info.inferred), info.extraRefreshes);
            ImGui::TableNextColumn();
            if (info.skipsVsync)
                ImGui::TextUnformatted("no vsync");
            else if (info.samples)
                ImGui::Text("%.2f\n%.2f - %.2f", info.averageMs, info.minMs, info.maxMs);
            ImGui::TableNextColumn();
            if (info.sharedFrames)
                ImGui::Text("%+.2f", info.offsetMs);
            ImGui::TableNextColumn();
            if (info.frameNumber)
                ImGui::Text("%06llu", info.frameNumber);
            ImGui::TableNextColumn();
            if (info.presented && !info.skipsVsync)
                ImGui::Text("%.0f%%", 100.0 * info.samples / info.presented);
        }
        ImGui::EndTable();
    }
    if (modeResult == E_NOINTERFACE)
        ImGui::TextWrapped("Mode n/a: D3D12 swapchains do not offer IDXGISwapChainMedia, so DXGI gives no presentation mode.");
    else if (FAILED(modeResult))
        ImGui::TextWrapped("Mode n/a: GetFrameStatisticsMedia failed (0x%08X).", unsigned(modeResult));
    if (skipsVsync)
        ImGui::TextWrapped("no vsync: no data, frames do not wait for vertical sync.");

    const DxgiTogetherInfo& together = status.together;
    if (count != kMaxSwapChains)
        ImGui::TextWrapped("DXGI, all three within half a refresh: needs three swapchains");
    else if (together.frames)
        ImGui::TextWrapped("DXGI, all three within half a refresh: %.1f%% of %u frames timed on all three (of %u presented), worst spread %.2f ms",
            100.0 * together.together / together.frames, together.frames, together.presented, together.worstSpreadMs);
    else
        ImGui::TextWrapped("DXGI, all three within half a refresh: no data");
}

void Ui::PresentSection(Settings& settings, const Gpu& gpu, const FrameTimings& timings, const FeatureStatus& features)
{
    if (!ImGui::CollapsingHeader("Present", ImGuiTreeNodeFlags_DefaultOpen))
        return;
    if (ImGui::RadioButton("One swapchain", settings.presentMode == PresentMode::OneSwapChain))
        settings.presentMode = PresentMode::OneSwapChain;
    ImGui::SameLine();
    if (ImGui::RadioButton("Three swapchains (M)", settings.presentMode == PresentMode::ThreeSwapChains))
        settings.presentMode = PresentMode::ThreeSwapChains;
    ImGui::Checkbox("Mark as fullscreen for the taskbar", &settings.markFullscreen);
    if (FAILED(features.markFullscreen))
    {
        Warning("Windows did not accept the fullscreen mark.");
        ImGui::Text("Error 0x%08X", unsigned(features.markFullscreen));
    }

    ImGui::SliderInt("Sync interval", &settings.syncInterval, 0, 4, "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::BeginDisabled(!gpu.TearingSupported() || settings.syncInterval != 0);
    ImGui::Checkbox("Allow tearing (interval 0 only)", &settings.allowTearing);
    ImGui::EndDisabled();
    if (!gpu.TearingSupported())
        ImGui::TextDisabled("Tearing is not supported on this system");
    ImGui::SliderInt("Buffer count", &settings.bufferCount, 2, 4, "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SliderInt("Max frame latency", &settings.maxFrameLatency, 1, 3, "%d", ImGuiSliderFlags_AlwaysClamp);

    ImGui::Checkbox("Limit FPS", &settings.limitFps);
    ImGui::BeginDisabled(!settings.limitFps);
    ImGui::SliderFloat("Target FPS", &settings.targetFps, 10.0f, 1000.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
    ImGui::EndDisabled();
    ImGui::TextWrapped("Ctrl+click to type a value. The limiter is not vsync and is not locked to any monitor, so a target near the refresh rate slowly drifts against it.");

    const char* timingNames[] = { "Right away", "After the GPU finishes", "After the GPU, clear of vsync" };
    int timing = int(settings.presentTiming);
    if (ImGui::Combo("Present timing", &timing, timingNames, _countof(timingNames)))
        settings.presentTiming = PresentTiming(timing);
    if (settings.presentTiming != PresentTiming::AfterGpuClearOfVsync)
        return;
    ImGui::SliderFloat("Vsync guard", &settings.vsyncGuardMs, 0.1f, 3.0f, "%.2f ms", ImGuiSliderFlags_AlwaysClamp);
    if (features.vsyncsKnown)
        ImGui::Text("Held: %.1f frames per second", timings.heldPerSecond);
    else
        Warning("No recent vsync times from every monitor, so no frames are held.");
    ImGui::TextWrapped("Vsyncs are predicted from a fixed refresh rate, so this does not work with G-SYNC/VRR.");
}

void Ui::ViewsSection(Settings& settings)
{
    if (!ImGui::CollapsingHeader("Views", ImGuiTreeNodeFlags_DefaultOpen))
        return;
    ImGui::SliderFloat("Horizontal FOV per view", &settings.horizontalFovDegrees, 10.0f, 120.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
    ImGui::Checkbox("Lock yaw to FOV", &settings.lockYawToFov);
    if (settings.lockYawToFov)
        settings.sideYawDegrees = settings.horizontalFovDegrees;
    ImGui::BeginDisabled(settings.lockYawToFov);
    ImGui::SliderFloat("Side yaw", &settings.sideYawDegrees, 0.0f, 120.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
    ImGui::EndDisabled();
}

void Ui::SceneSection(Settings& settings)
{
    if (!ImGui::CollapsingHeader("Scene", ImGuiTreeNodeFlags_DefaultOpen))
        return;
    ImGui::Checkbox("Pause animation", &settings.pauseAnimation);
    ImGui::SliderFloat("Animation speed", &settings.animationSpeed, 0.0f, 5.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SliderInt("Sphere count", &settings.sphereCount, 1, 1000, "%d", ImGuiSliderFlags_AlwaysClamp);
}

void Ui::SyncLineSection(Settings& settings, const MonitorLayout& layout, const FrameTimings& timings)
{
    if (!ImGui::CollapsingHeader("Sync line", ImGuiTreeNodeFlags_DefaultOpen))
        return;
    ImGui::Checkbox("Show sync line (L)", &settings.showSyncLine);
    ImGui::Checkbox("Black background", &settings.blackBackground);
    ImGui::SliderInt("Thickness", &settings.lineThickness, 2, 1000, "%d px", ImGuiSliderFlags_AlwaysClamp);
    ImGui::ColorEdit3("Colour", settings.lineColour);

    if (ImGui::RadioButton("Constant speed", settings.lineMotion == LineMotion::ConstantSpeed))
        settings.lineMotion = LineMotion::ConstantSpeed;
    ImGui::SameLine();
    if (ImGui::RadioButton("Fixed step per frame", settings.lineMotion == LineMotion::FixedStep))
        settings.lineMotion = LineMotion::FixedStep;

    const double refreshHz = layout.CentreMonitor().RefreshHz();
    if (settings.lineMotion == LineMotion::ConstantSpeed)
    {
        ImGui::SliderFloat("Speed", &settings.lineSpeed, 50.0f, 20000.0f, "%.0f px/s", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
        ImGui::Text("1 px of offset = %.3f ms", 1000.0 / settings.lineSpeed);
        if (refreshHz > 0.0)
            ImGui::Text("1 refresh (%.3f ms) = %.2f px of movement", 1000.0 / refreshHz, settings.lineSpeed / refreshHz);
        return;
    }

    ImGui::SliderInt("Step", &settings.lineStep, 1, 1000, "%d px/frame", ImGuiSliderFlags_AlwaysClamp);
    ImGui::TextWrapped("Offset / %d px = number of frames apart. Where the bar turns round, compare the frame numbers instead.", settings.lineStep);
    if (refreshHz > 0.0 && timings.fps > refreshHz * 1.1)
    {
        Warning("FPS is well above the refresh rate, so some rendered frames are never shown and the bar visibly jumps by more than one step.");
        ImGui::Text("1 refresh = about %.1f rendered frames", timings.fps / refreshHz);
    }
}

void Ui::InfoSection(const Settings& settings, const MonitorLayout& layout, const Gpu& gpu, const FrameTimings& timings)
{
    if (!ImGui::CollapsingHeader("Info", ImGuiTreeNodeFlags_DefaultOpen))
        return;

    bool sameAdapter = true, sameRefresh = true;
    for (const MonitorInfo& monitor : layout.monitors)
    {
        sameAdapter &= monitor.hasAdapter && SameLuid(monitor.adapterLuid, gpu.AdapterLuid());
        sameRefresh &= fabs(monitor.RefreshHz() - layout.monitors[0].RefreshHz()) < 0.0005;
    }
    if (!sameAdapter)
        Warning("Not every monitor is connected to the GPU that renders, so frames are copied between GPUs.");
    if (!sameRefresh)
        Warning("The monitors run at different refresh rates, so their scanout drifts apart.");

    ImGui::Text("%.1f FPS, %.3f ms CPU per frame (excluding waits)", timings.fps, timings.cpuMs);
    if (settings.presentMode == PresentMode::ThreeSwapChains)
        ImGui::TextUnformatted("Centre swapchain:");
    PresentStatistics(gpu.CentreSwapChain());
    const RECT& window = layout.windowRect;
    ImGui::Text("Window: %ld x %ld at (%ld, %ld)", window.right - window.left, window.bottom - window.top, window.left, window.top);
    ImGui::Text("Rendering on: %s", gpu.AdapterName().c_str());
    CompositionSupport(gpu.CompositionSupport());
    for (const MonitorInfo& monitor : layout.monitors)
    {
        ImGui::Separator();
        ImGui::Text("%s%s", monitor.name.c_str(), monitor.primary ? ", primary" : "");
        ImGui::Text("(%ld, %ld) to (%ld, %ld)", monitor.rect.left, monitor.rect.top, monitor.rect.right, monitor.rect.bottom);
        ImGui::Text("%.4f Hz (%u/%u)", monitor.RefreshHz(), monitor.refresh.Numerator, monitor.refresh.Denominator);
        ImGui::Text("On: %s", monitor.hasAdapter ? monitor.adapterName.c_str() : "unknown GPU");
    }
}
