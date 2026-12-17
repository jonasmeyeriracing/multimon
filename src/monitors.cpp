// Monitor enumeration, refresh rates, GPU ownership and layout selection.
#include "monitors.h"

#include <algorithm>

namespace
{
    BOOL CALLBACK AddMonitor(HMONITOR handle, HDC, LPRECT, LPARAM param)
    {
        MONITORINFOEXW info = {};
        info.cbSize = sizeof(info);
        if (GetMonitorInfoW(handle, &info))
        {
            MonitorInfo monitor;
            monitor.handle = handle;
            monitor.rect = info.rcMonitor;
            monitor.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
            monitor.gdiName = info.szDevice;
            monitor.name = ToUtf8(info.szDevice);
            reinterpret_cast<std::vector<MonitorInfo>*>(param)->push_back(monitor);
        }
        return TRUE;
    }

    void FillNamesAndRefreshRates(std::vector<MonitorInfo>& monitors)
    {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths;
        std::vector<DISPLAYCONFIG_MODE_INFO> modes;
        LONG result = ERROR_INSUFFICIENT_BUFFER;
        // The topology can change between the two calls, so retry.
        for (int attempt = 0; attempt < 3 && result == ERROR_INSUFFICIENT_BUFFER; ++attempt)
        {
            UINT32 pathCount = 0, modeCount = 0;
            if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS)
                return;
            paths.resize(pathCount);
            modes.resize(modeCount);
            result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr);
            paths.resize(pathCount);
            modes.resize(modeCount);
        }
        if (result != ERROR_SUCCESS)
            return;

        for (const DISPLAYCONFIG_PATH_INFO& path : paths)
        {
            DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {};
            source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
            source.header.size = sizeof(source);
            source.header.adapterId = path.sourceInfo.adapterId;
            source.header.id = path.sourceInfo.id;
            if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS)
                continue;

            for (MonitorInfo& monitor : monitors)
            {
                if (monitor.gdiName != source.viewGdiDeviceName)
                    continue;

                monitor.refresh = path.targetInfo.refreshRate;
                // Prefer the actual signal timing over the path's nominal rate.
                const UINT32 modeIndex = path.targetInfo.modeInfoIdx;
                if (modeIndex < modes.size() && modes[modeIndex].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET)
                {
                    const DISPLAYCONFIG_RATIONAL vsync = modes[modeIndex].targetMode.targetVideoSignalInfo.vSyncFreq;
                    if (vsync.Numerator && vsync.Denominator)
                        monitor.refresh = vsync;
                }

                // ETW names adapters only by kernel address, so this pair has to be unique across GPUs.
                monitor.sourceId = path.sourceInfo.id;
                monitor.targetId = path.targetInfo.id;
                monitor.hasVidPn = std::none_of(paths.begin(), paths.end(), [&](const DISPLAYCONFIG_PATH_INFO& other)
                {
                    return other.sourceInfo.id == path.sourceInfo.id && other.targetInfo.id == path.targetInfo.id
                        && !SameLuid(other.sourceInfo.adapterId, path.sourceInfo.adapterId);
                });

                DISPLAYCONFIG_TARGET_DEVICE_NAME target = {};
                target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
                target.header.size = sizeof(target);
                target.header.adapterId = path.targetInfo.adapterId;
                target.header.id = path.targetInfo.id;
                if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS && target.monitorFriendlyDeviceName[0])
                    monitor.name = ToUtf8(target.monitorFriendlyDeviceName) + " (" + ToUtf8(monitor.gdiName.c_str()) + ")";
            }
        }
    }

    void FillAdapters(std::vector<MonitorInfo>& monitors)
    {
        ComPtr<IDXGIFactory1> factory;
        Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");

        ComPtr<IDXGIAdapter1> adapter;
        for (UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a)
        {
            DXGI_ADAPTER_DESC1 adapterDesc = {};
            adapter->GetDesc1(&adapterDesc);

            ComPtr<IDXGIOutput> output;
            for (UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o)
            {
                DXGI_OUTPUT_DESC outputDesc = {};
                output->GetDesc(&outputDesc);
                for (MonitorInfo& monitor : monitors)
                {
                    if (monitor.handle != outputDesc.Monitor)
                        continue;
                    monitor.hasAdapter = true;
                    monitor.adapterLuid = adapterDesc.AdapterLuid;
                    monitor.adapterName = ToUtf8(adapterDesc.Description);
                }
            }
        }
    }

    bool SharesRow(const RECT& a, const RECT& b)
    {
        const LONG overlap = std::min(a.bottom, b.bottom) - std::max(a.top, b.top);
        const LONG smallest = std::min(a.bottom - a.top, b.bottom - b.top);
        return overlap * 2 > smallest;
    }

    bool IsAdjacent(const RECT& left, const RECT& right)
    {
        const LONG tolerance = 32;
        return std::abs(right.left - left.right) <= tolerance;
    }
}

std::vector<MonitorInfo> EnumerateMonitors()
{
    std::vector<MonitorInfo> monitors;
    EnumDisplayMonitors(nullptr, nullptr, AddMonitor, reinterpret_cast<LPARAM>(&monitors));
    FillNamesAndRefreshRates(monitors);
    FillAdapters(monitors);
    return monitors;
}

MonitorLayout ChooseLayout(const std::vector<MonitorInfo>& all)
{
    if (all.empty())
        throw HrError{ E_FAIL, "No monitors found" };

    const auto primary = std::find_if(all.begin(), all.end(), [](const MonitorInfo& m) { return m.primary; });
    const MonitorInfo& anchor = primary != all.end() ? *primary : all.front();

    std::vector<MonitorInfo> row;
    for (const MonitorInfo& monitor : all)
        if (SharesRow(anchor.rect, monitor.rect))
            row.push_back(monitor);
    std::sort(row.begin(), row.end(), [](const MonitorInfo& a, const MonitorInfo& b) { return a.rect.left < b.rect.left; });

    const int anchorIndex = int(std::find_if(row.begin(), row.end(), [&](const MonitorInfo& m) { return m.handle == anchor.handle; }) - row.begin());
    int first = anchorIndex, last = anchorIndex;
    while (first > 0 && IsAdjacent(row[first - 1].rect, row[first].rect))
        --first;
    while (last + 1 < int(row.size()) && IsAdjacent(row[last].rect, row[last + 1].rect))
        ++last;

    MonitorLayout layout;
    if (last - first + 1 >= 3)
    {
        const int start = std::clamp(anchorIndex - 1, first, last - 2);
        layout.monitors.assign(row.begin() + start, row.begin() + start + 3);
        layout.windowRect = layout.monitors[0].rect;
        for (const MonitorInfo& monitor : layout.monitors)
            UnionRect(&layout.windowRect, &layout.windowRect, &monitor.rect);
        for (int i = 0; i < 3; ++i)
        {
            layout.viewRects[i] = layout.monitors[i].rect;
            OffsetRect(&layout.viewRects[i], -layout.windowRect.left, -layout.windowRect.top);
        }
    }
    else
    {
        layout.splitSingleMonitor = true;
        layout.monitors.push_back(anchor);
        layout.windowRect = anchor.rect;
        const LONG width = anchor.rect.right - anchor.rect.left;
        const LONG height = anchor.rect.bottom - anchor.rect.top;
        for (int i = 0; i < 3; ++i)
            layout.viewRects[i] = { width * i / 3, 0, width * (i + 1) / 3, height };
    }
    return layout;
}
