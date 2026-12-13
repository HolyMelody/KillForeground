// 判定录音失败是否由沙箱注入导致：打印自身模块中的 aiep*，并做 waveIn 格式查询
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

static void U8(const wchar_t* w, char* out, int cap) {
    if (!w) { out[0] = 0; return; }
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, nullptr, nullptr);
}

static FILE* gOut = nullptr;
static void P(const char* fmt, ...) {
    char buf[2048]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    printf("%s", buf); if (gOut) { fputs(buf, gOut); fflush(gOut); }
}

int wmain() {
    char outPath[MAX_PATH]; GetTempPathA(MAX_PATH, outPath); strcat_s(outPath, MAX_PATH, "modtest_self.txt");
    gOut = fopen(outPath, "wb");
    SetConsoleOutputCP(CP_UTF8);
    P("[i] 自身 PID=%lu 父 PID=%lu\n", (unsigned long)GetCurrentProcessId(), (unsigned long)0);

    // 1) 自身模块里是否有沙箱注入
    HMODULE mods[512]; DWORD need = 0;
    int nAiep = 0;
    if (EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &need)) {
        size_t n = need / sizeof(HMODULE);
        for (size_t i = 0; i < n; i++) {
            wchar_t path[MAX_PATH] = {0};
            if (GetModuleFileNameW(mods[i], path, MAX_PATH)) {
                char a[512]; U8(path, a, sizeof(a));
                const char* p = a; for (const char* q = a; *q; q++) if (*q == '\\') p = q + 1;
                if (_stricmp(p, "aiep_sbox.dll") == 0 || _stricmp(p, "aiep_ipc.dll") == 0) { nAiep++; printf("    [注入] %s\n", a); }
            }
        }
        P("[i] 模块总数=%zu 注入数=%d\n", n, nAiep);
    }

    // 2) waveIn 设备
    UINT nd = waveInGetNumDevs();
    P("[i] waveInGetNumDevs=%u\n", nd);
    for (UINT i = 0; i < nd; i++) {
        WAVEINCAPSW caps; ZeroMemory(&caps, sizeof(caps));
        MMRESULT r = waveInGetDevCapsW(i, &caps, sizeof(caps));
        char name[256]; U8(caps.szPname, name, sizeof(name));
        P("    设备[%u] %s  ch=%u  caps_r=%u\n", i, name, caps.wChannels, (unsigned)r);
    }

    // 3) 先格式查询，再真开
    WAVEFORMATEX wf; ZeroMemory(&wf, sizeof(wf));
    wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 1; wf.nSamplesPerSec = 16000;
    wf.wBitsPerSample = 16; wf.nBlockAlign = (WORD)(wf.nChannels * wf.wBitsPerSample / 8);
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;

    for (UINT i = 0; i < nd; i++) {
        MMRESULT rq = waveInOpen(nullptr, i, &wf, 0, 0, WAVE_FORMAT_QUERY);
        HWAVEIN h = nullptr;
        MMRESULT ro = waveInOpen(&h, i, &wf, 0, 0, CALLBACK_NULL);
        if (h) waveInClose(h);
        P("    [%u] 查询=%u  打开=%u\n", i, (unsigned)rq, (unsigned)ro);
    }

    // 4) 16k/mono/16bit 检查设备是否声明支持
    if (nd) {
        WAVEINCAPSW caps; ZeroMemory(&caps, sizeof(caps));
        waveInGetDevCapsW(WAVE_MAPPER, &caps, sizeof(caps));
    }
    P("[i] 结束\n");
    return 0;
}

