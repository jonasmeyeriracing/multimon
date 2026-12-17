// Finds the three side-by-side monitors to span and describes them.
#pragma once

#include "common.h"

struct MonitorInfo
{
    HMONITOR handle = nullptr;
    RECT rect = {};
    bool primary = false;
    std::wstring gdiName;
    std::string name;
    DISPLAYCONFIG_RATIONAL refresh = {};
    bool hasAdapter = false;
    LUID adapterLuid = {};
    std::string adapterName;
    bool hasVidPn = false;
    UINT sourceId = 0, targetId = 0;

    double RefreshHz() const { return refresh.Denominator ? double(refresh.Numerator) / refresh.Denominator : 0.0; }
};

struct MonitorLayout
{
    std::vector<MonitorInfo> monitors;
    RECT windowRect = {};
    RECT viewRects[3] = {};
    bool splitSingleMonitor = false;

    const MonitorInfo& CentreMonitor() const { return monitors[monitors.size() / 2]; }
};

std::vector<MonitorInfo> EnumerateMonitors();

MonitorLayout ChooseLayout(const std::vector<MonitorInfo>& all);
