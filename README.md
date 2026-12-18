# multimon

A small DirectX 12 test program that presents to three monitors the way iRacing does: one borderless window spanning all three. By default it has one swapchain, like iRacing; it can also use a separate swapchain per monitor in the same window. Use it to study presentation settings and to film how far out of sync the monitors are.

It draws an animated scene with a separate view per monitor. It picks the primary monitor and its left and right neighbours; with fewer than three monitors in a row it splits the primary monitor into three views instead.

## Build and run

1. Open `multimon.sln` in Visual Studio 2022 (Desktop C++ workload with the Windows 11 SDK, 10.0.22000 or later, which is the first with `presentation.h`).
2. Build `Debug|x64` or `Release|x64` and run. The exe is written to `x64\<configuration>\multimon.exe` and needs no other files.

Debug builds enable the D3D12 debug layer, which needs the Windows "Graphics Tools" optional feature to report anything.

## Hotkeys

| Key | Action |
| --- | --- |
| F1 | Show or hide the debug window |
| L | Show or hide the sync line |
| M | Switch between one and three swapchains |
| Esc | Exit |

## One or three swapchains

Choose the mode in the Present section, or press M. A switch recreates the window, so expect a short flash. The settings and the frame number carry on.

- **One swapchain** (default): one swapchain spans the whole window. Measured so far, only one monitor gets independent flip this way. DWM composes the other two, which show each frame about two refreshes later.
- **Three swapchains**: each view has its own swapchain, and DirectComposition places them side by side in the one window. All three are drawn from the same frame number, time and line position, and are presented straight after each other. In every run so far, every monitor that was not fully covered got independent flip.

The three swapchains are separate, so nothing in Windows makes them flip in the same refresh. If a vertical sync falls between two of the presents, or the GPU finishes too late for one monitor, the monitors can show different frames. "Present timing" below tries to avoid that.

Measured on three 3840x2160 monitors at 143.96 Hz and one NVIDIA GPU, sync interval 1, presenting right away, three runs of 10 s each:

| Swapchains | Window | FPS | Latency left / centre / right | Left vs centre | Within half a refresh |
| --- | --- | --- | --- | --- | --- |
| One | No focus | 144 | 6.5 / 20.4 / 20.3 ms | -13.9 ms | 0% |
| Three | No focus | 144 | 6.5 / 6.5 / 6.5 ms | 0.02 ms | 99.9-100% |
| One | Focus | 1550-1572 | 0.5 / 14.5 / 14.5 ms | -14.0 to -14.2 ms | 0% |
| Three | Focus | 681-688 | 0.4 / 1.2 / 1.3 ms | -0.8 ms | 83-85% |

With one swapchain and focus, only 144 of the frames per second reached the centre and right monitors; the others are not counted in the last column. With three, every frame reached all three monitors.

With focus, the driver on this PC ignored sync interval 1, so frames tore and FPS was not held to the refresh rate. With three swapchains, the centre and right monitors then flipped about 4 ms late roughly once per refresh. Sync interval 0 with tearing did not have this problem: about 1510 FPS, and all frames within half a refresh.

Later the same day, the same three-swapchain case with focus behaved differently. In two runs of 8 s each it ran at 144 FPS with 0.5-0.7 ms latency, and all frames were within half a refresh. Windows still logged a flip interval of 0, and the flips were still marked as tearing. What changed in between is not known. With focus and a limit of 60 or 100 FPS, all frames were within half a refresh in both sessions.

At sync interval 2, the swapchains can start one or two refreshes apart and then stay that way. This happened in 10 of 30 runs, with every present timing.

With fewer than three monitors, three swapchains share the one monitor, and its row in the Displays table follows the centre one.

The app uses DXGI swapchains only. A version with the Composition Swapchain API (`IPresentationManager`) was tried with D3D12, but `Present()` returned `E_NOTIMPL` on this PC (Windows 11 build 26300). The debug window may still show that API as supported: that only repeats what Windows reports for the device, and does not mean it can present with D3D12.

### Present timing

| Setting | Meaning |
| --- | --- |
| Right away (default) | Presents as soon as the frame is submitted, while the GPU may still be drawing it. |
| After the GPU finishes | The CPU waits for the GPU to finish the frame first, so its drawing time cannot delay the flip. |
| After the GPU, clear of vsync | The same. If a vertical sync of any monitor is then closer than "Vsync guard", it also waits until just after that one and any others close behind it. |

The wait for vertical sync is never longer than about 4 ms, and the debug window shows how many frames per second it held. The next vertical sync is predicted from the last one and the monitor's exact refresh rate, so this assumes a fixed refresh rate and does not work with G-SYNC/VRR. If a monitor gives no recent times, for example because it sleeps, nothing is held and the debug window says so.

Measured with three swapchains on the PC described above, three runs of 10 s each, the share of frames within half a refresh. The vertical syncs of the three monitors were within about 0.03 ms of each other at the time:

| Case | Right away | After the GPU | Clear of vsync, 1 ms | Clear of vsync, 2 ms |
| --- | --- | --- | --- | --- |
| Interval 1, no focus | 99.9-100% | 100% | 100% | Not measured |
| 100 FPS limit, no focus | 97.4-98.3% | 94.9-95.3% | 99.6-99.7% | 99.9-100% |
| 60 FPS limit, no focus | 95.9-96.8% | 93.9-94.2% | 99.3-99.5% | 100% |
| Interval 1, focus | 83-85% at 685 FPS | 95-98% at 600 FPS | 96-97% at 525 FPS | 94-96% at 430 FPS |

Later the same day, the vertical syncs were 2.8-3.1 ms apart; the cause is not known. The same measure was then much lower with an FPS limit and no focus, in two runs of 8 s each:

| Case | Right away | Clear of vsync, 2 ms |
| --- | --- | --- |
| 100 FPS limit, no focus | 57-58% | 63-88% |
| 60 FPS limit, no focus | 55-57% | 63-90% |

So the waits help most with an FPS limit below the refresh rate, but a guard of 2 ms was only enough while the vertical syncs were aligned. While they were, presenting right away was enough without a limit and with vsync working. Latency in the Displays table starts at `Present()`, so it does not include these waits.

### Mark as fullscreen for the taskbar

This calls `ITaskbarList2::MarkFullscreenWindow`, which asks the shell to keep the taskbar behind the window. It is off by default and works in both modes. On the PC described above it made no difference to flip modes, latency or sync in either mode.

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

The line position and frame number are computed once per frame and are the same for all three monitors, in both swapchain modes. Read the frame numbers first:

- Same number: each monitor scans the same frame out from top to bottom on its own timing, so the offset is the difference in scanout phase between the monitors, plus any error from the camera.
- Different numbers: the monitors are showing different frames. With one swapchain, this happens when DWM composes some monitors and not others. With three, it can also happen when the presents land in different refreshes.

## FPS limiter

"Limit FPS" in the Present section holds the frame rate at a target from 10 to 1000 FPS. It is off by default and works with every sync interval. Ctrl+click the slider to type a value such as 143.963.

It is not vsync: it times frames with the CPU clock and is not locked to any monitor. A target near the refresh rate slowly drifts against it. For example, 144 FPS on a 143.963 Hz monitor slips by one whole refresh about every 27 seconds. With vsync working, the FPS cannot go above the refresh rate whatever the target is.

## Displays section

"Track with ETW" starts a private ETW session named `multimon-present-tracker`. Turn it off to rule out its own influence. It needs no elevation, but your user must be in the "Performance Log Users" group. The DXGI table below it needs neither. Run one copy of the program at a time, because a second copy takes over the session.

Each value is measured per monitor over one second and shown up to two seconds late.

| Column | Meaning |
| --- | --- |
| Latency | From calling `Present()` to the vertical sync interrupt that puts the frame on that monitor: average, then minimum and maximum. With three swapchains, it starts at the first of the frame's three `Present()` calls for every monitor, so that they can be compared. The first visible line is scanned out about 0.1 ms after the interrupt. |
| vs centre | How much later (+) or earlier (-) the same frame reaches this monitor than the centre one. This is what you see on film. |
| Frame | The frame number on each monitor at one moment, the same number as in the sync line. |

None of these include the panel's own response time.

"All three within half a refresh" is the share of frames that reached all three monitors less than half a refresh apart, out of the frames that were shown on all three in the last second. The worst spread is the longest time between the first and last monitor for one frame. It needs three monitors with none of them covered.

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

All of these come from flip and vertical sync events of the display kernel (DxgKrnl). On a composed monitor the frame is followed through DWM: the frame DWM took from that monitor's swapchain, the monitors it then redrew, and the flip it submitted for each. The event layouts were checked on Windows 11 build 26300; other builds may show "No data".

With three swapchains, each monitor is followed through its own one. A swapchain is recognised by an event that Windows logs inside its `Present()` call. If that cannot be established, the monitor shows "No data" rather than a guess.

With three swapchains, the present statistics in Info are for the centre one, and say so.

### DXGI table

The second table, "DXGI (no special rights)", shows what a program can learn without ETW, for example on a player's PC where the user is not in "Performance Log Users". It reads each swapchain's `GetFrameStatistics()` once per frame, right after presenting, which took 1-6 microseconds per frame in Release builds on the test PC. It works with "Track with ETW" off. With one swapchain it has one row, "Whole window"; with three, one row per swapchain in the same order as the monitors.

| Column | Meaning |
| --- | --- |
| Mode | The presentation mode from `IDXGISwapChainMedia`. D3D12 swapchains do not offer that interface (`E_NOINTERFACE`, checked with window and composition swapchains on Windows build 26300; D3D11 swapchains do), so it always shows "n/a" here. |
| Inferred | Independent flip or DWM composition, guessed from timing. See below. |
| Latency | From the frame's first `Present()` to the vertical sync at which DXGI says the frame was shown. A frame only counts if DXGI still reports it at that same vertical sync. |
| vs centre | The same as in the ETW table, for frames that DXGI timed on both swapchains. |
| Frame | The frame number that each swapchain showed last. |
| Sampled | The share of presented frames that DXGI timed. |

"Inferred" is not reported by Windows. Each frame gets a GPU timestamp at the end of its command list, converted to the CPU clock with `GetClockCalibration()`. With independent flip, a frame is shown at the first vertical sync after the GPU has finished it and `Present()` was called. DWM composes at a vertical sync and shows the result one refresh later, so a composed frame comes at least one refresh after that. The cell shows the average number of extra refreshes per frame. If at least 90% of a second's frames had none, it says "Independent flip"; if at least 90% had one or more, "Composed"; otherwise "Mixed". At sync interval 2 or more, a frame is also held until that many refreshes after the previous one, which is taken into account. A row with "no vsync" shows "Tearing, so independent flip", because DWM never tears.

Its limits:

- It has not yet been checked against the ETW table.
- With one swapchain it only sees the monitor that DXGI times. On the test PC that was the one with independent flip, so it cannot detect the two composed monitors in that mode.
- Frames that DWM puts on an overlay plane may look like independent flip.
- With "Max frame latency" above 1, frames can wait in a queue for a refresh or more, which looks like composition.
- It needs DXGI's display times, so it has no data when DXGI times none of a swapchain's frames.

"DXGI, all three within half a refresh" works like the ETW line, for frames that DXGI timed on all three swapchains, and says how many frames that was.

When frames do not wait for vertical sync, DXGI's sync time stops moving, so frames appear to be shown before they were presented. If more than 10% of a second's frames look like that, the row shows "no vsync" instead of numbers. Fewer than that are left out; this happened to 0-4% of frames with three swapchains at 100 FPS.

What DXGI cannot show, compared with ETW:

- Flip modes. The Inferred column only guesses them from timing.
- With one swapchain, only one monitor. On the test PC it was always the left monitor, the one with independent flip, so the two composed monitors, which showed each frame 7-26 ms later in these runs, do not show at all.
- Covered monitors. DXGI keeps reporting a covered swapchain's frames. In one run where other windows covered the centre and right monitors, the centre row dropped to 16% sampled at 15.6 ms and the right row looked normal.
- Anything when frames do not wait for vertical sync.

Measured on the PC described above, runs of 8 s each, both tables computed per frame over the same frames. Focus was checked in every run.

| Case | Runs | ETW | DXGI |
| --- | --- | --- | --- |
| Three swapchains, interval 1, no focus | 4 | Latency 3.2-6.6 ms, within half a refresh 0-100% | The same display time as ETW for 98-100% of frames, so the same latency and vs centre within 0.03 ms, and the same share within half a refresh within 0.2% |
| Three swapchains, interval 2, no focus | 4 | Latency 7.3-13.5 ms, within half a refresh 0-100% | The same display time as ETW for 98-100% of frames, and the same share within half a refresh |
| Three swapchains, 100 FPS limit, no focus | 5 | Latency 4.0-4.6 ms, within half a refresh 0-87% | Latency within 0.5 ms, but 6-38% of display times were 0.1-3.5 ms earlier than ETW's, so within half a refresh was 35-82% where ETW had 0-87% |
| Three swapchains, interval 1, focus | 5 | Tearing flips, latency 0.5-0.7 ms, within half a refresh 100% | "no vsync" on all three in 2 runs; in the other 3, the right swapchain showed 1.0-1.1 ms |
| Three swapchains, interval 0, tearing, focus | 5 | Latency 0.5-0.6 ms, within half a refresh 100% | "no vsync" |
| One swapchain, interval 1, no focus | 5 | Left 6.5 ms by independent flip, centre and right 13.8-21.4 ms composed | 6.5 ms, the same display time as ETW's left monitor for 99.6-100% of frames |
| One swapchain, 100 FPS limit, no focus | 3 | Left 4.1 ms, centre and right 16-20 ms | 4.1 ms, the same display time as ETW's left monitor for 99.7-100% of frames |
| One swapchain, interval 1, focus | 5 | Left 0.5-0.7 ms with tearing flips, centre and right 18-27 ms | "no vsync" in 4 runs, 0.97 ms in 1 |
| One swapchain, interval 0, tearing, focus | 3 | Left 0.5 ms, centre and right 12-15 ms | "no vsync" |

With focus at interval 1, whether DXGI's sync time kept moving changed from run to run, with "Track with ETW" on or off. With one swapchain and ETW off, 4 of 6 runs showed 0.9-1.2 ms and 2 showed "no vsync"; with ETW on, 1 of 8. Where DXGI did show a time with focus, it did not match the tearing flips that ETW saw. The FPS did not change measurably with the DXGI table: at interval 0 with tearing, one swapchain ran at 1360-1500 FPS and three at 1185-1220 FPS, with or without it.

### Lost or missing events

If events are lost, or Windows delivers no display events at all, a likely cause is another program's ETW session. A real-time session that was left running with nothing reading it fills up, and when it is also subscribed to DxgKrnl, other sessions lose the same events. This program and PresentMon are both affected, elevated or not.

1. Open Event Viewer, Applications and Services Logs, Microsoft, Windows, Kernel-EventTracing, Admin. Look for event 1, "The backing-file for the real-time session ... has reached its maximum size". It names the session.
2. Run `logman query -ets` to see whether that session is still running, and `logman query <name> -ets` to see whether it lists Microsoft-Windows-DxgKrnl.
3. If you know what it belongs to and no longer need it, close that program, or run `logman stop <name> -ets` from an elevated prompt. That is your decision: this program never stops other sessions.

## Reading the debug window

- The Info section warns if the monitors are on different GPUs or run at different refresh rates. Either one makes the sync worse or makes it drift.
- If the FPS is far above the refresh rate at sync interval 1, the driver or Windows is not honouring vsync for this window. Check the G-SYNC/VRR and vertical sync driver settings, or turn on the FPS limiter.
- "Composition Swapchain API" in Info only reports whether Windows and the driver offer the newer API, which can flip at a set time. It does not test presenting, which returned `E_NOTIMPL` with D3D12 on the test PC (see "One or three swapchains"). The program does not use it.
