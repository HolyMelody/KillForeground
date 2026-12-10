# 结束前台程序（KillForeground）

按下 `Alt+F12`，**立刻结束当前前台窗口所属的进程树**。没有对话框、不需要点鼠标、不依赖任务栏。

按下 `Ctrl+Alt+Shift+Q`，**5 秒倒计时后关闭所有用户程序**（连托盘和后台一起），倒计时期间点「取消」或再按一次同键即可中止。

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
按下 Alt+F12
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

## 一键全关：`Ctrl+Alt+Shift+Q`

单杀解决「一个程序卡死」，全关解决「一堆窗口要清场」。全关是**不可撤销、无差别**的动作，所以它不会一按就执行：

```
按下 Ctrl+Alt+Shift+Q
      │
      ▼
右下角弹出倒计时条「即将关闭全部程序 · 5 秒」
      │
      ├─ 点「取消」 → 中止
      ├─ 再按一次 Ctrl+Alt+Shift+Q → 中止
      ├─ 关掉这个窗口（Alt+F4 等） → 当成取消，绝不执行
      │
      ▼ 5 秒走完
枚举目标 → 并发派发 ret kill --pid <PID> --tree --silent
      │
      ▼
提示条「已关闭 N 个程序」/「已关闭 N 个，失败 M 个」
```

### 什么会被关

判定写在 `CollectAllTargets()` 里，四道过滤：

| 过滤 | 作用 |
|---|---|
| 会话过滤 | 只处理当前登录会话，即服务（session 0）一律不动 |
| 名字白名单 | `whitelist.txt` 里的进程名跳过，默认包含本程序、豆包、Everything |
| 路径过滤 | `%SystemRoot%`、`WindowsApps` 下的进程一律跳过（系统组件、UWP 宿主） |
| 祖辈过滤 | 祖先链上出现外壳组件或白名单进程的，一律跳过——所以豆包拉起的 node / pwsh / file_utils_host 不会被误杀 |

另外两条收尾规则：

- **系统自带但属于用户应用的**（`notepad`、`mspaint`、`calc`、`snippingtool` 等）走 `InboxApps` 例外清单，会被一起关。
- 目标是「应用顶层」，其子进程由 `--tree` 连带，同一棵树不会被重复杀。

实测本机（2026-12-09）一次全关命中 9 个：`pythonw`、`bash`、`altair`、`prism`、`arke`、`vctip`、`node`、`deskpins`、`WinShun`；豆包及其沙箱子进程、`explorer`/`topbar`、输入法、Everything 全部保留。

### 白名单文件

```
%LOCALAPPDATA%\KillForeground\whitelist.txt
```

首次运行自动生成。两行语法：

```
# 按进程名（不含 .exe，大小写不敏感）
微信
# 按路径片段，挡掉整个目录
path:\AppData\Local\SomeApp\
```

改完**不需要重启程序**，下次触发自动重新读取。想「连自己一起关」，把 `结束前台程序` 那行删掉。

---

## 换台电脑怎么装：拷整个文件夹 → 双击 `一键安装.bat`

**这是一个完整包，不依赖任何在线下载。** RustEndTask（提供强制结束进程树的 `ret`、任务栏右键「结束任务」、卡死自动监控）已经放在 `vendor\RustEndTask\` 里，安装脚本直接从本地装，断网也装得完。

不需要管理员权限，不需要装 .NET 运行时（Win10/11 自带 4.x）。

**步骤一：把整个文件夹拷到新电脑**（或打包成 zip 发过去，解压后整套）

```
一键安装.bat
一键卸载.bat
结束前台程序-手动启动.bat
bin\结束前台程序.exe
vendor\RustEndTask\        ← ret.exe、ret-host.exe、install.ps1、LICENSE，约 2 MB
```

**步骤二：双击 `一键安装.bat`**

它会依次做六件事，并在屏幕上回报每一步：

```
[1/6] 关闭正在运行的旧实例...
[2/6] 复制程序到 C:\Users\<你>\AppData\Local\KillForeground
[3/6] 设置开机自启...            ← 注册表 Run 项 + 启动文件夹快捷方式
[4/6] 安装内置 RustEndTask...    ← 已装则跳过；没装就从 vendor 本地装，不联网
[5/6] 打开卡死自动监控...         ← freeze-guard 设为 auto-kill，10 秒无响应自动倒计时
[6/6] 启动...                   ← 右下角闪一条提示，告诉你生效的键
```

`[4/6]`+`[5/6]` 这两步是给「被动兜底」用的，分工是这样：

| | 谁提供 | 管什么 |
|---|---|---|
| 手动单杀 `Alt+F12` | 本程序 | 前台窗口对应的程序，窗口消息泵死了也能杀（不发消息，直接取 PID 杀进程树） |
| 手动全关 `Ctrl+Alt+Shift+Q` | 本程序 | 5 秒倒计时后关掉所有用户程序，可取消 |
| 被动 `freeze-guard` | RustEndTask | 程序无响应 10 秒自动倒计时 5 秒杀掉，人不在电脑前也兜得住 |

两者互补而不是重复：热键在「卡到界面完全动不了」时最可靠，但需要有人按；`freeze-guard` 能无人值守，但它判断的是「无响应」，对「没卡死但已经没法操作」的情况不触发。装完随时可以重跑本脚本，配置是幂等的，不会叠加。

装完就能用，不用重启。**卸载**双击 `一键卸载.bat`：停进程、删自启项、删快捷方式、删程序目录，最后问一句要不要连 RustEndTask 一起移除（选 N 则任务栏右键「结束任务」继续保留）。

**可能遇到的三件事**

1. **SmartScreen 报“Windows 已保护你的电脑”**：exe 没有代码签名，点「更多信息」→「仍要运行」。要么就在文件属性里勾「解除锁定」。`ret.exe`、`ret-host.exe` 同样会被拦，三个都要放行。
2. **杀软拦复制**：安装脚本会明确报「复制失败」，把文件夹加进信任后重跑。
3. **按了没反应**：先看日志 `%LOCALAPPDATA%\KillForeground\killfg.log`。没有 `start` 行 = 没起来（双击手动启动 bat）；有 `hotkey busy` = 键被别的程序占了。RustEndTask 装失败的话看 `%TEMP%\kf_ret_install.log`，此时手动热键仍然可用（自动退回系统 `taskkill`）。

**在新电脑上要改白名单**：`%LOCALAPPDATA%\KillForeground\whitelist.txt`，首次运行自动生成，改完不用重启。

---

## 安装（手动，给想自己控制的人）

### 内置的 RustEndTask（不用单独装）

本程序自己不实现杀进程逻辑，是 RustEndTask 的一层「快触发外壳」。RustEndTask `v0.2.1` 的原版发行文件已放在 `vendor\RustEndTask\`（与官方 archive 逐字节一致，SHA-256 见同目录 `VERSION.txt`），安装脚本会从本地装：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\vendor\RustEndTask\install.ps1
```

这条命令只做一件事：把本地这两个 exe 拷到 `%LOCALAPPDATA%\RustEndTask\bin`、注册开机自启与 PATH、启动 `ret-host`。**不访问网络**（只有本目录找不到 exe 时它才会去 GitHub 下载，我们这里一定找得到）。

确认可用：`ret status` 应输出 `state=Running ready=true lang=zh-Hans label="结束任务"`。

装了它顺带得到两个能力，和本程序无关但白给：任务栏右键菜单里的「结束任务」，以及任务栏中键点程序图标直接关。

若想把 `ret.exe` 放在别处，启动本程序时用 `--ret <路径>` 指定。

**不想用 RustEndTask？** 装完删掉 `%LOCALAPPDATA%\RustEndTask` 也行：本程序启动时检测 `ret.exe` 是否存在，不存在就自动改用系统自带的 `taskkill /F /T /PID`，功能等价（都能整棵树），差别只是错误信息没那么细、也挡不住受保护进程。启动日志里会记一行 `backend=ret` 或 `backend=taskkill`。

也可以把 `--ret` 指向任何形如 `prog kill --pid <PID> --tree --silent`、成功返回 0 的命令行工具。

**这套东西怎么发给别人？**

整个文件夹打包发过去（zip 约 1 MB 出头），对方解压双击 `一键安装.bat` 就完事，全程离线。

仓库体积的说明：`vendor\RustEndTask\` 里两个 exe 加起来约 2 MB。如果你 fork 后只想要源码，可以不接受这部分（删掉 vendor 目录），程序会自动退回 `taskkill`，功能不受影响，只是少了卡死自动监控。

### 部署本程序

```powershell
# 放到固定目录
$dir = "$env:LOCALAPPDATA\KillForeground"
New-Item -ItemType Directory -Force -Path $dir | Out-Null
Copy-Item ".\bin\结束前台程序.exe" $dir

# 开机自启（当前用户，无需管理员）
$exe = Join-Path $dir "结束前台程序.exe"
Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run" `
                 -Name "结束前台程序" -Value "`"$exe`" --hotkey Alt+F12 --all-hotkey Ctrl+Alt+Shift+Q --announce"
```

立即启动（不必等重启）：

```powershell
Start-Process "$env:LOCALAPPDATA\KillForeground\结束前台程序.exe" -ArgumentList "--hotkey","Ctrl+Alt+K"
```

卸载：删掉 `Run` 项里的 `结束前台程序`，结束进程，删除 `%LOCALAPPDATA%\KillForeground` 目录。

### 手动启动：`结束前台程序-手动启动.bat`

自启万一没生效（被任务管理器禁用、被安全软件拦下），双击这个脚本即可：

```
结束前台程序-手动启动.bat
```

它会做四件事：检查程序是否已在运行（在跑就不重复启动）、按候选链启动、回显当前生效的热键、把日志最后 8 行打印出来。建议把它拖到桌面，方便随时点。

脚本里的所有路径都是 `%LOCALAPPDATA%` 绝对路径，所以**放在任何位置都能用**，复制、移动、拖到桌面都不影响。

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
| `--hotkey "A;B;C"` | 单杀热键候选链，**用分号分隔，取第一个没被占用的**。默认 `Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K`。修饰键可用 `Ctrl` `Alt` `Shift` `Win`，主键支持字母、数字、`F1`–`F24`、`Pause` |
| `--all-hotkey "A;B"` | 全关热键候选链，默认 `Ctrl+Alt+Shift+Q;Ctrl+Alt+Q` |
| `--announce` | 启动绑定成功后弹提示条，告诉你当前生效的是哪两个键 |
| `--ask` | 单杀恢复「确认框」模式：先弹出**强制置顶**的确认框（`MB_TOPMOST｜MB_SETFOREGROUND`），点「是」才杀。默认关闭 |
| `--ret <路径>` | 指定 `ret.exe` 位置，默认 `%LOCALAPPDATA%\RustEndTask\bin\ret.exe` |
| `--list-all` | **不杀**，只把当前全关会命中的目标写进 `%TEMP%\killfg_list.txt` 并退出。改完规则先用它验证 |
| `--all-only <名字>` | 调试用：全关只针对指定进程名（逗号分隔），且不套祖辈过滤 |
| `--no-trim` | 关掉空闲工作集修剪，进程保持 ~29 MB 工作集不再交还系统（见「性能」） |
| `--test-all` | 调试用：启动 2 秒后自动走一次全关流程（含倒计时），用来验证倒计时条与取消 |
| `--test-kill` | 调试用：启动 2 秒后自动走一次单杀流程（取当时的前台窗口），用来验证单杀链路 |
| `--selftest` | 只尝试绑定候选链，把结果写入 `%TEMP%\killfg_selftest.txt`（形如 `register_ok Alt+F12 \| all=Ctrl+Alt+Shift+Q`）后退出。用于排查「按了没反应」 |

### 热键怎么选才不会撞车

先说清楚一件事：**Windows 上不存在"绝对唯一"的组合键**。全系统热键靠 `RegisterHotKey` 抢占，谁先注册谁得到；而有些程序（输入法、截图工具、录屏）用的是底层键盘钩子，**不注册也能截走你的按键**，这种情况下 `RegisterHotKey` 依然返回成功，但按下去实际被它吃掉。

所以"彻底唯一"不是靠猜，靠三件事：

1. **先探测**。用 `--selftest` 逐个试，返回 `register_ok` 才说明这一层没被别人占：

   ```powershell
   $exe = "$env:LOCALAPPDATA\KillForeground\结束前台程序.exe"
   foreach ($k in 'Alt+F12','Ctrl+Alt+Shift+F12','Ctrl+Alt+K','Ctrl+Alt+F12') {
       Remove-Item "$env:TEMP\killfg_selftest.txt" -ErrorAction SilentlyContinue
       & $exe --hotkey $k --selftest
       "$k => " + (Get-Content "$env:TEMP\killfg_selftest.txt")
   }
   ```

   实测本机（2026-12-09）：`Alt+F12`、`Ctrl+Alt+Shift+F12`、`Ctrl+Alt+K`、`Ctrl+Shift+K`、`Win+Alt+K`、`Pause` 全部 `register_ok`；**`Ctrl+Alt+F12` 已被别的程序占用**。

2. **用候选链兜底**。写一串候选，程序开机时从前往后试，第一个成功的就用；全失败则每 5 秒重试一次，最多重试 3 分钟（开机瞬间别的程序可能还没释放按键）。

3. **低碰撞优先**。按被占用概率从低到高排：

   | 组合 | 说明 |
   |---|---|
   | 三修饰键（如 `Ctrl+Alt+Shift+F12`） | 几乎没人用，代价是按着别扭 |
   | `Alt+F12`、`F7`、`Pause` | 两键/一键，冲突很少，适合日常 |
   | `Ctrl+Alt+K` / `Ctrl+Alt+X` 一类 | 中文输入法、语音输入、截图工具常抢，**不建议** |
   | `Ctrl+K`、`Alt+K` 这类两键 | 会被浏览器地址栏、VS Code 命令面板、Office 插入链接抢走，**别用** |
   | `F12` 单键 | 会被浏览器开发者工具抢走，**别用** |

换键只需改自启项里的参数，例如只留 `Alt+F12`：

```powershell
$exe = "$env:LOCALAPPDATA\KillForeground\结束前台程序.exe"
Set-ItemProperty -Path "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run" `
                 -Name "结束前台程序" -Value "`"$exe`" --hotkey Alt+F12 --announce"
Stop-Process -Name 结束前台程序 -ErrorAction SilentlyContinue
Start-Process $exe -ArgumentList "--hotkey","Alt+F12","--announce"
```

### 开机自启为什么可能"失效"

Windows 的 `Run` 项不保证一定执行：启动项被任务管理器禁用、启动瞬间热键被别的程序抢走、进程被安全软件拦下，都会表现为"重启后按键没反应"。

所以这里做了**双保险**：

- 注册表 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`；
- 启动文件夹快捷方式 `%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\结束前台程序.lnk`。

两个入口都指向同一个 exe，靠互斥体保证只跑一个实例，重复启动的那个静默退出。

### 排查：日志在哪

所有启动、绑定、结束、失败都写进：

```
%LOCALAPPDATA%\KillForeground\killfg.log
```

典型内容：

```
2026-12-09 19:20:24  start: pid=15956 candidates=Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K
2026-12-09 19:20:24  hotkey bound: Alt+F12
2026-12-09 19:20:42  killed: notepad pid=10128 title=无标题 - 记事本
```

按键没反应时，先看这个文件：**没有 `start` 行 = 程序没起来**（自启问题）；**有 `hotkey busy` 且没有 `bound` = 键被占了**（换键）；**有 `killed` 但你没看到效果 = 命中了屏蔽名单或目标进程已退出**。日志超过 1 MB 会自删重建。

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
- `reshell` / `imewatchdog` / `parfait_crash_handler`：第三方 shell 启动器与输入法看护，杀了任务栏或输入法会残。
- `结束前台程序`：自己。

需要增删改 `KillForeground.cs` 顶部的 `Shield` 集合，重新编译即可。全关另有一张 `ProtectedTree`（外壳组件及其子孙一律不动）和一张 `InboxApps`（系统自带但算「用户应用」的放开名单，如记事本、画图），同样在源码顶部。

---

## C++ 版（`cpp\`）：给老机器用的那一份

主版本是 C#，跑在 .NET 4.x 上，私有提交 23.5 MB。老机器（2–4 GB 内存、或者提交量吃紧）上这个数不好看，所以另做了一份纯 Win32 的 C++ 版：功能对齐，依赖为零。

**实测对比**（同机，Windows 10 22H2 / 19045.6466）：

| 指标 | C# 版 | C++ 版 |
|---|---|---|
| 任务管理器「内存」列 | 0.8 MB（空闲修剪后） | **1.6 MB**（不修剪） |
| 私有提交 | 23.5 MB | **2.5 MB** |
| 工作集 | 1.8 MB（修剪后） | 8.3 MB |
| exe 体积 | 25 KB（另需 .NET） | **266 KB**（静态链接，无依赖） |
| 线程 / 句柄 | 9 / ~250 | 8 / 117 |
| 空闲 CPU | 0 | 0（10 秒采样 0 ms） |
| 依赖 | .NET Framework 4.x | 无，Win7 起都能跑 |

两列的关系要说清：C# 版靠 `EmptyWorkingSet` 把物理内存"交还"了，所以任务管理器那列更好看，但**私有提交仍然是 23.5 MB**，这些页随时会被读回来；C++ 版没有修剪，2.5 MB 就是真实占用，不存在"冷启动要多读 20 MB"的问题。真正在内存吃紧的机器上，差的是这一列。

**功能对照**

| 能力 | C# 版 | C++ 版 |
|---|---|---|
| 单杀前台程序（热键候选链 + 被占重试） | 有 | 有 |
| 一键全关 + 5 秒倒计时（三种取消方式） | 有 | 有 |
| 命令行接口（`--kill-pid` / `--kill-name` / `--status` / `--send` / `--json` / `--dry-run`） | 无 | **有** |
| 置顶提示条（不抢焦点、不进 Alt+Tab） | 有 | 有 |
| 白名单文件（`whitelist.txt`，名字 + `path:` 片段） | 有 | 有 |
| 日志 / 单实例 / `--announce` / `--list-all` / `--ret` | 有 | 有 |
| 杀进程后端 `ret` 优先、`taskkill` 兜底 | 有 | 有 |
| `--ask`（先弹确认框）/ `--selftest` / `--test-kill` / `--all-only` | 有 | **没有**（调试用，日常不需要） |
| 空闲工作集修剪 | 默认开 | 默认关，加 `--trim` 才开（见下） |
| 默认单杀键 | `Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K` | `Alt+F11;Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K` |

两个版本用**同一个互斥体名**，所以不会同时跑起来抢热键；日志和白名单也共用 `%LOCALAPPDATA%\KillForeground\`。

### C++ 版的工作集修剪：为什么默认关

C# 版把修剪当默认行为，因为它不修就是 29 MB，太难看。C++ 版不修也只有 8 MB，所以默认关。要不要开，取决于你在不在乎那 7 MB 物理内存：

| | 不修剪（默认） | `--trim` |
|---|---|---|
| 工作集 | 8.1 MB | **0.97 MB** |
| 私有提交 | 2.4 MB | 2.2 MB |
| 杀进程耗时（扣掉按键本身的 240 ms） | 26 ms（19/24/36） | 27 ms（**35**/21/26） |
| 第一次按键的代价 | — | 约 +9 ms（要把页读回来） |

`35 ms` 是修剪后第一击的冷启动值，后面两击回到 21/26 ms，说明多出来的就是把约 7 MB 页从系统缓存读回内存的时间。杀完之后工作集自己涨回 3.5 MB，下次空闲 60 秒再降下去。

**结论**：机械硬盘的老机器上这个冷启动会明显更贵（换页要真读盘，这里是 SSD 才 9 ms，机械盘可能几十毫秒，未实测）。所以在 4 GB 内存、SSD 的机器上开 `--trim` 划算；机械盘机器建议不开——省 7 MB 换第一击变慢不划算。

开的方式：命令行加 `--trim`，或者改注册表 Run 项为

```
"C:\Users\<你>\AppData\Local\KillForeground\KillForeground.exe" --trim --announce
```

### 关于 Alt+F12

本机实测到一个坑：`Alt+F12` 被某个键盘钩子吃掉了——`RegisterHotKey` **注册成功**，日志也写 `hotkey bound`，但按下去永远收不到 `WM_HOTKEY`。这类"钩子吞键"和"热键被占"是两回事，代码里没法用 `RegisterHotKey` 的返回值检测出来。

更麻烦的是"只绑第一个能注册的键"这个做法本身有个陷阱：首选键被吞时，它注册成功（所以不会去试后面的候选），但永远收不到消息（所以也用不了），整条候选链等于白设。所以现在改成**把候选链上所有键同时注册**，每个键各占一个 id（`0x4B50`–`0x4B57` 给单杀、`0x4B60`–`0x4B67` 给全关），谁的 `WM_HOTKEY` 到了都执行。本机实测启动日志：

```
hotkey bound: Alt+F11 (id=19280)
hotkey bound: Alt+F12 (id=19281)
hotkey bound: Ctrl+Alt+Shift+F12 (id=19282)
hotkey bound: Ctrl+Alt+K (id=19283)
hotkey bound: Ctrl+Alt+Shift+Q (id=19296)
hotkey bound: Ctrl+Alt+Q (id=19297)
```

也就是说 `Alt+F11` 按不动的时候，`Ctrl+Alt+K` 一样能用，不必改配置。

**按了没反应怎么查**：日志里现在多了一行 `hotkey fired: single`，见下判断——

| 日志表现 | 含义 | 怎么办 |
|---|---|---|
| 有 `hotkey fired` 紧跟 `kill FAILED` | 按键到了，杀不动 | 目标是管理员程序，用管理员身份运行本程序 |
| 有 `hotkey fired` 和 `kill: foreground is self` | 前台就是本程序 | 换个窗口再按 |
| 连 `hotkey fired` 都没有 | 按键被前台程序的钩子吞了 | 换候选键（`Alt+F12` / `Ctrl+Alt+K`） |

要自定义，`--hotkey "A;B;C"` 整条链都注册，以分号分隔：

```
KillForeground.exe --hotkey "Alt+F11;Ctrl+Alt+K"
```

**编译**

双击 `cpp\build.bat`，它会自己找 `g++`（先试 `E:\app\MinGW\bin`、`C:\msys64\mingw64\bin`、`C:\MinGW\bin`，再试 PATH）：

```
g++ -std=c++17 -municode -mwindows -Os -s -static -Wall ^
    -o KillForeground.exe KillForeground.cpp ^
    -luser32 -lgdi32 -lshell32 -lpsapi -ladvapi32
```

`-mwindows` 不能省，否则它会当控制台程序编译，运行时弹一个黑框。

**安装**

双击 `cpp\一键安装-C++版.bat`：复制到 `%LOCALAPPDATA%\KillForeground\KillForeground.exe`、设开机自启（同时删掉 C# 版的旧自启项，避免两份抢同一个热键）、缺 RustEndTask 就从 `vendor\` 装、打开 `freeze-guard`、启动。卸载用仓库根目录的 `一键卸载.bat`，两份一起清。

**实现上踩到的两个坑**（留给以后改的人）

- 某些环境（远程桌面/缩放）会让 `CreateWindow` 的尺寸被额外缩放，`GetWindowRect` 却按另一个坐标系回报。所以 `ForceSize()` 是先建窗、量实际值、按比例反推再设一次，而不是直接信请求值。
- 倒计时窗可能正好弹在鼠标指针下方，Windows 会把"窗口出现在指针下"当成一次点击。所以取消判定改成 `WM_LBUTTONUP`，且窗口显示满 400 ms 之后才认。

---

## 命令行接口（给别的程序调用）

程序本身是个 GUI 进程（`-mwindows`），但带一整套命令行接口，任何语言都能调。分两类：

- **自己执行型**：进程启动、干完活、退出，返回退出码。不依赖常驻实例，也不需要它先跑着。
- **投递型 `--send`**：找到常驻实例，用 `PostMessage` 让它走热键那条路（带倒计时窗、带提示条）。适合"想让用户看见将要发生什么"的场景。

| 命令 | 作用 | 成功退出码 |
|---|---|---|
| `--kill-foreground` | 结束当前前台窗口所属进程 | 0 |
| `--kill-pid 1234[,5678]` | 结束指定 PID，逗号分隔或重复该参数 | 0 |
| `--kill-name notepad[,calc]` | 结束同名进程，`.exe` 可省，大小写无关 | 0 |
| `--kill-all --yes` | 立即结束所有可关闭的用户程序（不倒数） | 0 |
| `--list-targets` | 列出 `--kill-all` 会命中哪些进程 | 0 |
| `--status` | 常驻实例状态：PID、后端、两个热键、修剪开关、目标数 | 0 |
| `--send kill-all` / `kill-foreground` / `cancel` | 让常驻实例按热键流程走 | 0 |

公共开关：`--json`（UTF-8、英文键，给程序解析）、`--quiet`（不输出，只看退出码）、`--dry-run`（只列会命中谁，不真杀）、`--force`（显式指定目标时跳过保护名单，慎用）。

**退出码**：`0` 全部成功 / `1` 有失败 / `2` 参数错误 / `3` 没有目标 / `4` 常驻实例没在跑（只对 `--status`、`--send` 有意义）。

`--kill-all` 必须带 `--yes`，不带就返回 2 并提示。这是故意的：一个能被别的程序调用的"关掉一切"接口，没有这道闸门迟早会误触发。想先确认命中范围就用

```
KillForeground.exe --kill-all --dry-run --json
```

```json
{"action":"kill-all","ok":true,"dry_run":true,"killed":4,"failed":0,
 "targets":[{"pid":6436,"name":"notepad.exe","ok":true}]}
```

真杀的输出形状一样，只是 `dry_run` 变 `false`、`killed/failed` 是实际结果。

### 四种语言怎么调

PowerShell：

```powershell
$p = Start-Process KillForeground.exe -ArgumentList '--kill-name','notepad','--json' `
       -Wait -PassThru -NoNewWindow -RedirectStandardOutput "$env:TEMP\kf.json"
Get-Content "$env:TEMP\kf.json" | ConvertFrom-Json
if ($p.ExitCode -eq 0) { '杀了' }
```

Python：

```python
import subprocess, json
r = subprocess.run([r"C:\Users\你\AppData\Local\KillForeground\KillForeground.exe",
                    "--kill-pid", str(pid), "--json"],
                   capture_output=True, text=True, encoding="utf-8", timeout=15)
print(r.returncode, json.loads(r.stdout))
```

C#：

```csharp
var psi = new ProcessStartInfo(exe, "--kill-foreground --json") {
    RedirectStandardOutput = true, UseShellExecute = false,
    StandardOutputEncoding = Encoding.UTF8, CreateNoWindow = true
};
using var p = Process.Start(psi)!;
string json = p.StandardOutput.ReadToEnd();
p.WaitForExit();
bool ok = p.ExitCode == 0;
```

AutoHotkey v2：

```autohotkey
RunWait '"C:\Users\你\AppData\Local\KillForeground\KillForeground.exe" --kill-foreground --quiet',, "Hide"
if (A_LastError = 0)  ; 更可靠的是用 RunWait 的退出码
    MsgBox "已结束"
```

### 直接发窗口消息（不用起新进程，最省）

常驻实例的主窗口类名 `KillFgMain`、标题 `KillForeground`。三个消息：

| 消息 | 值 | 作用 |
|---|---|---|
| `WM_KF_KILL_ALL` | `WM_APP + 1` | 开始 5 秒倒计时关全部（同全关热键） |
| `WM_KF_CANCEL` | `WM_APP + 2` | 取消倒计时 |
| `WM_KF_KILL_FOREGROUND` | `WM_APP + 3` | 结束前台程序（同单杀热键） |

```csharp
IntPtr h = FindWindow("KillFgMain", "KillForeground");
if (h != IntPtr.Zero) PostMessage(h, 0x8000 + 1, IntPtr.Zero, IntPtr.Zero);
```

好处是不开新进程、不占额外内存；代价是没有返回值，只能看日志或 `--status`。

### `status.txt`

常驻实例启动时和每 30 秒把自身状态写一份到 `%LOCALAPPDATA%\KillForeground\status.txt`，键值对格式：

```
pid=9048
backend=ret
single_hotkey=Alt+F11
all_hotkey=Ctrl+Alt+Shift+Q
trim=1
started=2026-12-09 23:13:15
```

别的程序想显示"守护是否在跑、热键是什么"，读这个文件比窗口枚举稳。

### 白名单是热加载的

`whitelist.txt` 里 `#` 开头是注释。C++ 版每次重算目标（每次全关、每次 `--list-targets`）都会重读一遍，改完存盘就生效，不用重启。

---

## 性能

### 常驻开销

实测环境 Windows 10 22H2 / 19045.6466，64 位，进程常驻空闲 1 分钟以上：

| 指标 | 数值 |
|---|---|
| 任务管理器「内存」列（私有工作集） | **0.7–0.8 MB** |
| 工作集 | 1.6–1.8 MB |
| 私有提交（真实占用） | 23.5 MB |
| 线程 | 9 |
| 句柄 | 约 250 |
| 空闲 CPU | 0（60 秒采样 0 ms） |
| 键盘/鼠标钩子 | 无 |
| 轮询 | 无 |
| 网络访问 | 无 |

**那个 23.5 MB 私有提交是怎么回事？** 它是 .NET 进程的底数，不是本程序攒出来的。同一台机器上用 `csc` 编了几个最小程序对照：

| 程序 | 工作集 | 私有提交 |
|---|---|---|
| 空控制台，什么都不做 | 12.7 MB | 9.7 MB |
| 纯 Win32 消息循环（`GetMessage` 转圈，不引 WinForms） | 12.6 MB | 9.8 MB |
| 一个空 WinForms 窗体 | 18.3 MB | 21.4 MB |
| **本程序（未修剪）** | 29.4 MB | 23.4 MB |

也就是说去掉 WinForms 只能从 23.4 降到 9.8 左右，真正的底数在 CLR 本身。

### 工作集修剪

程序启动后 1.5 秒、以及每次空闲 60 秒后，会调一次 `EmptyWorkingSet` 把自己「正在用的物理内存」交还系统。效果：任务管理器那一列从 29.4 MB 掉到 0.7 MB。

需要说清它是**换页**而不是释放：私有提交 23.5 MB 仍然计入系统提交量，只是这些页不再占物理内存，下一次按热键时会被重新读回内存（SSD 上几毫秒，按一次就回来）。对一台 16 GB 的机器，省下 29 MB 物理内存的实际收益几乎可以忽略；它的价值在于**任务管理器里看着不刺眼**——一个常驻小工具常年挂 30 MB，很容易让人怀疑它在偷跑什么。

不想要这个行为，加 `--no-trim` 启动即可，工作集回到 29 MB 左右。

### 杀进程本身有多快

同一台机器上各杀 5 次记事本，取均值：

| 后端 | 单次耗时 |
|---|---|
| `ret kill --tree`（RustEndTask） | 110 ms（101–136） |
| `taskkill /F /T`（系统自带） | 251 ms（204–394） |

`taskkill` 慢一倍多，但对「卡死了、我就要它消失」这个场景，250 ms 和 110 ms 体感上没有区别。所以没装 RustEndTask 时用兜底后端完全够用。

### RustEndTask 常驻进程自己的开销

它有一个 `ret-host.exe` 常驻（托盘图标 + freeze-guard 服务）：工作集 14 MB、私有提交 2.8 MB、5 线程、240 句柄，空闲 10 秒 CPU 0 ms；开机 81 分钟累计 CPU 12.58 秒，平均 0.26%。

**关键一点：它不是杀进程的中间商。** 把 `ret-host` 强杀之后 `ret kill` 依然成功（`ret status` 报 `state=Stopped`，记事本照样被杀）。`ret kill` 是 `ret.exe` 自己的命令行执行，host 只负责托盘和自动监控。所以「中间商占内存」这个担心可以放下：host 是给 freeze-guard 用的，你本来就要它。

### 能不能用 C++ / Rust 重写，把内存压到 1–2 MB

能。原生程序做同样的事只要一个 `RegisterHotKey` + 消息循环，量级在 **2–4 MB**（预估，未实测），比现在低一个数量级。

但代价：本机现在没有 MSVC 编译器（`cl`/`clang` 都没有，Rust 的 msvc 工具链缺 `link.exe`），只有 MinGW 的 `gcc`。真要改，等于把 300 行的 C# 重写成 C++ 并重做托盘、Toast、倒计时窗口那一套 Win32 调用，代码量翻倍，而收益是省 20 MB 物理内存、杀掉速度从 110 ms 变成几十 ms——两个都不影响使用体验。所以当前版本留在 C#；如果你确实要在老旧 4 GB 机器上常驻，再说。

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
- **杀进程后端是可替换的**：优先用 RustEndTask 的 `ret kill`，没装则退回系统 `taskkill /F /T`，本程序只负责「取 PID + 派发」。
- **全关是批量、不可撤销的**。5 秒倒计时是唯一的缓冲，误触了就在倒计时里取消。
- **全关会丢未保存内容**，包括正上传到一半的同步盘、正在跑的编译进程（`cargo`、`rustc` 一类被算作「后台程序」）。重要任务进行中别按。
- **全关不杀系统进程**，也杀不了：系统保护进程（`System`、`winlogon`、`csrss`）由 RustEndTask 直接拒绝，日志里会看到 `refused to terminate protected process(es)`；提权进程在普通权限下会失败。
- **托盘程序的父进程若是计划任务**（`svchost`），按祖辈规则仍会被关；但若它被白名单路径挡住，就会留下。
- **单实例**：同名互斥体，重复启动会自动退出（自检模式下报告 `already_running`）。
- 杀进程是**强制、无保存**的。有未保存内容的应用（Word、编辑器）也会直接丢数据——这是设计上接受的代价，因为它的使用场景就是「已经卡死、救不回来了」。

---

## 许可

本程序：MIT License，见 `LICENSE`。

`vendor\RustEndTask\` 内是 [RustEndTask](https://github.com/yebisu0529-ship-it/RustEndTask) v0.2.1 的原版发行文件，同样 MIT，版权归 `Copyright (c) 2026 RustEndTask Contributors`，原许可文本随文件保留在 `vendor\RustEndTask\LICENSE`。未做任何二进制修改，SHA-256 见 `vendor\RustEndTask\VERSION.txt`。

## 致谢

- [RustEndTask](https://github.com/yebisu0529-ship-it/RustEndTask) —— 提供强制结束进程树的 `ret` 命令行、任务栏右键「结束任务」与 freeze-guard 自动监控（MIT）。
