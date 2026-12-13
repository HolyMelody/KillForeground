// WASAPI 采集探针：打开系统默认录音设备，录 2 秒，报峰值电平
// 编译： g++ -std=c++17 -municode -O2 -o micprobe.exe micprobe.cpp -lole32 -lmmdevapi -luuid
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <stdio.h>
#include <math.h>

// 显式写 IID：MinGW 的 __uuidof 在这里解析不出 IAudioClient，Activate 会拿到 REGDB_E_CLASSNOTREG
static const IID kIID_IAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4c32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const IID kIID_IAudioCaptureClient = {0xC8ADBD64, 0xE71E, 0x48a0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
static const PROPERTYKEY kPKEY_FriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

static const char* Hr(HRESULT hr) {
    static char buf[32];
    sprintf(buf, "0x%08lX", (unsigned long)hr);
    return buf;
}

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(65001);
    bool render = (argc > 1 && wcscmp(argv[1], L"render") == 0);
    printf("[i] 模式: %s\n", render ? "render 播放端点" : "capture 录音端点");
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    printf("[i] CoInitializeEx=%s\n", Hr(hr));

    IMMDeviceEnumerator* en = nullptr;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), (void**)&en);
    if (FAILED(hr) || !en) { printf("[x] 枚举器创建失败 %s\n", Hr(hr)); return 1; }

    IMMDevice* dev = nullptr;
    hr = en->GetDefaultAudioEndpoint(render ? eRender : eCapture, eConsole, &dev);
    if (FAILED(hr) || !dev) { printf("[x] 没有默认端点 %s\n", Hr(hr)); return 2; }

    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps)) && ps) {
        PROPVARIANT v; ZeroMemory(&v, sizeof(v));
        if (SUCCEEDED(ps->GetValue(kPKEY_FriendlyName, &v)) && v.vt == VT_LPWSTR) {
            char utf8[512] = {0};
            WideCharToMultiByte(CP_UTF8, 0, v.pwszVal, -1, utf8, sizeof(utf8) - 1, nullptr, nullptr);
            printf("[i] 默认录音设备: %s\n", utf8);
        }
        PropVariantClear(&v);
        ps->Release();
    }

    DWORD state = 0;
    if (SUCCEEDED(dev->GetState(&state)))
        printf("[i] 设备状态: %s\n", state == DEVICE_STATE_ACTIVE ? "ACTIVE 活动" :
               (state == DEVICE_STATE_DISABLED ? "DISABLED 已禁用" :
               (state == DEVICE_STATE_UNPLUGGED ? "UNPLUGGED 未插" : "NOTPRESENT 不存在")));

    IAudioClient* ac = nullptr;
    hr = dev->Activate(kIID_IAudioClient, CLSCTX_ALL, nullptr, (void**)&ac);
    if (FAILED(hr) || !ac) { printf("[x] Activate(IAudioClient) 失败 %s -> 设备被独占/驱动异常\n", Hr(hr)); return 3; }

    WAVEFORMATEX* wf = nullptr;
    hr = ac->GetMixFormat(&wf);
    DWORD flagsInit = 0;
    WAVEFORMATEX fixedFmt = {0};
    if (FAILED(hr) || !wf) {
        printf("[!] GetMixFormat 失败 %s，改用 48k/2ch/float + 自动转换\n", Hr(hr));
        fixedFmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        fixedFmt.nChannels = 2;
        fixedFmt.nSamplesPerSec = 48000;
        fixedFmt.wBitsPerSample = 32;
        fixedFmt.nBlockAlign = (WORD)(fixedFmt.nChannels * fixedFmt.wBitsPerSample / 8);
        fixedFmt.nAvgBytesPerSec = fixedFmt.nSamplesPerSec * fixedFmt.nBlockAlign;
        fixedFmt.cbSize = 0;
        wf = &fixedFmt;
        flagsInit = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    }
    printf("[i] 格式: %lu Hz, %u ch, %u bit\n", (unsigned long)wf->nSamplesPerSec, wf->nChannels, wf->wBitsPerSample);

    hr = ac->Initialize(AUDCLNT_SHAREMODE_SHARED, flagsInit, 2000000, 0, wf, nullptr);
    if (FAILED(hr)) { printf("[x] Initialize 失败 %s -> 设备被独占或驱动异常\n", Hr(hr)); return 5; }

    if (render) { printf("[结论] 播放端点到 Initialize 全部正常\n"); ac->Release(); dev->Release(); en->Release(); CoUninitialize(); return 0; }
    IAudioCaptureClient* cc = nullptr;
    hr = ac->GetService(kIID_IAudioCaptureClient, (void**)&cc);
    if (FAILED(hr) || !cc) { printf("[x] GetService(IAudioCaptureClient) 失败 %s\n", Hr(hr)); return 6; }

    hr = ac->Start();
    if (FAILED(hr)) { printf("[x] Start 失败 %s\n", Hr(hr)); return 7; }

    double peak = 0.0;
    long long frames = 0, packets = 0, silentPkts = 0;
    DWORD t0 = GetTickCount();
    while (GetTickCount() - t0 < 2000) {
        Sleep(40);
        UINT32 np = 0;
        if (FAILED(cc->GetNextPacketSize(&np))) break;
        while (np) {
            BYTE* p = nullptr; UINT32 nf = 0; DWORD flags = 0;
            if (FAILED(cc->GetBuffer(&p, &nf, &flags, nullptr, nullptr))) break;
            packets++;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) silentPkts++;
            if (!(flags & AUDCLNT_BUFFERFLAGS_SILENT) && wf->wBitsPerSample == 32 && p) {
                float* fl = (float*)p;
                UINT32 n = nf * wf->nChannels;
                for (UINT32 i = 0; i < n; ++i) { double a = fabs((double)fl[i]); if (a > peak) peak = a; }
            }
            frames += nf;
            cc->ReleaseBuffer(nf);
            if (FAILED(cc->GetNextPacketSize(&np))) break;
        }
    }
    ac->Stop();

    double dbfs = 20.0 * log10(peak + 1e-9);
    printf("[i] 采集 %lld 帧 / %lld 包（静音标记 %lld）\n", frames, packets, silentPkts);
    printf("[i] 峰值 %.5f  (%.1f dBFS)\n", peak, dbfs);
    if (frames == 0)       printf("[结论] 一个样本都没拿到，采集链路是断的\n");
    else if (dbfs < -70.0) printf("[结论] 有样本但全是静音（< -70 dBFS），设备在跑但没声音进来\n");
    else if (dbfs < -45.0) printf("[结论] 有声音，但很小\n");
    else                   printf("[结论] 采集正常，有可用声音\n");

    cc->Release(); ac->Release();
    if (wf && wf != &fixedFmt) CoTaskMemFree(wf);
    dev->Release(); en->Release();
    CoUninitialize();
    return 0;
}