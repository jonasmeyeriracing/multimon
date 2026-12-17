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
3. Step through the video and measure how far apart the line is on two monitors, in monitor pixels.
4. Convert to time: `ms = pixels * 1000 / speed`. At the default 2000 px/s, 1 pixel is 0.5 ms. The debug window shows this for the current speed.

The line moves in whole-frame steps, so a single sharp video frame shows either no offset or a whole step (13.9 px at 2000 px/s and 144 Hz). Average the offset over many video frames to get the real time difference.

### What the offset means

There is one swapchain, and the line position is computed once per frame, so all three monitors are given the same frame. Each monitor scans that frame out from top to bottom on its own timing. A filmed offset is therefore the difference in scanout phase between the monitors, plus any error from the camera.

## Reading the debug window

- The Info section warns if the monitors are on different GPUs or run at different refresh rates. Either one makes the sync worse or makes it drift.
- If the FPS is far above the refresh rate at sync interval 1, the driver or Windows is not honouring vsync for this window. Check the G-SYNC/VRR and vertical sync driver settings.
