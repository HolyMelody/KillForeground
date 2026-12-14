# KillForeground

按一下，把当前这个程序**连同它没关干净的后台进程**一起结束掉。Windows 10 / 11，纯 Win32 C++，单文件 310 KB，不需要管理员权限，不注入别人的进程，不装键盘鼠标钩子，不轮询。

常驻时私有工作集约 **0.8 MB**，合计工作集约 3.7 MB（其中大头是 user32/gdi32 这些共享页），7 个线程，空闲 CPU 为 0。

---

## 一、三种动作

| 动作 | 默认键 | 关掉什么 | 典型场景 |
|---|---|---|---|
| 关前台 | `Alt+F11` | 前台窗口所属进程 + 它的全部后代 | 某个程序卡死、点了叉没反应 |
| 关同族 | `Ctrl+Alt+Shift+F11` | 同一个 exe 路径的**所有实例** + 各自后代 | 浏览器开了十几个进程、微信/Electron 程序一堆子进程 |
| 关全部 | `Ctrl+Alt+Shift+Q` | 所有**有可见窗口**的用户程序 + 各自后代；后台常驻不动 | 下班、开会投屏、跑分前清场 |

「关全部」还有一个深度档（`--kill-all --deep` 或托盘菜单「深度清理」）：连没有窗口的后台进程一起关，只留系统、shell、输入法、安全软件和名单里的东西。

三个动作都走同一条执行链：**先礼后兵 → 叶到根 → 复检防复活 → 诚实计数**。

- 先礼：对带可见窗口的目标先发 `WM_CLOSE`，给 700 ms 让它自己保存退出。
- 叶到根：先结束子进程再结束父进程，父进程就没机会把子进程重新拉起来。
- 复检：两轮重扫，被拉起来的再压一次。
- 诚实计数：最后以「现在还活着没有」统计，不以「发过多少次终止请求」统计。

---

## 二、什么不动

保护不是一张名字清单，而是一组**属性判据**。名字清单只作为额外一层，随时可以改。

| 判据 | 说明 |
|---|---|
| 会话不同 | 属于其它登录会话的进程 |
| 系统目录 + 无窗口 | 映像在 `%SystemRoot%` 下**且**没有可见窗口；有窗口的（记事本、画图、任务管理器）照杀 |
| shell | 桌面、任务栏、`Progman`/`WorkerW` 这些窗口的宿主 |
| 读不到路径 + 无窗口 | `OpenProcess` 拿不到映像路径又没有可见窗口（提权或系统侧进程）—— 不动；有窗口的放行，杀不动就如实报「权限不足」 |
| UWP | 令牌带 AppContainer 标记的真 UWP，交给系统卸载更稳。**不能只看路径**：商店分发的常规桌面程序也装在 `\WindowsApps\` 下，按路径判会把它们一起拒掉 |
| 自己 | 本工具自身、同目录、`System`/`Registry`/`Memory Compression` |
| 名单 | 见下一节 |

本机同一时刻的判据分布（377 个进程，2026-12-14 现版判据）：可杀 140、系统目录且无窗口 87、读不到路径且无窗口 134、shell 5、UWP 5、自身 4、内核 2；名单为空，故名单项为 0。旧版判据（按 `\WindowsApps\` 路径判 UWP、系统目录一律不动）下同样 283 个进程里只有 32 个可杀。

**保护不继承。** 曾经试过「父进程受保护则子进程也受保护」，结果 `services.exe`、`explorer.exe` 这类进程拉起半台机器，293 个进程里 268 个被标成受保护，工具等于废掉。现在只看进程自己的属性。

---

## 三、名单：两级 + 通配

`%LOCALAPPDATA%\KillForeground\` 下有两个文件：

- `whitelist.default.txt` —— 随包默认。带版本号，升级时整份换新。
- `whitelist.txt` —— 用户自己加的，升级不动。

**默认名单是空的**（`; ver=3`，2026-12-14 起）。安全底线由内置判据承担，名单只用来放你自己「就是不想关」的程序——预置名单的唯一效果是把工具变成"什么都关不掉"，所以不再预置。

想保护谁就写一行：

```
doubao                ; 进程名，.exe 可省，不分大小写
NotchMon*             ; 支持 * 和 ? 通配
path:\doubao\         ; 路径片段，映像路径里含这段就保护
```

名单改完在托盘菜单点「重新读取设置」，不用重启。

---

## 四、热键

每个动作注册的是一条**候选链**，整条链同时注册，不是「失败才换下一个」：

```
single_hotkey=Alt+F11;Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K
family_hotkey=Ctrl+Alt+Shift+F11;Ctrl+Shift+F11
all_hotkey=Ctrl+Alt+Shift+Q;Ctrl+Alt+Q
```

原因：`RegisterHotKey` 返回成功只代表键位被系统留给了本程序，不代表按键一定送得到。输入法、录屏、显卡驱动的键盘钩子会吞消息（本机 `Alt+F12` 就是注册成功但 `WM_HOTKEY` 永不投递）。整链注册后，任意一个能用就够。

有候选被别的程序占用时，启动会写日志并在 5 秒后重试，最多几轮，不会死等。

---

## 五、托盘、倒计时与提示

托盘图标自己画，不依赖外部 `.ico`；explorer 重启后靠 `TaskbarCreated` 消息自动贴回去。菜单：结束前台 / 结束同族 / 关闭全部 / 深度清理 / 重新读取设置 / 打开设置文件 / 打开名单 / 打开日志 / 退出。

「关闭全部」和「深度清理」先弹一个 5 秒倒计时的窗口，写着「N 秒后关闭 M 个程序」。取消方式三种：点这个窗口、再按一次同一个热键、命令行 `--send cancel`。倒计时秒数可改（`countdown_sec`，2–60）。

每次动作结束弹一条结果提示：`关闭全部：关闭 14 个进程，压掉复活 1，受保护 2，权限不足 0`。被保护的目标单列，不混进「失败」。

---

## 六、命令行

```
KillForeground.exe --kill-foreground            结束前台程序，连它的后代
KillForeground.exe --kill-family --yes          结束同一 exe 路径的全部实例
KillForeground.exe --kill-pid 1234,5678 --yes   结束指定 PID，连后代
KillForeground.exe --kill-all --yes             关闭全部可见程序
KillForeground.exe --kill-all --deep --yes      深度清理（含后台）
KillForeground.exe --status                     常驻状态与可关目标数
KillForeground.exe --send kill-all|cancel|...    让常驻实例干活
KillForeground.exe --set-hotkey "Alt+F11;Alt+F12"   改键并立即生效
KillForeground.exe --set-family-hotkey "..." / --set-all-hotkey "..."
KillForeground.exe --reload / --quit
```

公共开关：`--dry-run` 只列不杀、`--json` 结构化输出、`--quiet` 只留退出码。

退出码：`0` 成功 / `1` 有残留或权限不足 / `2` 参数错 / `3` 没目标 / `4` 常驻没在跑 / `5` 命中保护，未执行。

`--dry-run` 输出每行 `WOULD <pid> <名字>`，末尾一行汇总。命中保护的目标标 `SKIP` 并给出原因，例如：

```
已拒绝：explorer.exe —— 桌面 / 任务栏，关掉就什么都没有了
SKIP	18752	explorer.exe
kill-family: 目标 1 个进程，关闭 0，受保护 1，权限不足 0，压掉复活 0，仍存活 0
```

---

## 七、实测

同一台机器（Windows 10 22H2 19045.6466，约 285 个进程，6 个带可见窗口的程序）现场数据：

| 项目 | 数值 |
|---|---|
| 可执行文件 | 310 KB（317,952 B），静态链接，无外部依赖 |
| 常驻私有工作集 | 780 KB |
| 常驻合计工作集 | 3.7 MB（含共享 DLL 页） |
| 线程数 | 7 |
| 空闲 CPU | 0（6 秒采样增量为 0.000 s） |
| 启动至今累计 CPU | 0.12 s |
| `--kill-all --dry-run` 端到端 | 305 ms |
| `--kill-all --deep --dry-run` 端到端 | 439 ms |
| `--status` 端到端 | 611 ms |
| 同族真杀（3 个实例） | 约 0.5 s，残留 0 |

性能的关键在「惰性建图」：进程快照只拿名字、父子关系、有没有窗口，这些是免费的；映像路径、会话、是否受保护改成**真要动这个进程时才查**，`filled` 标记保证只查一次。早期版本对 290 个进程无差别开句柄查路径，一次按键光建图就 300 ms，单次动作 3.4–4.9 s。

---

## 八、文件位置

| 内容 | 路径 |
|---|---|
| 程序 | `%LOCALAPPDATA%\KillForeground\KillForeground.exe` |
| 设置 | `%LOCALAPPDATA%\KillForeground\settings.ini` |
| 用户名单 | `%LOCALAPPDATA%\KillForeground\whitelist.txt` |
| 默认名单 | `%LOCALAPPDATA%\KillForeground\whitelist.default.txt` |
| 日志 | `%LOCALAPPDATA%\KillForeground\killfg.log`（每次动作追加，含拒绝原因；超过 256 KB 自动滚成 `killfg.log.1`，只留一代） |
| 状态 | `%LOCALAPPDATA%\KillForeground\status.txt` |
| 开机自启 | `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` 的 `KillForeground-Cpp` |

---

## 九、编译与安装

编译（MinGW-w64，GCC 11 起）：

```
g++ -std=c++17 -municode -mwindows -Os -s -static -ffunction-sections -fdata-sections -Wl,--gc-sections ^
    -Wall -Wextra -o cpp\KillForeground.exe cpp\KillForeground.cpp ^
    -luser32 -lgdi32 -lshell32 -lpsapi -ladvapi32
```

或者直接双击 `build.bat`。

安装：双击 `一键安装.bat`（内部是 `install.ps1 -Install`：停旧实例、复制、清老版本自启项、写 HKCU Run、**在桌面放一个「结束前台程序」快捷方式**、启动、打印状态）。卸载：双击 `一键卸载.bat`，停常驻、删自启、删桌面快捷方式，**设置、名单、日志默认保留**；要连目录一起删用 `install.ps1 -Uninstall -Purge`。手动拉起用 `手动启动.bat`（优先跑部署副本，没有就用仓库里的 `cpp\KillForeground.exe`）。

全程不需要管理员权限。

改完判据别凭感觉发版，跑一遍验收（全干跑，不真杀，只临时写一个 `graph.tsv` 再删掉）：

```
powershell -NoProfile -ExecutionPolicy Bypass -File tests\acceptance.ps1
```

15 条断言，全部通过才退 `0`。它钉的是四件事：部署副本与仓库产物一致、`--kill-all --dry-run` 的 `blocked` 必须为 0、`explorer` 这类 shell 进程必须被拒且不许进目标列表、不存在的 pid 必须落到「无目标」而不是「权限不足」。

---

## 十、边界

- **需要管理员权限的进程，只有带窗口的才会被尝试。** 无窗口的提权进程连路径都读不到，判据直接跳过；带窗口的会放行尝试，杀不动就如实报「权限不足」。真要动它们得提权运行，本工具不主动要权限。
- **「关全部」只碰有可见窗口的程序。** 一个后台进程如果没有窗口（代理、同步盘、系统托盘常驻），普通档不会动它，这是有意的：误杀后台的代价远高于多关一个窗口。要连后台一起关，用深度档。
- **只有真 AppContainer 的 UWP 不杀**（按令牌判，不按路径）；商店分发的普通桌面程序照杀。
- **默认名单已清空**（2026-12-14）：现在没有任何按名字/路径的保护，输入法、豆包客户端、安全软件都可能被关掉。需要保护就往 `whitelist.txt` 里加名字，改完在托盘点「重新读取设置」。旧名单备份在同目录 `*.bak-20261214`。
- **「关同族」按 exe 路径判定同族**，同一程序的不同版本（装在两处）算两族。
- 进程在快照之后新拉起来的子进程，只在复检的两轮里抓，之后起来的不管 —— 那是监控软件的活，不是一次性动作的活。