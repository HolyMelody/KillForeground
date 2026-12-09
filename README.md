# 结束前台程序（KillForeground）

按下 `Ctrl+Alt+K`，**立刻结束当前前台窗口所属的进程树**。没有对话框、不需要点鼠标、不依赖任务栏。

专为这种场景做的：程序卡死了，任务栏点不动或根本不是原生任务栏（被第三方桌面接管），Alt+F4 不管用，任务管理器又要一层层找。

---

## 它解决什么问题

Windows 自带的结束方式都有前提条件：

| 方式 | 在「程序卡死 + 任务栏被接管」时的表现 |
|---|---|
| 点窗口右上角 × | 卡死的窗口不响应消息，点了没反应 |
| Alt+F4 | 同上，是发消息给窗口，不是杀进程 |
| 任务栏右键 → 结束任务 | 任务栏被第三方 shell（topbar / rust-explorer 等）替换后不可用 |
| 任务管理器 | 能杀，但要先打开、再找到进程、再确认，慢 |

本程序绕开上面所有环节：直接取「系统认为的当前前台窗口」，拿到它的 PID，用 RustEndTask 的 `ret kill --pid <PID> --tree` 强制结束整棵进程树。**不向目标窗口发任何消息**，所以目标无论多卡都能被杀掉。

---

## 工作流程

```
按下 Ctrl+Alt+K
      │
      ▼
WM_HOTKEY  →  GetForegroundWindow()  →  GetWindowThreadProcessId()  取 PID
      │
      ├─ PID 在屏蔽名单里 → 静默忽略（防止误杀 explorer / 桌面外壳）
      │
      ▼
ret.exe kill --pid <PID> --tree --silent
      │
      ├─ 退出码 0 → 右下角深色提示条「已结束 xxx (PID nnn)」，1.8 秒自动消失
      └─ 非 0   → 暗红色提示条，写明退出码，2.6 秒消失
```

热键通过 `RegisterHotKey` 注册在系统级，**不安装任何键盘/鼠标钩子，不轮询**，因此不会拖慢输入，也不会被杀毒软件当成键盘记录器。

---

## 安装

### 前置：RustEndTask

本程序自己不实现杀进程逻辑，是 RustEndTask 的一层「快触发外壳」。

1. 从 <https://github.com/LaoFeng-dev/RustEndTask/releases> 下载安装包（本项目验证版本 `v0.2.1-x86_64-pc-windows-msvc`）。
2. 解压后运行 `install.ps1`。
3. 确认可用：命令行执行 `ret status`，应输出 `state=Running ready=true`。

若 `ret.exe` 不在默认位置 `%LOCALAPPDATA%\RustEndTask\bin\ret.exe`，启动本程序时用 `--ret <路径>` 指定。

**不想装 RustEndTask？** 也可以把 `ret.exe` 换成任何形如 `prog kill --pid <PID> --tree --silent`、成功返回 0 的命令行工具，用 `--ret` 指过去即可；或者直接改 `DoKill()` 里的 `ProcessStartInfo` 一行，换成 `taskkill /F /T /PID <PID>`。

### 部署本程序

```powershell
# 放到固定目录
$dir = "$env:LOCALAPPDATA\KillForeground"
New-Item -ItemType Directory -Force -Path $dir | Out-Null
Copy-Item ".\bin\结束前台程序.exe" $dir

# 开机自启（当前用户，无需管理员）
$exe = Join-Path $dir "结束前台程序.exe"
Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run" `
                 -Name "结束前台程序" -Value "`"$exe`" --hotkey Ctrl+Alt+K"
```

立即启动（不必等重启）：

```powershell
Start-Process "$env:LOCALAPPDATA\KillForeground\结束前台程序.exe" -ArgumentList "--hotkey","Ctrl+Alt+K"
```

卸载：删掉 `Run` 项里的 `结束前台程序`，结束进程，删除 `%LOCALAPPDATA%\KillForeground` 目录。

---

## 用法

装好之后没有界面、没有托盘图标、不占任务栏——它就是**一个热键**。

想确认它在跑：

```powershell
Get-Process 结束前台程序
```

想确认热键注册成功：

```powershell
# 注意：单实例互斥，先停掉正在运行的进程再自检
Stop-Process -Name 结束前台程序 -ErrorAction SilentlyContinue
& "$env:LOCALAPPDATA\KillForeground\结束前台程序.exe" --hotkey Ctrl+Alt+K --selftest
Get-Content "$env:TEMP\killfg_selftest.txt"     # register_ok / register_failed / already_running
```

### 提示条

- 正常结束：右下角深色条，1.8 秒自动消失，`已结束 chrome (PID 12345)`。
- 失败：暗红条，2.6 秒，附退出码。
- 该提示条 `TopMost`（置顶）+ `WS_EX_NOACTIVATE`（不抢焦点）+ `WS_EX_TOOLWINDOW`（不进 Alt+Tab），**不会打断正在进行的输入**。

不想要任何视觉反馈？把 `ShowToast` 的两个调用点注释掉重新编译即可（见「从源码编译」）。

---

## 启动参数

| 参数 | 作用 |
|---|---|
| `--hotkey Ctrl+Alt+K` | 指定热键。修饰键可用 `Ctrl` `Alt` `Shift` `Win`，主键支持字母、数字、`F1`–`F12`、`Pause` |
| `--ask` | 恢复「确认框」模式：先弹出**强制置顶**的确认框（`MB_TOPMOST｜MB_SETFOREGROUND`），点「是」才杀。默认关闭 |
| `--ret <路径>` | 指定 `ret.exe` 位置，默认 `%LOCALAPPDATA%\RustEndTask\bin\ret.exe` |
| `--selftest` | 只尝试注册热键，把结果写入 `%TEMP%\killfg_selftest.txt` 后退出。用于排查「按了没反应」 |

### 关于键位选择

- 系统级热键只能「修饰键 + 单键」，**不支持 `Ctrl+W+X` 这类三段组合**。
- 不建议用两键的 `Ctrl+K`：会全局抢走浏览器地址栏、VS Code 命令面板、Word/Excel 插入链接等快捷键。
- 推荐 `Ctrl+Alt+K`、`Alt+F12`、`F7`、`Pause`——都极少被占用。
- 避开 `Ctrl+Alt+X`：中文输入法（尤其是语音输入法）常占用该组合。

换键只需改自启项里的参数，例如换成 `Alt+F12`：

```powershell
$exe = "$env:LOCALAPPDATA\KillForeground\结束前台程序.exe"
Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run" `
                 -Name "结束前台程序" -Value "`"$exe`" --hotkey Alt+F12"
Stop-Process -Name 结束前台程序 -ErrorAction SilentlyContinue
Start-Process $exe -ArgumentList "--hotkey","Alt+F12"
```

---

## 安全设计：屏蔽名单

取到 PID 后会先查名单，命中则**完全不动作**（连提示条都不弹）。目的是防止热键误触时把桌面外壳杀掉，导致黑屏：

```
explorer  dwm  csrss  winlogon  wininit  services  lsass  smss  system
topbar  rs-shell  rust-explorer  ret-host  ret  结束前台程序
textinputhost  shellexperiencehost
```

- `explorer` / `dwm` / `csrss` 等系统进程：杀了会黑屏或注销。
- `topbar` / `rs-shell` / `rust-explorer`：第三方 shell（WinRust / topbar 一类），杀了任务栏和桌面直接消失。
- `textinputhost` / `shellexperiencehost`：输入法与系统 UI 宿主，杀了会掉输入法。
- `结束前台程序`：自己。

需要增删改 `KillForeground.cs` 顶部的 `Shield` 集合，重新编译即可。

---

## 性能

常驻时的实测数据（Windows 10 22H2 / 19045.6466）：

| 指标 | 数值 |
|---|---|
| 工作集内存 | 19–26 MB |
| 私有内存 | 约 21 MB |
| 线程 | 9 |
| 句柄 | 约 250 |
| 空闲 30 秒 CPU 时间 | 0 秒 |
| 键盘/鼠标钩子 | 无 |
| 轮询 | 无 |
| 网络访问 | 无 |
| 磁盘日志 | 无 |

它的消息循环只在按下热键那一刻被唤醒，其余时间完全沉睡。

---

## 从源码编译

无需 Visual Studio，用系统自带的 .NET Framework 编译器：

```powershell
$csc = "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
& $csc /target:winexe /optimize+ /platform:anycpu `
   /r:System.dll /r:System.Core.dll /r:System.Windows.Forms.dll /r:System.Drawing.dll `
   /out:bin\结束前台程序.exe 结束前台程序.cs
```

或直接双击 `build.bat`（内容同上）。

编译产物约 9 KB，无外部依赖，只要求 .NET Framework 4.x（Windows 10/11 自带）。

---

## 已知限制

- **只认「前台窗口」**。若目标程序被最小化、或焦点在别处，取到的是别的窗口。规避办法：先点一下目标让它到前台再按热键；或用 Windows 自带的 `Win+Tab` / 任务管理器。
- **不支持 UWP 多进程应用整体清理**：它杀的是取得焦点的那个窗口所属进程树，UWP 的宿主进程可能另有残留。
- **需要 RustEndTask 或等价工具**：本身只负责「取 PID + 派发」。
- **单实例**：同名互斥体，重复启动会自动退出（自检模式下报告 `already_running`）。
- 杀进程是**强制、无保存**的。有未保存内容的应用（Word、编辑器）也会直接丢数据——这是设计上接受的代价，因为它的使用场景就是「已经卡死、救不回来了」。

---

## 许可

MIT License，见 `LICENSE`。

## 致谢

- [RustEndTask](https://github.com/LaoFeng-dev/RustEndTask) —— 提供强制结束进程树的 `ret` 命令行。