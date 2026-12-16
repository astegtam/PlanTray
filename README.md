# PlanTray

PlanTray switches between two Windows power plans when games or other programs start and stop. It runs in the system tray on Windows 10 and 11. The x64 executable is 20 KiB and needs no installer or administrator privileges.

**[Download PlanTray.exe](https://github.com/astegtam/PlanTray/raw/HEAD/PlanTray.exe)** · [Source](PlanTray.cpp) · [MIT license](LICENSE)

## Quick start

1. Save `PlanTray.exe` in a permanent folder you can write to, then run it.
2. Right-click the blue lightning bolt in the system tray. Check the hidden icons if necessary.
3. Choose **Game plan** from your installed power plans. **Normal plan** defaults to the plan that was active on first launch.
4. Use **Add program** to pick a running process or browse for an executable. Use **Remove program** to edit the list.

PlanTray starts with `VALORANT-Win64-Shipping.exe` on the list. It leaves the active power plan alone until you choose a Game plan. To switch between different plans, Windows must have at least two available.

## How it works

At startup and roughly every three seconds, PlanTray checks whether any listed executable is running. The Game plan stays active until the last match closes. **Pause** and **Exit** restore the Normal plan. Select **Pause** again to resume.

Matching uses the executable name, ignoring case and folder. PlanTray reads names from a Windows Tool Help process snapshot. It never opens a handle to a monitored process, reads its memory, installs hooks, or loads a driver.

PlanTray uses `PowerEnumerate` to list installed plans and `PowerSetActiveScheme` to switch them. A coalescable timer lets Windows group wake-ups. A mutex prevents duplicate instances in the same Windows session.

## Performance

A 600.718-second Windows 11 test with Notepad on the watch list measured an average working set of **8.74 MB** and a startup peak of **11.17 MB**. The process used 0.578125 CPU seconds, or **0.0060%** of total CPU capacity across 16 logical processors. Results vary by system and running processes.

## Build from source

Run this command from an x64 Visual Studio Developer Command Prompt with the Windows SDK installed.

```bat
cl /O1 /MT /W4 PlanTray.cpp /link /SUBSYSTEM:WINDOWS user32.lib advapi32.lib powrprof.lib ole32.lib gdi32.lib
```

The included executable was built with LLVM-MinGW. Its SHA-256 digest is `958b0745c60d828dfc440cd32bd3b25dd3f08bec437fc2cfb025759d86e41b8f`.

## Removal

Clear **Start with Windows**, then select **Exit**. Delete `PlanTray.exe` and the adjacent `PlanTray.ini`. The startup option is enabled by default and uses the current user's Windows Run key.

