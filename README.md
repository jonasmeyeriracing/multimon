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

"Track flip modes with ETW" starts a private ETW session named `multimon-present-tracker`. Turn it off to rule out its own influence. It needs no elevation, but your user must be in the "Performance Log Users" group. Run one copy of the program at a time, because a second copy takes over the session. Readings trail by two to four seconds.

| Flip mode | Meaning |
| --- | --- |
| Composed: Flip | The desktop compositor (DWM) redraws the whole monitor for our frames. |
| Independent Flip (inferred) | DWM does not redraw the monitor, and it marks our swapchain as independent flip. A monitor fully hidden behind another window looks the same. |
| Changing | DWM redrew the monitor for only some of the frames in the last second. |
| Unknown | DWM does not redraw the monitor, and does not mark our swapchain as independent flip. |
| No data | Tracking is off or failed, or no frames were seen. |

"DWM/s" is how often DWM redrew the whole monitor.

Latency and the frame number on screen are not available per monitor. They need events from the display kernel (DxgKrnl). On the Windows 11 build this was tested on, 26300, all of those were lost for a program without elevation. PresentMon 2.6.1 also lost events there and gave no display times.

The latency and last displayed frame under "Whole window" come from DXGI. Latency runs from calling `Present()` to the vertical sync where DXGI counts the frame as displayed. It excludes the panel's response, and DXGI does not say which monitor it timed. It shows "No data" when frames do not wait for vertical sync.

## Reading the debug window

- The Info section warns if the monitors are on different GPUs or run at different refresh rates. Either one makes the sync worse or makes it drift.
- If the FPS is far above the refresh rate at sync interval 1, the driver or Windows is not honouring vsync for this window. Check the G-SYNC/VRR and vertical sync driver settings, or turn on the FPS limiter.
