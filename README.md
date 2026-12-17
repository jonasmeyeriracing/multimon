# multimon

A small DirectX 12 test program that presents to three monitors the way iRacing does: one borderless window spanning all three, with one swapchain. Use it to study presentation settings and to film how far out of sync the monitors are.

It draws an animated scene with a separate view per monitor. It picks the primary monitor and its left and right neighbours; with fewer than three monitors in a row it splits the primary monitor into three views instead.

## Build and run

1. Open `multimon.sln` in Visual Studio 2022 (Desktop C++ workload with a Windows 10 or 11 SDK).
2. Build `Debug|x64` or `Release|x64` and run. The exe is written to `x64\<configuration>\multimon.exe` and needs no other files.

Debug builds enable the D3D12 debug layer, which needs the Windows "Graphics Tools" optional feature to report anything.

## Hotkeys

| Key | Action |
| --- | --- |
| F1 | Show or hide the debug window |
| L | Show or hide the sync line |
| Esc | Exit |

## Measuring sync with the line

1. Press L, and turn on "Black background" for contrast. Press F1 to hide the debug window.
2. Film all three monitors with a fast shutter and a high frame rate. Hold the camera level: its own rolling shutter reads the picture row by row, so a tilt adds a false offset.
3. Step through the video and compare the monitors, using one of the two movement modes below.

The number inside the line is the frame number. It goes up by one per rendered frame and is the same on all three monitors within a frame, so different numbers in one video frame mean the monitors are showing different frames. If the numbers are too small on film, raise "Thickness" (default 160 px); the text grows with the line, up to about 250 px on a 4K monitor.

### Fixed step per frame

The line moves the same distance every rendered frame (default 200 px), so monitors that show different frames are easy to spot.

- `frames apart = offset in pixels / step`, which is also the difference between the frame numbers.
- Where the line turns round at the top and bottom, the offset is smaller than that. Trust the frame numbers there.
- If the FPS is well above the refresh rate, some rendered frames are never shown. The line and the number then jump by more than one step per refresh, and one frame apart is less than one refresh. The debug window warns about this.

### Constant speed (default)

The line moves at a set speed in px/s, so an offset converts to time: `ms = pixels * 1000 / speed`. At the default 2000 px/s, 1 pixel is 0.5 ms. The debug window shows this for the current speed.

The line still moves once per frame, so a single sharp video frame shows either no offset or a whole frame of movement (13.9 px at 2000 px/s and 144 Hz). Average the offset over many video frames to get the real time difference.

### What the offset means

There is one swapchain, and the line position and frame number are computed once per frame, so all three monitors are given the same frame. Each monitor scans that frame out from top to bottom on its own timing. A filmed offset is therefore the difference in scanout phase between the monitors, plus any error from the camera.

## FPS limiter

"Limit FPS" in the Present section holds the frame rate at a target from 10 to 1000 FPS. It is off by default and works with every sync interval. Ctrl+click the slider to type a value such as 143.963.

It is not vsync: it times frames with the CPU clock and is not locked to any monitor. A target near the refresh rate slowly drifts against it. For example, 144 FPS on a 143.963 Hz monitor slips by one whole refresh about every 27 seconds. With vsync working, the FPS cannot go above the refresh rate whatever the target is.

## Displays section

"Track with ETW" starts a private ETW session named `multimon-present-tracker`. Turn it off to rule out its own influence. It needs no elevation, but your user must be in the "Performance Log Users" group. Run one copy of the program at a time, because a second copy takes over the session.

Each value is measured per monitor over one second and shown up to two seconds late.

| Column | Meaning |
| --- | --- |
| Latency | From calling `Present()` to the vertical sync interrupt that puts the frame on that monitor: average, then minimum and maximum. The first visible line is scanned out about 0.1 ms after the interrupt. |
| vs centre | How much later (+) or earlier (-) the same frame reaches this monitor than the centre one. This is what you see on film. |
| Frame | The frame number on each monitor at one moment, the same number as in the sync line. |

None of these include the panel's own response time.

A flip marked "tearing" does not wait for a vertical sync. The new frame starts wherever the monitor is scanning at that moment, so its latency ends when Windows hands the flip to the display hardware.

| Flip mode | Meaning |
| --- | --- |
| Composed: Flip | The desktop compositor (DWM) draws our frame into its own picture and flips that. |
| Hardware: Independent Flip | The monitor scans out our back buffer directly. |
| Hardware Composed: Independent Flip | The same, but the display hardware also blends in a DWM picture. |
| Independent Flip | Our back buffer is scanned out directly, but tracking started too late to see whether DWM has a picture on top. |
| Changing | No mode covered 90% of the frames in the last second. |
| No data (hidden) | Other windows cover that whole monitor. |
| No data | Tracking is off or failed, or no frames were seen. |

All of these come from flip and vertical sync events of the display kernel (DxgKrnl). On a composed monitor the frame is followed through DWM: the frame DWM took from our swapchain, the monitors it then redrew, and the flip it submitted for each. The event layouts were checked on Windows 11 build 26300; other builds may show "No data".

The "DXGI, whole window" line is DXGI's own figure for comparison. DXGI does not say which monitor it timed, and it has no figure when frames do not wait for vertical sync.

### Lost or missing events

If events are lost, or Windows delivers no display events at all, a likely cause is another program's ETW session. A real-time session that was left running with nothing reading it fills up, and when it is also subscribed to DxgKrnl, other sessions lose the same events. This program and PresentMon are both affected, elevated or not.

1. Open Event Viewer, Applications and Services Logs, Microsoft, Windows, Kernel-EventTracing, Admin. Look for event 1, "The backing-file for the real-time session ... has reached its maximum size". It names the session.
2. Run `logman query -ets` to see whether that session is still running, and `logman query <name> -ets` to see whether it lists Microsoft-Windows-DxgKrnl.
3. If you know what it belongs to and no longer need it, close that program, or run `logman stop <name> -ets` from an elevated prompt. That is your decision: this program never stops other sessions.

## Reading the debug window

- The Info section warns if the monitors are on different GPUs or run at different refresh rates. Either one makes the sync worse or makes it drift.
- If the FPS is far above the refresh rate at sync interval 1, the driver or Windows is not honouring vsync for this window. Check the G-SYNC/VRR and vertical sync driver settings, or turn on the FPS limiter.
