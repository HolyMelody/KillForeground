# KillForeground（结束前台程序）

给 Windows 10/11 用的极小工具：**按一下就把当前卡死的程序连子进程一起杀掉**，进程管理、窗口消息、任务栏统统不参与。

纯 Win32 C++ 编写，单文件 301 KB，常驻内存 **私有 2.7 MB / 工作集 0.4 MB**，无外部依赖、不需要管理员权限、不装键盘钩子、不注入别人的进程、不轮询。托盘有个图标，热键可以自己改，窗口标题栏右键也有一份菜单。

---

## 四个功能

| # | 功能 | 入口 | 说明 |
|---|---|---|---|
| 1 | 结束任务栏上某个程序 | 任务栏按钮右键 → 结束任务 | 由随包的 RustEndTask 提供，连进程树一起结束 |
| 2 | 杀前台 | `Alt+F11`（或托盘双击） | 结束当前前台窗口所属的整棵进程树，无对话框 |
| 3 | 杀全部 | `Ctrl+Alt+Shift+Q`（或托盘菜单） | 5 秒倒计时后关闭所有用户程序，可取消 |
| 4 | 结束任意窗口的程序 | 窗口标题栏右键 → 结束 xxx.exe | 本程序自己做，不走任务栏、不依赖第三方 shell |

托盘图标：**双击 = 杀前台**，**右键 = 菜单**（结束前台 / 关闭所有 / 重新读取设置 / 打开设置文件 / 打开日志 / 退出）。图标是程序自己画的，没有外部 .ico 文件，explorer 重启后会自动重新贴上去。

热键备用链（整条链同时注册，不是「注册失败才换下一个」）：

- 杀前台：`Alt+F11` → `Alt+F12` → `Ctrl+Alt+Shift+F12` → `Ctrl+Alt+K`
- 杀全部：`Ctrl+Alt+Shift+Q` → `Ctrl+Alt+Q`

为什么要整链注册：`RegisterHotKey` 返回成功只代表「键位被系统留给了本程序」，不代表按键一定能送到本程序。有些输入法、录屏、显卡驱动的键盘钩子会把消息吞掉（本机实测 `Alt+F12` 就是这样：注册成功、`WM_HOTKEY` 永远不投递）。整链同时注册后，任意一个键能用就能触发。

---

## 改热键：一个配置文件，不用重编译

设置文件在 `%LOCALAPPDATA%\KillForeground\settings.ini`，首次运行自动生成：

```ini
single_hotkey=Alt+F11;Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K
all_hotkey=Ctrl+Alt+Shift+Q;Ctrl+Alt+Q
```

写法：`Ctrl` / `Alt` / `Shift` / `Win` 用 `+` 连字母、数字或 `F1`–`F24`；多条候选用分号隔开，靠前的会显示在托盘菜单里。`;` 或 `#` 开头是注释。

改完有两种生效方式，都不用重启：

- 托盘图标右键 → **重新读取设置（热键）**；
- 或命令行 `KillForeground.exe --reload`。

不想手改文件也可以直接写：

```
KillForeground.exe --set-hotkey "Ctrl+Shift+F9"
KillForeground.exe --set-all-hotkey "Ctrl+Shift+F10"
```

这两条会把值写进 `settings.ini`，并立刻让正在运行的实例重新绑定，同时弹一条提示条告诉你新键是什么。

---

## 它解决什么问题

Windows 自带的结束方式都有前提，程序真卡死时全部失效：

| 方式 | 卡死 + 任务栏被第三方 shell 接管时的表现 |
|---|---|
| 点窗口右上角 × | 卡死窗口不处理消息，点了没反应 |
| Alt+F4 | 同样是往窗口发消息，不是杀进程 |
| 任务栏右键 → 结束任务 | 任务栏一旦被 topbar / rust-explorer 之类接管，右键菜单就不是原生实现，容易失效 |
| 任务管理器 | 能杀，但要先开、再找、再确认，慢 |

本程序绕开以上环节：取系统认定的前台窗口 → 拿 PID → 用 Toolhelp 快照收集整棵子树 → **从叶子往根** 逐个 `TerminateProcess`，最后 `WaitForSingleObject` 确认死亡。整个过程不发窗口消息，所以目标卡成什么样都能杀。

---

## 工作原理

```
Alt+F11
   │
   ▼
WM_HOTKEY ──→ GetForegroundWindow() ──→ GetWindowThreadProcessId() 取 PID
   │
   ├─ 命中屏蔽名单（explorer / dwm / 外壳 / 本程序 / 输入法）→ 记一行日志，静默忽略
   │
   ▼
Toolhelp32Snapshot 建父子表 → BFS 收子树（上限 4000 节点）
   │
   ▼
倒序（叶子→根）OpenProcess(PROCESS_TERMINATE|SYNCHRONIZE) + TerminateProcess + 等 300 ms
   │
   ▼
右下角提示条「已结束 xxx (PID n)」，1.8 秒消失
```

杀全部走的同一条后端，只是目标列表换成「当前会话里的用户应用」，多了 5 秒倒计时窗。

没有任何对外部程序的调用：不 `ShellExecute` 一个 `ret.exe`，不 `cmd /c taskkill`。这就是 v2 相对 v1 最大的变化，也是延迟从 26 ms 降到 12 ms 的原因。

---

## 实测数据（本机 Win10 22H2 19045.6466，非管理员，2026-12-10）

| 指标 | 数值 | 测法 |
|---|---|---|
| 单杀延迟 | 中位 15 ms / 平均 12 ms（6 次：24/4/4/7/16/15） | 秒表包住按键到 `WaitForExit` 返回，扣掉 240 ms 按键时长 |
| 常驻内存（空闲） | 工作集 0.27 MB、私有 2.4 MB | 启动 3 秒后 `Get-Process` |
| 常驻内存（杀过几次后） | 工作集 5.2 MB、私有 2.6 MB | 同上 |
| 线程 / 句柄 | 7 个线程、142 个句柄（含托盘） | 同上 |
| 可执行文件 | 296,448 字节 | `-Os -s -static` |
| 编译 | 0 warning（`-Wall -Wextra`） | `cpp\build.bat` |

参考对比：

| 版本 | 单杀延迟 | 说明 |
|---|---|---|
| v1 + `ret` 后端 | 26 ms | 每次按键 `CreateProcess ret.exe`，多一次进程创建 |
| v1 + `taskkill` 回退 | 110 ms | 更慢 |
| **v2 原生后端** | **12 ms** | 直接调 Win32 API |

---

## 安装

**这是一个完整包，不依赖在线下载。**

```
一键安装.bat                    ← 会自动转交给下面的 C++ 版脚本
一键卸载.bat
结束前台程序-手动启动.bat
cpp\
  KillForeground.exe            ← 编译产物，286 KB
  KillForeground.cpp            ← 全部源码，单文件
  build.bat                     ← 编译（自动找 g++）
  一键安装-C++版.bat            ← 实际干活的安装脚本
vendor\RustEndTask\             ← 可选：只为了任务栏右键那一项
bin\结束前台程序.exe            ← v1 的 C# 版，留作备用
```

步骤：

1. 把整个文件夹拷到目标电脑（或压缩包发过去解压）；
2. 双击 `一键安装.bat`（或 `cpp\一键安装-C++版.bat`）；
3. 装完会在 `%LOCALAPPDATA%\KillForeground\` 落地，并写入开机自启
   `HKCU\...\Run` → `KillForeground-Cpp = "...\KillForeground.exe" --announce`。

安装脚本做六件事：停旧实例 → 复制 → 写自启（顺手删掉 v1 的旧自启项，避免两个抢热键）→ 装 RustEndTask（仅任务栏右键用）→ **把 freeze-guard 设成 off** → 启动并自检。

不需要管理员权限；不需要 .NET；不写系统目录；卸载就双击 `一键卸载.bat`，或手动删自启项 + 删目录。

---

## 命令行接口

可以给别的程序、脚本、快捷键工具调用。

```
KillForeground.exe --kill-foreground            杀掉当前前台窗口的进程树
KillForeground.exe --kill-pid 1234,5678         杀指定 PID（连子树）
KillForeground.exe --kill-all --yes             关闭所有用户程序（必须带 --yes）
KillForeground.exe --status                     看是否在跑、热键、可关目标数
KillForeground.exe --send kill-all|cancel|kill-foreground    把命令投给常驻实例
KillForeground.exe --set-hotkey "Ctrl+Shift+F9"           改单杀键（写 settings.ini 并生效）
KillForeground.exe --set-all-hotkey "Ctrl+Shift+F10"      改全关键（同上）
KillForeground.exe --reload                     只重读 settings.ini
KillForeground.exe --quit                       退出常驻实例（托盘图标一起消失）
KillForeground.exe --help
```

公共开关：`--json`（机器可读）、`--quiet`、`--dry-run`（只算不杀）、`--announce`（启动时弹一次提示条）、`--hotkey "Alt+F11;..."`、`--all-hotkey "..."`。

退出码：`0` 成功 / `1` 失败 / `2` 参数或确认缺失 / `3` 投递失败 / `4` 常驻实例没在跑。

窗口消息 IPC（自绘菜单、托盘工具常用）：窗口类 `KillFgMain`、标题 `KillForeground`，
`WM_APP+1` 杀全部、`WM_APP+2` 取消倒计时、`WM_APP+3` 杀前台、`WM_APP+4` 重读设置、`WM_APP+5` 退出。

状态文件 `%LOCALAPPDATA%\KillForeground\status.txt`（启动与热键重绑成功时写一次）：

```
pid=5320
backend=native
single_hotkey=Alt+F11 / Alt+F12 / Ctrl+Alt+Shift+F12 / Ctrl+Alt+K
all_hotkey=Ctrl+Alt+Shift+Q / Ctrl+Alt+Q
started=2026-12-10 17:27:48
```

---

## 什么会被关（杀全部）

四道过滤，写在 `BuildTargets()` 里：

| 过滤 | 作用 |
|---|---|
| 会话过滤 | 只处理当前登录会话，服务（session 0）一律不碰 |
| 名字白名单 | `whitelist.txt` 里的进程名跳过 |
| 路径过滤 | `%SystemRoot%`、`WindowsApps` 下的进程跳过（系统组件、UWP 宿主） |
| 祖辈过滤 | 祖先链（20 层）里出现外壳或白名单进程的，一律跳过——豆包拉起的 node / pwsh 不会被误杀 |

例外：系统自带但属于用户应用的（`notepad`、`mspaint`、`calc`、`snippingtool`）会被一起关；目标是应用顶层，子进程随树杀掉，不会重复计数。

白名单文件 `%LOCALAPPDATA%\KillForeground\whitelist.txt`，首次运行自动生成，两种语法：

```
# 按进程名，不含 .exe，大小写不敏感
微信
# 按路径片段，挡掉整个目录
path:\AppData\Local\SomeApp\
```

改完不用重启，下次触发重新读。

---

## 热键按了没反应

按顺序查：

1. `KillForeground.exe --status` 看 `运行中` 是否 `是`。不是就说明进程没起来或被关掉了；
2. 日志 `%LOCALAPPDATA%\KillForeground\killfg.log` 找 `hotkey bound:` 行，确认键位绑上了；
3. 按一下再看日志有没有 `hotkey fired: single`。**绑上但没 fired = 键被别的软件吞了**，换备用键，或用 `--hotkey` 指定一个没人用的组合；
4. 日志出现 `kill: foreground is self` 说明前台是本程序自己的提示条，等提示条消失再按；
5. 出现 `kill: no foreground window` 说明当前没有前台窗口（刚切完虚拟桌面/锁屏回来），再点一下目标窗口。

想彻底避开「组合键被别人抢」的问题，把热键换成单键或双键的冷门组合，例如：

```
KillForeground.exe --hotkey "Ctrl+Shift+F9" --all-hotkey "Ctrl+Shift+F10"
```

`--hotkey` 只影响本次运行，要开机生效就同时改 Run 项的参数。

---

## 标题栏右键菜单（本程序自己做）

在**任意窗口的标题栏上点右键**，弹出的不再是系统那份，而是本程序的菜单：

```
结束 chrome.exe（含 12 个子进程）
──────────────
还原
最小化
最大化
关闭            Alt+F4
```

- 第一项就是「结束」，点它等于把那个窗口所属的整棵进程树结束掉（叶→根：先杀孙子，再杀子，最后杀父）。
- 下面四项转发窗口自己的 `SC_RESTORE / SC_MINIMIZE / SC_MAXIMIZE / WM_CLOSE`，和系统菜单行为一致。
- 名字命中保护名单（`explorer.exe`、`cmd.exe` 之类）的那一项会**变灰、点不动**，不会误伤。

实现方式与限制，说清楚免得误会：

- 只装一个**低级鼠标钩子**（跑在本进程里）。右键按下时问目标窗口「这个点算不算标题栏」（`WM_NCHITTEST == HTCAPTION`），是才吃掉这次右键，松开后弹自己的菜单；不是就原样放行。
- **不注入别人的进程、不挂远程线程、不改别人的菜单**，所以杀毒软件不会报，进程管理器也看不到额外 DLL。
- 菜单是自己画的小弹窗，靠 `SetCapture` 之外的钩子路径接管点击：菜单开着的时候，左键按下/抬起全部由本程序处理，点里面执行、点外面关闭，**不会误触下层的程序**。
- 高 DPI 下是「物理像素 / 缩放后坐标」都试一遍的判定，150% 缩放也能认对标题栏。
- 想关掉：`settings.ini` 里 `titlebar_menu=off`，托盘菜单点「重新读取设置」，钩子立刻卸掉，右键恢复系统菜单。
- 排查用：设环境变量 `KILLFG_DEBUG_HOOK=1` 再启动，日志里会多出 `hookdbg:`、`menudbg:` 行（坐标、命中结果、行号）。

**覆盖不到的地方**（标题栏不是标准标题栏的窗口）：

- 无边框窗口、全屏游戏、部分 UWP 应用——它们不返回 `HTCAPTION`，右键还是它们自己的行为。
- 管理员权限运行的窗口——普通权限进程没法向提权窗口发消息，判定拿不到结果，于是原样放行（安全的方向）。
- 卡死到完全不处理消息的窗口——它自己那份菜单也弹不出来，救急仍然靠 `Alt+F11`。

---

## 任务栏右键「结束任务」的稳定性

这一项不是本程序实现的，而是随包的 RustEndTask（`ret-host.exe`）在做：全局鼠标钩子 + UIA 找任务栏按钮 + 自绘菜单。

它能不能用，取决于**任务栏此刻归谁**：

- 归 `explorer.exe` → UIA 能枚举到按钮，菜单正常；
- 被 `topbar.exe` / `rust-explorer` 之类自绘外壳接管 → `Shell_TrayWnd` 尺寸为 0，UIA 找不到按钮，右键必然失效。

所以「有时候有、有时候没有」不是代码的随机 bug，而是任务栏归属变了。查当前归属：

```powershell
Get-Process explorer,topbar -ErrorAction SilentlyContinue | Select-Object Name,Id,StartTime
```

要它稳定，就把非原生外壳关掉并移出自启，让任务栏始终归 explorer。

RustEndTask 的卡死自动杀（freeze-guard）在安装时已被设成 `off`，理由：它用 `IsHungAppWindow` 判定，约 5 秒不泵消息就算「无响应」，既会漏掉「消息还在泵但业务死了」的真卡死，也会误杀正在读盘/编译的程序。本工具的原则是**只在你按下去的那一刻动手**。

---

## 源码与编译

单文件 `cpp\KillForeground.cpp`，约 700 行，只依赖 user32 / gdi32 / shell32 / psapi / advapi32。

```
cpp\build.bat
```

或手工：

```
g++ -std=c++17 -municode -mwindows -Os -s -static -Wall -Wextra
    -o KillForeground.exe KillForeground.cpp
    -luser32 -lgdi32 -lshell32 -lpsapi -ladvapi32
```

`-mwindows` 必须带，否则会当控制台程序弹黑框。MinGW-w64（GCC 11）与 MSVC 都能编。

改了 `--hotkey` / 白名单 / 后端逻辑之后，记得 `Stop-Process KillForeground` 再覆盖 `%LOCALAPPDATA%\KillForeground\KillForeground.exe`，然后重新启动，否则你测的还是旧进程。

---

## v2 相对 v1 的变化

- **自研杀进程后端**：不再调 `ret.exe` / `taskkill.exe`，单杀延迟 26 ms → 12 ms；
- **删掉 freeze-guard 相关的一切**：安装脚本不再开启它，反而主动设 `off`；
- **删掉定时器**：不再每 30 秒刷状态文件，也不再挂 trim 定时器；只在启动时调一次 `SetProcessWorkingSetSize` 把不用的页交还系统；
- **CLI 精简**：只留 `--kill-foreground` / `--kill-pid` / `--kill-all` / `--status` / `--send`，删掉 `--kill-name` / `--list-targets` / `--ret` / `--trim` / `--force`；
- **`--kill-all` 加闸门**：不带 `--yes` 直接返回 2，配 `--dry-run` 可先看清单；
- **托盘图标 + settings.ini**：热键不用写在注册表或命令行里，改文件即可；托盘双击杀前台，右键出菜单。

---

## 已知限制

- 非管理员账号杀不掉以其他用户身份运行、或以管理员权限提升运行的进程（返回「没能结束」而不是假装成功）。
- 杀全部会关掉当前会话里所有非白名单用户程序，**没有回收站**，靠的是 5 秒倒计时给你反悔的机会。
- 任务栏右键那一项受任务栏归属影响，见上一节。

## License

MIT，见 `LICENSE`。随包的 `vendor\RustEndTask` 同样为 MIT，版权归其原作者。