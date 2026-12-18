// ImGui setup and the debug settings window.
#pragma once

#include "dxgi_readout.h"
#include "gpu.h"
#include "monitors.h"
#include "present_tracker.h"
#include "settings.h"

struct FrameTimings
{
    double fps = 0.0;
    double cpuMs = 0.0;
    double heldPerSecond = 0.0;
};

// Results of optional features that can fail without stopping the program.
struct FeatureStatus
{
    bool vsyncsKnown = false;
    HRESULT markFullscreen = S_OK;
};

class Ui
{
public:
    ~Ui();

    void Init(HWND hwnd, const Gpu& gpu);

    // Call after the window has been replaced.
    void SetWindow(HWND hwnd);

    // Moves the window to the centre view and matches that monitor's DPI.
    void SetLayout(const MonitorLayout& layout);

    void Build(Settings& settings, const MonitorLayout& layout, const Gpu& gpu, const FrameTimings& timings, const FeatureStatus& features, const PresentTracker& tracker, const DxgiReadout& dxgi);

    // Writes the number several times per view inside the bar; call between Build and Render.
    void AddFrameNumber(uint64_t number, const RECT& bar, const float barColour[3], const MonitorLayout& layout);

    // Draws the same picture into every target, each showing its own part of the window.
    void Render(const FrameTargets& frame);

private:
    void DisplaysSection(Settings& settings, const MonitorLayout& layout, const Gpu& gpu, const PresentTracker& tracker, const DxgiReadout& dxgi);
    void DxgiTable(const Gpu& gpu, const DxgiReadout& dxgi);
    void PresentSection(Settings& settings, const Gpu& gpu, const FrameTimings& timings, const FeatureStatus& features);
    void ViewsSection(Settings& settings);
    void SceneSection(Settings& settings);
    void SyncLineSection(Settings& settings, const MonitorLayout& layout, const FrameTimings& timings);
    void InfoSection(const Settings& settings, const MonitorLayout& layout, const Gpu& gpu, const FrameTimings& timings);

    bool m_initialised = false;
    bool m_placeWindow = true;
    float m_scale = 1.0f;
    ComPtr<ID3D12DescriptorHeap> m_srvHeap;
    UINT m_srvSize = 0;
    std::vector<UINT> m_freeSrvs;
};
