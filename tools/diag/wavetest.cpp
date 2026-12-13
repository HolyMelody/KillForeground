// waveOut 对照：判断是"全体流创建失败"还是"只有采集失败"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>

int wmain() {
    SetConsoleOutputCP(CP_UTF8);
    WAVEFORMATEX wf; ZeroMemory(&wf, sizeof(wf));
    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = 48000;
    wf.wBitsPerSample = 16; wf.nBlockAlign = 4; wf.nAvgBytesPerSec = 48000 * 4;

    UINT nd = waveOutGetNumDevs();
    printf("[i] waveOutGetNumDevs=%u\n", nd);
    for (UINT i = 0; i < nd; i++) {
        WAVEOUTCAPSW caps; ZeroMemory(&caps, sizeof(caps));
        waveOutGetDevCapsW(i, &caps, sizeof(caps));
        char name[256]; WideCharToMultiByte(CP_UTF8, 0, caps.szPname, -1, name, sizeof(name), nullptr, nullptr);
        MMRESULT rq = waveOutOpen(nullptr, i, &wf, 0, 0, WAVE_FORMAT_QUERY);
        HWAVEOUT h = nullptr;
        MMRESULT ro = waveOutOpen(&h, i, &wf, 0, 0, CALLBACK_NULL);
        if (h) waveOutClose(h);
        printf("    设备[%u] %s  查询=%u  打开=%u\n", i, name, (unsigned)rq, (unsigned)ro);
    }
    return 0;
}