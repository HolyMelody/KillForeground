// 用老的 winmm(waveIn) 采集 2 秒，报峰值。和 WASAPI 走不同代码路径，用来交叉验证
// 编译： g++ -std=c++17 -municode -O2 -o micprobe2.exe micprobe2.cpp -lwinmm
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <math.h>

int wmain() {
    SetConsoleOutputCP(65001);
    int nDev = waveInGetNumDevs();
    printf("[i] 录音设备数量: %d\n", nDev);
    for (int i = 0; i < nDev; ++i) {
        WAVEINCAPSW caps; ZeroMemory(&caps, sizeof(caps));
        if (waveInGetDevCapsW(i, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            char utf8[256] = {0};
            WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, utf8, sizeof(utf8) - 1, nullptr, nullptr);
            printf("    #%d %s (ch=%d)\n", i, utf8, caps.wChannels);
        }
    }

    WAVEFORMATEX fmt; ZeroMemory(&fmt, sizeof(fmt));
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = 2;
    fmt.nSamplesPerSec = 48000;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = fmt.nChannels * fmt.wBitsPerSample / 8;
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;

    HWAVEIN hw = nullptr;
    MMRESULT mr = waveInOpen(&hw, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR) {
        const char* why = mr == MMSYSERR_ALLOCATED ? "设备被独占（MMSYSERR_ALLOCATED）" :
                          mr == MMSYSERR_NODRIVER ? "没有驱动（MMSYSERR_NODRIVER）" :
                          mr == WAVERR_BADFORMAT ? "格式不支持（WAVERR_BADFORMAT）" :
                          mr == MMSYSERR_NOTENABLED ? "设备未启用（MMSYSERR_NOTENABLED）" : "打开失败";
        printf("[x] waveInOpen 失败 %u -> %s\n", (unsigned)mr, why);
        return 3;
    }
    printf("[i] waveInOpen 成功\n");

    const int kBufs = 8, kBufBytes = 3200;   // 每个 100ms
    char* bufs[kBufs];
    WAVEHDR hdrs[kBufs];
    ZeroMemory(hdrs, sizeof(hdrs));
    for (int i = 0; i < kBufs; ++i) {
        bufs[i] = (char*)malloc(kBufBytes);
        hdrs[i].lpData = bufs[i];
        hdrs[i].dwBufferLength = kBufBytes;
        waveInPrepareHeader(hw, &hdrs[i], sizeof(WAVEHDR));
        waveInAddBuffer(hw, &hdrs[i], sizeof(WAVEHDR));
    }
    if (waveInStart(hw) != MMSYSERR_NOERROR) { printf("[x] waveInStart 失败\n"); return 4; }

    double peak = 0.0; long long samples = 0; int done = 0;
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < 2000) {
        Sleep(50);
        for (int i = 0; i < kBufs; ++i) {
            if (!(hdrs[i].dwFlags & WHDR_DONE)) continue;
            short* s = (short*)hdrs[i].lpData;
            int n = (int)(hdrs[i].dwBytesRecorded / sizeof(short));
            for (int k = 0; k < n; ++k) { double a = fabs((double)s[k]) / 32768.0; if (a > peak) peak = a; }
            samples += n;
            done++;
            hdrs[i].dwFlags &= ~WHDR_DONE;
            hdrs[i].dwBytesRecorded = 0;
            waveInAddBuffer(hw, &hdrs[i], sizeof(WAVEHDR));
        }
    }
    waveInStop(hw);
    waveInReset(hw);
    for (int i = 0; i < kBufs; ++i) { waveInUnprepareHeader(hw, &hdrs[i], sizeof(WAVEHDR)); free(bufs[i]); }
    waveInClose(hw);

    double dbfs = 20.0 * log10(peak + 1e-9);
    printf("[i] 收到 %lld 样本，回收 %d 个缓冲\n", samples, done);
    printf("[i] 峰值 %.5f  (%.1f dBFS)\n", peak, dbfs);
    if (samples == 0)      printf("[结论] 一个样本都没进来，winmm 这条路也是断的\n");
    else if (dbfs < -70.0) printf("[结论] 有数据流但全是静音\n");
    else if (dbfs < -45.0) printf("[结论] 有声音，但很小\n");
    else                   printf("[结论] 采集正常，有可用声音\n");
    return 0;
}