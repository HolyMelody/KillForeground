// 列出默认录音设备上所有音频会话（谁占着麦克风）+ 各录音端点状态
// 编译： g++ -std=c++17 -municode -O2 -o audiosess.exe audiosess.cpp -lole32 -lmmdevapi -luuid
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <stdio.h>

static const IID kIID_IAudioSessionManager2 = {0x77AA99A0, 0x1BD6, 0x484F, {0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F}};
static const IID kIID_IAudioSessionEnumerator = {0xE2F5BB11, 0x0570, 0x40CA, {0xAC, 0xDD, 0x3A, 0xA0, 0x12, 0x77, 0xDE, 0xE8}};
static const IID kIID_IAudioSessionControl2 = {0xbfb7ff88, 0x7239, 0x4fc9, {0x8f, 0xa2, 0x07, 0xc9, 0x50, 0xbe, 0x9c, 0x6d}};
static const PROPERTYKEY kPKEY_FriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

static void U8(const wchar_t* w, char* out, int n) {
    if (!w) { out[0] = 0; return; }
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n - 1, nullptr, nullptr);
}

int wmain() {
    SetConsoleOutputCP(65001);
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), (void**)&en))) {
        printf("[x] 枚举器创建失败\n");
        return 1;
    }

    // 所有录音端点
    IMMDeviceCollection* col = nullptr;
    if (SUCCEEDED(en->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE | DEVICE_STATE_DISABLED | DEVICE_STATE_UNPLUGGED, &col)) && col) {
        UINT n = 0; col->GetCount(&n);
        printf("[i] 录音端点 %u 个:\n", n);
        for (UINT i = 0; i < n; ++i) {
            IMMDevice* d = nullptr;
            if (FAILED(col->Item(i, &d)) || !d) continue;
            IPropertyStore* ps = nullptr; char name[300] = {0};
            if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &ps)) && ps) {
                PROPVARIANT v; ZeroMemory(&v, sizeof(v));
                if (SUCCEEDED(ps->GetValue(kPKEY_FriendlyName, &v)) && v.vt == VT_LPWSTR) U8(v.pwszVal, name, sizeof(name));
                PropVariantClear(&v); ps->Release();
            }
            DWORD st = 0; d->GetState(&st);
            printf("    %-52s 状态=%lu%s\n", name, (unsigned long)st,
                   st == DEVICE_STATE_ACTIVE ? " (ACTIVE)" : st == DEVICE_STATE_DISABLED ? " (DISABLED)" :
                   st == DEVICE_STATE_UNPLUGGED ? " (UNPLUGGED)" : " (NOTPRESENT)");
            d->Release();
        }
        col->Release();
    }

    // 默认录音设备的会话
    IMMDevice* dev = nullptr;
    if (FAILED(en->GetDefaultAudioEndpoint(eCapture, eConsole, &dev)) || !dev) { printf("[x] 无默认录音端点\n"); return 2; }
    IPropertyStore* ps = nullptr; char devname[300] = {0};
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &ps)) && ps) {
        PROPVARIANT v; ZeroMemory(&v, sizeof(v));
        if (SUCCEEDED(ps->GetValue(kPKEY_FriendlyName, &v)) && v.vt == VT_LPWSTR) U8(v.pwszVal, devname, sizeof(devname));
        PropVariantClear(&v); ps->Release();
    }
    printf("\n[i] 默认录音设备: %s\n", devname);

    IAudioSessionManager2* sm = nullptr;
    HRESULT hr = dev->Activate(kIID_IAudioSessionManager2, CLSCTX_ALL, nullptr, (void**)&sm);
    if (FAILED(hr) || !sm) { printf("[x] 取会话管理器失败 0x%08lX\n", (unsigned long)hr); return 3; }
    IAudioSessionEnumerator* se = nullptr;
    hr = sm->GetSessionEnumerator(&se);
    if (FAILED(hr) || !se) { printf("[x] 取会话枚举失败 0x%08lX\n", (unsigned long)hr); return 4; }
    int cnt = 0; se->GetCount(&cnt);
    printf("[i] 该设备上的音频会话: %d 个\n", cnt);
    for (int i = 0; i < cnt; ++i) {
        IAudioSessionControl* sc = nullptr;
        if (FAILED(se->GetSession(i, &sc)) || !sc) continue;
        AudioSessionState st = AudioSessionStateExpired;
        sc->GetState(&st);
        IAudioSessionControl2* sc2 = nullptr;
        DWORD apid = 0; LPWSTR id = nullptr; char sid[512] = {0}; char pname[128] = {0};
        if (SUCCEEDED(sc->QueryInterface(kIID_IAudioSessionControl2, (void**)&sc2)) && sc2) {
            sc2->GetProcessId(&apid);
            if (SUCCEEDED(sc2->GetSessionIdentifier(&id)) && id) { U8(id, sid, sizeof(sid)); CoTaskMemFree(id); }
            sc2->Release();
        }
        if (apid) {
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, apid);
            if (hp) {
                wchar_t pbuf[MAX_PATH * 2]; DWORD len = MAX_PATH * 2;
                if (QueryFullProcessImageNameW(hp, 0, pbuf, &len)) {
                    const wchar_t* baseName = wcsrchr(pbuf, L'\\');
                    U8(baseName ? baseName + 1 : pbuf, pname, sizeof(pname));
                }
                CloseHandle(hp);
            }
        }
        printf("    [%d] 状态=%-16s PID=%-6lu %-24s %s\n", i,
               st == AudioSessionStateActive ? "Active 正在用" : st == AudioSessionStateInactive ? "Inactive 挂着" : "Expired 已结束",
               (unsigned long)apid, pname, sid);
        sc->Release();
    }
    printf("\n[i] 说明：Active 的会话就是此刻真正占着麦克风的\n");
    se->Release(); sm->Release(); dev->Release(); en->Release();
    CoUninitialize();
    return 0;
}