// ImGui setup and the debug settings window.
#pragma once

#include "gpu.h"
#include "monitors.h"
#include "present_tracker.h"
#include "settings.h"

struct FrameTimings
{
    double fps = 0.0;
    double cpuMs = 0.0;
};

class Ui
{
public:
    ~Ui();

    void Init(HWND hwnd, const Gpu& gpu);

    // Moves the window to the centre view and matches that monitor's DPI.
    void SetLayout(const MonitorLayout& layout);

    void Build(Settings& settings, const MonitorLayout& layout, const Gpu& gpu, const FrameTimings& timings, const PresentTracker& tracker);

    // Writes the number several times per view inside the bar; call between Build and Render.
    void AddFrameNumber(uint64_t number, const RECT& bar, const float barColour[3], const MonitorLayout& layout);

    void Render(ID3D12GraphicsCommandList* cmd);

private:
    void DisplaysSection(Settings& settings, const MonitorLayout& layout, const Gpu& gpu, const PresentTracker& tracker);
    void PresentSection(Settings& settings, const Gpu& gpu);
    void ViewsSection(Settings& settings);
    void SceneSection(Settings& settings);
    void SyncLineSection(Settings& settings, const MonitorLayout& layout, const FrameTimings& timings);
    void InfoSection(const MonitorLayout& layout, const Gpu& gpu, const FrameTimings& timings);

    bool m_initialised = false;
    bool m_placeWindow = true;
    float m_scale = 1.0f;
    WindowLatency m_windowLatency;
    ComPtr<ID3D12DescriptorHeap> m_srvHeap;
    UINT m_srvSize = 0;
    std::vector<UINT> m_freeSrvs;
};
