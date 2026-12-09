<p align="center">
  <img src="assets/logo.png" width="96" height="96" alt="RustEndTask icon" />
</p>

# RustEndTask (`ret`)

**English** | [日本語](README.ja.md)

Right-click any running app icon on the Windows 10 or Windows 11 taskbar, inside the Hidden Icons overflow flyout, or right-click an open window's top-right Close (`×`) button and click **End task** immediately to force-kill its process tree without opening Task Manager.

- **One-command PowerShell install:** downloads from GitHub Releases and verifies `SHA256SUMS.txt` before installing.
- **Works on Windows 10 and Windows 11:** runs without DLL injection or restarting `explorer.exe`.
- **Native menus stay intact:** `ret-host.exe` docks a Fluent-styled, dark/light-theme-aware **End task** bar beside or above the native Jump List, Hidden Icons tray menu, or a window's Close (`×`) button (including hung/unresponsive and DWM `Ghost` windows).
- **Proactive Freeze Guard:** detects unresponsive apps continuously (`Prompt` confirmation card at bottom-right without stealing focus, or optional hands-free `AutoKill` countdown with live Cancel bar, auto-dismissing immediately if the app recovers).
- **Automatic Windows UI language detection (30 locales):** displays **タスクを終了** on Japanese Windows, **End task** on English Windows, **结束任务** / **結束工作** on Chinese, **작업 끝내기** on Korean, and other Task Manager localizations automatically.
- **System tray controls:** right-click or left-click the tray icon to switch Freeze Guard mode (`Prompt` / `AutoKill` / `Off`), pause/resume monitoring, toggle Windows startup autorun, or exit `ret-host.exe`.
- **Safe process-tree termination:** terminates target apps children-first (`TerminateProcess`), shields critical Windows processes (`explorer.exe`, `dwm.exe`, `csrss.exe`, `winlogon.exe`, etc.), and triggers UAC (`runas`) when terminating a process fails with `ERROR_ACCESS_DENIED` (for example, an elevated app).

## vs Windows 11 Built-in End Task

| Capability | Windows 11 Built-in | RustEndTask (`v0.2.1`) |
|---|---|---|
| Taskbar icon right-click **End task** | Yes | Yes (30 UI locales, full process tree) |
| Hidden Icons overflow (`^`) tray icons | No | Yes |
| Open window top-right Close (`×`) right-click | No | Yes (including frozen / DWM `Ghost` windows) |
| Proactive frozen-app confirmation card / Auto-Kill | No | Yes (`Prompt` card, `AutoKill` countdown + Cancel, auto-dismiss on recovery) |
| Windows 10 support | No | Yes |

## Demo

<p align="center">
  <img src="docs/demo.gif" width="720" alt="RustEndTask right-clicking Microsoft Edge on the Windows 11 taskbar and clicking End task to close all processes immediately" />
</p>

<p align="center">
  <em>Live Windows 11 capture: right-clicking Microsoft Edge on the taskbar and clicking <strong>タスクを終了</strong> (End task) closes the entire browser process tree immediately.</em>
</p>

---

## Quick Install (PowerShell One-Liner)

Run in PowerShell:

```powershell
irm https://raw.githubusercontent.com/yebisu0529-ship-it/RustEndTask/main/install.ps1 | iex
```

This downloads the latest release ZIP from GitHub Releases, verifies its SHA-256 checksum against `SHA256SUMS.txt`, installs `ret.exe` and `ret-host.exe` to `%LOCALAPPDATA%\RustEndTask\bin`, adds the `bin` folder to your user `PATH`, registers startup (`HKCU\Software\Microsoft\Windows\CurrentVersion\Run`), and starts `ret-host.exe`.

### Install Options

```powershell
& ([scriptblock]::Create((irm https://raw.githubusercontent.com/yebisu0529-ship-it/RustEndTask/main/install.ps1))) -NoStartup
```

- `-NoStartup`: skip registering Windows startup autorun
- `-NoPath`: skip adding `%LOCALAPPDATA%\RustEndTask\bin` to user `PATH`
- `-NoStart`: install files without starting `ret-host.exe`
- `-Version v0.2.1`: install a specific release tag
- `-InstallDir <Path>`: override install location (default `%LOCALAPPDATA%\RustEndTask`)
- `-Uninstall`: uninstall from `-InstallDir` (or default `%LOCALAPPDATA%\RustEndTask`)

### Uninstall

```powershell
ret uninstall
```

Running `ret uninstall` directly from a custom install directory also auto-detects its install root. Or uninstall via PowerShell:

```powershell
irm https://raw.githubusercontent.com/yebisu0529-ship-it/RustEndTask/main/uninstall.ps1 | iex
```

For a custom `-InstallDir`:

```powershell
& ([scriptblock]::Create((irm https://raw.githubusercontent.com/yebisu0529-ship-it/RustEndTask/main/uninstall.ps1))) -InstallDir <Path>
```

---

## Build from Source

Requires Rust (MSVC toolchain) on Windows:

```powershell
git clone https://github.com/yebisu0529-ship-it/RustEndTask.git
cd RustEndTask
cargo build --release --workspace
.\target\release\ret.exe install
```

---

## CLI Reference

```text
ret install [--no-startup] [--no-path] [--no-start]
ret uninstall
ret start | stop | status [--json]
ret run
ret kill --pid <PID> [--pid <PID>...] [--tree] [--no-uac] [--silent] [--json]
ret i18n [--lang <TAG>] [--json]
ret doctor [--json]
ret logs [--lines N]
ret probe-taskbar [--json]
ret freeze-guard [--mode prompt|auto-kill|off] [--threshold N] [--countdown N] [--snooze N] [--ignore-exe NAME] [--unignore-exe NAME] [--json]
```

## How It Works

1. A zero-allocation `WH_MOUSE_LL` hook passes `WM_MOUSEMOVE` straight through and posts `WM_RBUTTONDOWN` / `WM_RBUTTONUP` coordinates to the hidden host window.
2. When a right-click lands on `Shell_TrayWnd` or `Shell_SecondaryTrayWnd`, a dedicated `COINIT_MULTITHREADED` UI Automation worker inspects the clicked taskbar button on press (with a Windows 11 XAML descendant hit-test fallback) and matches it across 5 tiers (`ExactAumid`, `ExactExePath`, `ExeStemOrAumidToken`, `TitleOrDescriptionExact`, `TitleOrDescriptionContains`), unwrapping `ApplicationFrameHost.exe` for UWP/Store apps (and matching shell-cloaked running UWP windows cleanly). When a right-click lands inside the Hidden Icons overflow flyout (`TopLevelWindowForOverflowXamlIsland` / `NotifyIconOverflowWindow`), it matches the tray context menu's owning PID directly (or falls back to safe tray tooltip matching if no popup opens). When a right-click lands on an open non-protected window's top-right Close (`×`) button (`DWMWA_EXTENDED_FRAME_BOUNDS` + `WM_NCHITTEST` verification, with hung-window support via `IsHungAppWindow` / `SMTO_ABORTIFHUNG`), it targets that window's process tree directly (while ignoring Minimize/Maximize/client areas).
3. Non-running pinned shortcuts, Start/Search/Widgets/clock/main tray controls, and protected shell processes (including `explorer.exe` and `ret-host.exe`) are ignored so the action bar only appears for killable running apps.
4. While the native Jump List or tray context menu opens, `ret-host.exe` locates the popup (including Windows 11 `ShellExperienceHost` Jump Lists via screen-coordinate window probing), reads monitor DPI and dark/light personalization settings, and docks a `WS_EX_NOACTIVATE` Fluent bar directly above or beside the menu without stealing focus.
5. Clicking the bar dismisses the popup menu cleanly and terminates the matched process tree children-first with process-creation-time guards against PID reuse.

## Footprint

Approximate `v0.2.1` release binary sizes (`lto = "fat"`, `codegen-units = 1`, `opt-level = 3`, `strip = true`):

- `ret-host.exe` (resident tray, hook & Freeze Guard daemon): `~550 KiB`
- `ret.exe` (CLI & installer): `~1.25 MiB`

## License

[MIT](LICENSE)
