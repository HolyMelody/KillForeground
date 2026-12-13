# 诊断探针（不进发布包）

这里放的是排查"音频采不到 / 播放没声 / 进程被沙箱注入"用的一次性小工具。
它们跟 KillForeground 本体无关，不参与编译、不参与打包，保留只是为了下次遇到同类问题时不必重写。

| 探针 | 验证什么 | 怎么用 |
|---|---|---|
| `micprobe.cpp` | WASAPI 采集链路：激活、取格式、初始化、采 2 秒算峰值 dBFS | `micprobe.exe`（采集） / `micprobe.exe render`（播放端点对照） |
| `micprobe2.cpp` | winmm `waveIn` 链路，和 WASAPI 走**完全不同的代码路径**，用来交叉验证不是单一 API 的问题 | `micprobe2.exe` |
| `modtest.cpp` | 判断失败是否由豆包沙箱注入导致：打印自身模块里的 `aiep_*.dll`，再做 `waveIn` 格式查询与真实打开 | `modtest.exe`；脱离沙箱对比时用 explorer 拉起 |
| `wavetest.cpp` | 对照播放侧 `waveOut`，用来区分"只有采集坏"还是"全局流创建失败" | `wavetest.exe` |
| `audiosess.cpp` | 枚举录音端点上的音频会话与占用进程（`IAudioSessionControl2::GetProcessId`） | `audiosess.exe` |

编译（MinGW-w64）：

```
g++ -std=c++17 -municode -O2 -o 名字.exe 名字.cpp -lole32 -lmmdevapi -luuid -lpsapi -lwinmm
```

一次真实结论（2026-12-13，本机）：`waveInOpen` 与 `waveOutOpen` 同时返回 1、WASAPI `Initialize` 返回 `0x800706CC`（1740「终结点重复」）。
`Stop-Service Audiosrv` 后 `audiodg.exe` 并没有退出（等于假重启），强制结束它、再起服务，采集立刻恢复。
说明：这是**音频引擎进程僵死**，不是输入法握着句柄，也不是沙箱注入（`modtest` 在零注入进程里复现了同样的失败）。