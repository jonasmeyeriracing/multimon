// Fills three monitors with one window and one or three swapchains, like iRacing's triple-screen mode.
#include "dxgi_readout.h"
#include "frame_limiter.h"
#include "gpu.h"
#include "monitors.h"
#include "present_tracker.h"
#include "scene.h"
#include "settings.h"
#include "ui.h"
#include "vsync_clock.h"

#include <algorithm>
#include <math.h>
#include <shobjidl_core.h>
#include <stdio.h>

#include "imgui.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

namespace
{
    Settings g_settings;
    bool g_running = true;
    bool g_displayChanged = false;

    void OnKeyDown(WPARAM key)
    {
        if (ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput)
            return;
        if (key == VK_ESCAPE)
            g_running = false;
        else if (key == VK_F1)
            g_settings.showUi = !g_settings.showUi;
        else if (key == 'L')
            g_settings.showSyncLine = !g_settings.showSyncLine;
        else if (key == 'M')
            g_settings.presentMode = g_settings.presentMode == PresentMode::OneSwapChain ? PresentMode::ThreeSwapChains : PresentMode::OneSwapChain;
    }

    LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, message, wParam, lParam))
            return 1;

        switch (message)
        {
        case WM_KEYDOWN:
            // Bit 30 is set for key repeats.
            if (!(lParam & (1 << 30)))
                OnKeyDown(wParam);
            return 0;
        case WM_DISPLAYCHANGE:
            g_displayChanged = true;
            return 0;
        case WM_DPICHANGED:
            return 0;
        case WM_CLOSE:
            g_running = false;
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    void RegisterWindowClass()
    {
        WNDCLASSEXW windowClass = {};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = WindowProc;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        windowClass.lpszClassName = L"multimon";
        if (!RegisterClassExW(&windowClass))
            throw HrError{ LastErrorHr(), "RegisterClassEx" };
    }

    HWND CreateSpanningWindow(const RECT& rect)
    {
        // DirectComposition fills the whole window, so it needs no bitmap of its own.
        const DWORD exStyle = g_settings.presentMode == PresentMode::ThreeSwapChains ? WS_EX_NOREDIRECTIONBITMAP : 0;
        HWND hwnd = CreateWindowExW(exStyle, L"multimon", L"multimon", WS_POPUP | WS_MINIMIZEBOX,
            rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!hwnd)
            throw HrError{ LastErrorHr(), "CreateWindowEx" };
        return hwnd;
    }

    // Tells the taskbar whether our window is fullscreen; needs COM on this thread.
    class TaskbarMark
    {
    public:
        // Cheap to call every frame.
        HRESULT Update(HWND hwnd, bool fullscreen)
        {
            if (hwnd == m_hwnd && fullscreen == m_fullscreen)
                return m_result;
            // A new window starts without the mark.
            if (hwnd != m_hwnd)
                m_marked = false;
            m_hwnd = hwnd;
            m_fullscreen = fullscreen;
            m_result = fullscreen != m_marked ? Mark() : S_OK;
            if (SUCCEEDED(m_result))
                m_marked = fullscreen;
            return m_result;
        }

    private:
        HRESULT Mark()
        {
            if (!m_taskbar)
            {
                ComPtr<ITaskbarList2> taskbar;
                HRESULT hr = CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&taskbar));
                if (SUCCEEDED(hr))
                    hr = taskbar->HrInit();
                if (FAILED(hr))
                    return hr;
                m_taskbar = taskbar;
            }
            return m_taskbar->MarkFullscreenWindow(m_hwnd, m_fullscreen);
        }

        ComPtr<ITaskbarList2> m_taskbar;
        HWND m_hwnd = nullptr;
        bool m_fullscreen = false, m_marked = false;
        HRESULT m_result = S_OK;
    };

    // Returns the adapter that owns the most chosen monitors, or null if unknown.
    const LUID* FindBestAdapter(const MonitorLayout& layout)
    {
        const LUID* best = nullptr;
        int bestCount = 0;
        for (const MonitorInfo& candidate : layout.monitors)
        {
            int count = 0;
            for (const MonitorInfo& monitor : layout.monitors)
                count += candidate.hasAdapter && monitor.hasAdapter && SameLuid(monitor.adapterLuid, candidate.adapterLuid);
            if (count > bestCount)
            {
                bestCount = count;
                best = &candidate.adapterLuid;
            }
        }
        return best;
    }

    SwapChainConfig MakeSwapChainConfig(const MonitorLayout& layout)
    {
        SwapChainConfig config;
        config.composition = g_settings.presentMode == PresentMode::ThreeSwapChains;
        if (config.composition)
        {
            for (const RECT& view : layout.viewRects)
                config.areas.push_back({ view.left, view.top, UINT(view.right - view.left), UINT(view.bottom - view.top) });
        }
        else
        {
            const RECT& window = layout.windowRect;
            config.areas.push_back({ 0, 0, UINT(window.right - window.left), UINT(window.bottom - window.top) });
        }
        config.bufferCount = UINT(g_settings.bufferCount);
        config.maxFrameLatency = UINT(g_settings.maxFrameLatency);
        return config;
    }

    // The window style depends on the mode and is fixed at creation, so a mode switch needs a new window.
    void ReplaceWindow(HWND& hwnd, const MonitorLayout& layout, Gpu& gpu, Ui& ui)
    {
        gpu.ReleaseWindow();
        const HWND old = hwnd;
        hwnd = CreateSpanningWindow(layout.windowRect);
        ui.SetWindow(hwnd);
        // Taking over the old window's place and focus before it goes keeps other windows from getting them.
        SetWindowPos(hwnd, old, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (GetForegroundWindow() == old)
            SetForegroundWindow(hwnd);
        DestroyWindow(old);
        gpu.AttachWindow(hwnd, MakeSwapChainConfig(layout));
    }

    // Seconds since the previous call, from QPC.
    double Tick(LARGE_INTEGER& last)
    {
        LARGE_INTEGER now, frequency;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&frequency);
        const double seconds = double(now.QuadPart - last.QuadPart) / double(frequency.QuadPart);
        last = now;
        return seconds;
    }

    // Bounces the bar between the top and bottom edges, for any distance per frame.
    LONG SyncLineTop(double travelled, int windowHeight, int thickness)
    {
        const double range = std::max(1, windowHeight - thickness);
        const double phase = fmod(travelled, 2.0 * range);
        return LONG(lround(phase < range ? phase : 2.0 * range - phase));
    }

    RECT SyncLineBar(const MonitorLayout& layout, double travelled)
    {
        const LONG width = layout.windowRect.right - layout.windowRect.left;
        const LONG height = layout.windowRect.bottom - layout.windowRect.top;
        const LONG thickness = std::min<LONG>(g_settings.lineThickness, height);
        const LONG top = SyncLineTop(travelled, height, thickness);
        return { 0, top, width, top + thickness };
    }

    // Cuts a window rectangle to the target and moves it there; false if nothing is left.
    bool ToTarget(const RECT& rect, const RenderTarget& target, RECT& result)
    {
        if (!IntersectRect(&result, &rect, &target.rect))
            return false;
        OffsetRect(&result, -target.rect.left, -target.rect.top);
        return true;
    }

    void DrawSyncLine(ID3D12GraphicsCommandList* cmd, const RenderTarget& target, const RECT& bar)
    {
        const float colour[4] = { g_settings.lineColour[0], g_settings.lineColour[1], g_settings.lineColour[2], 1.0f };
        RECT rect;
        if (ToTarget(bar, target, rect))
            cmd->ClearRenderTargetView(target.rtv, colour, 1, &rect);
    }

    void DrawViews(ID3D12GraphicsCommandList* cmd, const RenderTarget& target, const Scene& scene, const MonitorLayout& layout)
    {
        // Matches the fog colour in common.hlsli after gamma.
        const float sky[4] = { 0.351f, 0.409f, 0.502f, 1.0f };
        cmd->ClearDepthStencilView(target.dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        for (int i = 0; i < 3; ++i)
        {
            RECT view;
            if (!ToTarget(layout.viewRects[i], target, view))
                continue;
            cmd->ClearRenderTargetView(target.rtv, sky, 1, &view);
            scene.DrawView(cmd, view, float(i - 1) * g_settings.sideYawDegrees, g_settings.horizontalFovDegrees);
        }
    }

    void MainLoop(HWND& hwnd, MonitorLayout& layout, Gpu& gpu, Scene& scene, Ui& ui, PresentTracker& tracker)
    {
        LARGE_INTEGER frameClock = {};
        Tick(frameClock);
        double animationTime = 0.0, lineTravel = 0.0;
        double fpsTime = 0.0, cpuTime = 0.0;
        int fpsFrames = 0, heldFrames = 0;
        uint64_t frameNumber = 0;
        PresentMode presentMode = g_settings.presentMode;
        FrameTimings timings;
        FeatureStatus features;
        FrameLimiter limiter;
        TaskbarMark taskbarMark;
        VsyncClock vsyncClock;
        vsyncClock.SetLayout(layout);
        DxgiReadout dxgiReadout;
        dxgiReadout.SetLayout(layout);

        while (g_running)
        {
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }

            if (IsIconic(hwnd))
            {
                WaitMessage();
                continue;
            }
            if (gpu.Occluded() && !gpu.IsVisibleAgain())
            {
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
                continue;
            }

            if (g_displayChanged)
            {
                g_displayChanged = false;
                const std::vector<MonitorInfo> monitors = EnumerateMonitors();
                if (!monitors.empty())
                {
                    layout = ChooseLayout(monitors);
                    const RECT& rect = layout.windowRect;
                    SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, SWP_NOZORDER | SWP_NOACTIVATE);
                    ui.SetLayout(layout);
                    tracker.SetLayout(layout);
                    vsyncClock.SetLayout(layout);
                    dxgiReadout.SetLayout(layout);
                }
            }
            if (presentMode != g_settings.presentMode)
            {
                presentMode = g_settings.presentMode;
                ReplaceWindow(hwnd, layout, gpu, ui);
            }
            features.markFullscreen = taskbarMark.Update(hwnd, g_settings.markFullscreen);
            vsyncClock.SetEnabled(g_settings.presentTiming == PresentTiming::AfterGpuClearOfVsync);
            features.vsyncsKnown = vsyncClock.Known();
            tracker.SetEnabled(g_settings.trackDisplays);
            gpu.Configure(MakeSwapChainConfig(layout));
            gpu.WaitForFrameLatency();
            if (g_settings.limitFps)
                limiter.Wait(g_settings.targetFps);

            // One time sample per frame, shared by all three views.
            const double delta = Tick(frameClock);
            LARGE_INTEGER cpuClock = frameClock;
            ++frameNumber;
            lineTravel += g_settings.lineMotion == LineMotion::FixedStep ? g_settings.lineStep : delta * g_settings.lineSpeed;
            if (!g_settings.pauseAnimation)
                animationTime += std::min(delta, 0.1) * g_settings.animationSpeed;

            ui.Build(g_settings, layout, gpu, timings, features, tracker, dxgiReadout);
            const RECT lineBar = SyncLineBar(layout, lineTravel);
            if (g_settings.showSyncLine)
                ui.AddFrameNumber(frameNumber, lineBar, g_settings.lineColour, layout);

            const FrameTargets frame = gpu.BeginFrame();
            const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            const bool drawScene = !g_settings.showSyncLine || !g_settings.blackBackground;
            if (drawScene)
                scene.Update(animationTime, g_settings.sphereCount, frame.slot);
            for (const RenderTarget& target : frame.targets)
            {
                frame.cmd->OMSetRenderTargets(1, &target.rtv, FALSE, &target.dsv);
                frame.cmd->ClearRenderTargetView(target.rtv, black, 0, nullptr);
                if (drawScene)
                    DrawViews(frame.cmd, target, scene, layout);
                if (g_settings.showSyncLine)
                    DrawSyncLine(frame.cmd, target, lineBar);
            }
            ui.Render(frame);

            cpuTime += Tick(cpuClock);
            gpu.Submit();
            if (g_settings.presentTiming != PresentTiming::RightAway)
                gpu.WaitForIdle();
            if (g_settings.presentTiming == PresentTiming::AfterGpuClearOfVsync)
            {
                if (const double until = vsyncClock.HoldUntil(g_settings.vsyncGuardMs))
                {
                    limiter.WaitUntil(until);
                    ++heldFrames;
                }
            }
            gpu.Present(UINT(g_settings.syncInterval), g_settings.allowTearing, frameNumber);
            tracker.AddPresents(gpu.LastPresents());
            dxgiReadout.Sample(gpu);
            tracker.UpdateHidden(hwnd);

            fpsTime += delta;
            ++fpsFrames;
            if (fpsTime >= 0.5)
            {
                timings.fps = fpsFrames / fpsTime;
                timings.cpuMs = cpuTime * 1000.0 / fpsFrames;
                timings.heldPerSecond = heldFrames / fpsTime;
                fpsTime = cpuTime = 0.0;
                fpsFrames = heldFrames = 0;
            }
        }
    }

    std::string DescribeError(const HrError& error, const Gpu& gpu)
    {
        const auto describe = [](HRESULT hr)
        {
            wchar_t text[512] = {};
            FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK, nullptr, DWORD(hr), 0, text, _countof(text), nullptr);
            char code[32];
            snprintf(code, sizeof(code), "0x%08X ", unsigned(hr));
            return code + ToUtf8(text);
        };

        std::string message = error.what + " failed.\n\nHRESULT " + describe(error.hr);
        const HRESULT removedReason = gpu.Device() ? gpu.Device()->GetDeviceRemovedReason() : S_OK;
        if (FAILED(removedReason))
            message += "\n\nThe GPU device was removed or reset.\nReason " + describe(removedReason);
        return message;
    }

    // Returns an error message, or an empty string after a normal exit.
    std::string Run()
    {
        HWND hwnd = nullptr;
        std::string error;
        {
            Gpu gpu;
            Scene scene;
            Ui ui;
            PresentTracker tracker;
            try
            {
                MonitorLayout layout = ChooseLayout(EnumerateMonitors());
                RegisterWindowClass();
                hwnd = CreateSpanningWindow(layout.windowRect);
                gpu.Init(hwnd, FindBestAdapter(layout), MakeSwapChainConfig(layout));
                scene.Init(gpu.Device());
                ui.Init(hwnd, gpu);
                ui.SetLayout(layout);
                tracker.SetLayout(layout);
                ShowWindow(hwnd, SW_SHOW);
                MainLoop(hwnd, layout, gpu, scene, ui, tracker);
            }
            catch (const HrError& e)
            {
                error = DescribeError(e, gpu);
            }
            gpu.WaitForIdle();
        }
        if (hwnd)
            DestroyWindow(hwnd);
        return error;
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::string error = Run();
    if (SUCCEEDED(com))
        CoUninitialize();
    ReportLiveObjects();
    if (error.empty())
        return 0;
    MessageBoxA(nullptr, error.c_str(), "multimon", MB_OK | MB_ICONERROR);
    return 1;
}
