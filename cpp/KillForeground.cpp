// KillForeground - C++ / Win32 版
// 按一次热键结束前台程序；按另一个热键倒计时关闭全部用户程序。
// 纯 Win32 API，无 .NET、无 WinForms、无第三方库。
#define _WIN32_WINNT 0x0601
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <shellapi.h>
#include <vector>
#include <string>
#include <algorithm>

// ---------- 常量 ----------
static const wchar_t* APP_TITLE = L"KillForeground";
static const wchar_t* MUTEX_NAME = L"KillForegroundHotkey_SingleInstance";
static const UINT ID_HOT_SINGLE = 0x4B46;
static const UINT ID_HOT_ALL = 0x4B47;
static const UINT TIMER_RETRY = 1;
static const UINT TIMER_TOAST = 2;
static const UINT TIMER_COUNT = 3;
static const UINT TIMER_TRIM = 4;
static const UINT TIMER_STATUS = 5;

static const int COUNTDOWN_SECS = 5;
static const int RETRY_MAX = 36;
static const int RETRY_INTERVAL_MS = 5000;

// ---------- 全局 ----------
static std::wstring g_dir, g_logPath, g_whitelistPath, g_retPath;
static std::wstring g_selfName;
static HWND g_hwnd = nullptr;
static bool g_announce = false;
static bool g_trim = false;
static int g_retryCount = 0;
static std::wstring g_singleKeys, g_allKeys;
static int g_singleN = 0, g_allN = 0;

struct Hotkey { UINT mods; UINT vk; std::wstring text; };
static std::vector<Hotkey> g_singleChain, g_allChain;

struct ProcInfo { DWORD pid; DWORD ppid; std::wstring name; std::wstring path; };
static std::vector<DWORD> g_targets;
static HWND g_countWnd = nullptr;
static HWND g_toastWnd = nullptr;
static int g_countLeft = 0;
static bool g_countActive = false;
static DWORD g_countShownTick = 0;

// ---------- 工具 ----------
static std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}
static std::wstring Fmt(const wchar_t* fmt, ...) {
    wchar_t buf[2048];
    va_list ap; va_start(ap, fmt);
    _vsnwprintf(buf, 2047, fmt, ap);
    va_end(ap);
    buf[2047] = 0;
    return std::wstring(buf);
}
static bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static void EnsureDir(const std::wstring& p) { CreateDirectoryW(p.c_str(), nullptr); }

static void Log(const std::wstring& msg) {
    SYSTEMTIME st; GetLocalTime(&st);
    std::wstring line = Fmt(L"%04d-%02d-%02d %02d:%02d:%02d  ", st.wYear, st.wMonth, st.wDay,
                            st.wHour, st.wMinute, st.wSecond) + msg + L"\r\n";
    int need = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(need > 0 ? need - 1 : 0, 0);
    if (need > 1) WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, &utf8[0], need, nullptr, nullptr);
    HANDLE h = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        SetFilePointer(h, 0, nullptr, FILE_END);
        WriteFile(h, utf8.data(), (DWORD)utf8.size(), &wrote, nullptr);
        CloseHandle(h);
    }
}

static std::wstring ProcPath(DWORD pid) {
    wchar_t buf[MAX_PATH * 4]; DWORD len = MAX_PATH * 4;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &len)) out.assign(buf, len);
    CloseHandle(h);
    return out;
}

static std::wstring ProcTitle(HWND hwnd) {
    wchar_t buf[512]; buf[0] = 0;
    GetWindowTextW(hwnd, buf, 511);
    return std::wstring(buf);
}

// ---------- 热键解析 ----------
static UINT ParseVk(const std::wstring& s, bool& ok) {
    ok = true;
    std::wstring t = s;
    if (t.size() == 1) {
        wchar_t c = towupper(t[0]);
        if (c >= L'A' && c <= L'Z') return (UINT)c;
        if (c >= L'0' && c <= L'9') return (UINT)c;
    }
    if (t.size() >= 2 && (t[0] == L'F' || t[0] == L'f')) {
        int n = _wtoi(t.c_str() + 1);
        if (n >= 1 && n <= 24) return VK_F1 + (n - 1);
    }
    if (_wcsicmp(t.c_str(), L"pause") == 0) return VK_PAUSE;
    ok = false; return 0;
}

static std::vector<Hotkey> ParseChain(const std::wstring& spec) {
    std::vector<Hotkey> out;
    size_t start = 0;
    while (start <= spec.size()) {
        size_t semi = spec.find(L';', start);
        std::wstring one = spec.substr(start, semi == std::wstring::npos ? std::wstring::npos : semi - start);
        start = (semi == std::wstring::npos) ? spec.size() + 1 : semi + 1;
        if (one.empty()) continue;
        Hotkey hk; hk.mods = 0; hk.vk = 0; hk.text = one;
        size_t p = 0;
        while (p < one.size()) {
            size_t plus = one.find(L'+', p);
            std::wstring part = one.substr(p, plus == std::wstring::npos ? std::wstring::npos : plus - p);
            p = (plus == std::wstring::npos) ? one.size() : plus + 1;
            if (_wcsicmp(part.c_str(), L"ctrl") == 0) hk.mods |= MOD_CONTROL;
            else if (_wcsicmp(part.c_str(), L"alt") == 0) hk.mods |= MOD_ALT;
            else if (_wcsicmp(part.c_str(), L"shift") == 0) hk.mods |= MOD_SHIFT;
            else if (_wcsicmp(part.c_str(), L"win") == 0) hk.mods |= MOD_WIN;
            else { bool ok; UINT vk = ParseVk(part, ok); if (ok) hk.vk = vk; }
        }
        if (hk.vk) out.push_back(hk);
    }
    return out;
}

static const UINT HOT_BASE_SINGLE = 0x4B50;   // 单杀键占 0x4B50..0x4B57 八个槽
static const UINT HOT_BASE_ALL = 0x4B60;      // 全关键占 0x4B60..0x4B67

// 把整条候选链全部注册上：每个键各占一个 id，哪个键的 WM_HOTKEY 到了都算。
// 只绑第一个能注册的键是不行的——某个键被前台程序的钩子吞掉时，RegisterHotKey
// 照样返回成功，但那个键永远收不到消息，候选链等于白设。
static int BindAll(const std::vector<Hotkey>& chain, UINT baseId, std::wstring* bound) {
    int n = 0;
    if (bound) bound->clear();
    for (size_t i = 0; i < chain.size() && i < 8; ++i) {
        UINT id = baseId + (UINT)i;
        if (RegisterHotKey(g_hwnd, id, chain[i].mods | MOD_NOREPEAT, chain[i].vk)) {
            n++;
            if (bound) { if (!bound->empty()) *bound += L" / "; *bound += chain[i].text; }
            Log(L"hotkey bound: " + chain[i].text + Fmt(L" (id=%u)", id));
        } else {
            Log(L"hotkey busy: " + chain[i].text);
        }
    }
    return n;
}

// ---------- 杀进程 ----------
static bool RunAndWait(const std::wstring& cmd, DWORD timeoutMs, DWORD* exitCode) {
    std::wstring cmdline = cmd;
    STARTUPINFOW si; ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(nullptr, &cmdline[0], nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    DWORD wr = WaitForSingleObject(pi.hProcess, timeoutMs);
    if (exitCode) GetExitCodeProcess(pi.hProcess, exitCode);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return wr == WAIT_OBJECT_0;
}

// 优先用 RustEndTask 的 ret，找不到就退回系统 taskkill。返回是否真的成功（看退出码）。
static bool KillPid(DWORD pid, bool* usedRet) {
    if (pid == 0 || pid == 4 || pid == GetCurrentProcessId()) return false;
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring tk = std::wstring(sys) + L"\\taskkill.exe";
    bool hasRet = FileExists(g_retPath);
    if (usedRet) *usedRet = hasRet;
    DWORD code = 1;
    bool ran;
    if (hasRet) ran = RunAndWait(Fmt(L"\"%s\" kill --pid %lu --tree --silent", g_retPath.c_str(), pid), 10000, &code);
    else        ran = RunAndWait(Fmt(L"\"%s\" /F /T /PID %lu", tk.c_str(), pid), 10000, &code);
    return ran && code == 0;
}

// ---------- 提示条（Toast） ----------
// 某些环境（缩放/远程桌面）会让 CreateWindow 的尺寸被额外缩放，
// 这里按"请求值 vs 实际值"反推一次，保证拿到真正想要的像素尺寸。
static void ForceSize(HWND h, int w, int hgt) {
    SetWindowPos(h, HWND_TOPMOST, 0, 0, w, hgt, SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    RECT r; GetWindowRect(h, &r);
    int aw = r.right - r.left, ah = r.bottom - r.top;
    if (aw > 0 && ah > 0 && (aw != w || ah != hgt)) {
        int w2 = (int)((double)w * w / aw + 0.5);
        int h2 = (int)((double)hgt * hgt / ah + 0.5);
        SetWindowPos(h, HWND_TOPMOST, 0, 0, w2, h2, SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    }
}
static void PlaceBottomRight(HWND h, int padX, int padY) {
    RECT r; GetWindowRect(h, &r);
    int w = r.right - r.left, hh = r.bottom - r.top;
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int x = wa.right - w - padX, y = wa.bottom - hh - padY;
    SetWindowPos(h, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}
static void ShowToast(const std::wstring& text, COLORREF bg, int ms);

LRESULT CALLBACK ToastProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(RGB(32, 32, 32));
        FillRect(dc, &rc, br); DeleteObject(br);
        wchar_t buf[1024];
        int n = GetWindowTextW(h, buf, 1023);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(240, 240, 240));
        HFONT f = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, L"Microsoft YaHei");
        HGDIOBJ old = SelectObject(dc, f);
        RECT tr = rc; tr.left += 14; tr.right -= 14;
        DrawTextW(dc, buf, n, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
        SelectObject(dc, old); DeleteObject(f);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_TIMER:
        KillTimer(h, TIMER_TOAST);
        DestroyWindow(h);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void ShowToast(const std::wstring& text, COLORREF bg, int ms) {
    if (g_toastWnd) { DestroyWindow(g_toastWnd); g_toastWnd = nullptr; }
    HDC screen = GetDC(nullptr);
    HFONT f = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Microsoft YaHei");
    HGDIOBJ old = SelectObject(screen, f);
    SIZE sz; GetTextExtentPoint32W(screen, text.c_str(), (int)text.size(), &sz);
    SelectObject(screen, old); DeleteObject(f); ReleaseDC(nullptr, screen);

    int w = sz.cx + 60, h = 62;
    g_toastWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
                                 L"KillFgToast", text.c_str(), WS_POPUP,
                                 0, 0, w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_toastWnd) return;
    ForceSize(g_toastWnd, w, h);
    SetLayeredWindowAttributes(g_toastWnd, 0, 238, LWA_ALPHA);
    ShowWindow(g_toastWnd, SW_SHOWNOACTIVATE);
    PlaceBottomRight(g_toastWnd, 16, 16);
    UpdateWindow(g_toastWnd);
    SetTimer(g_toastWnd, TIMER_TOAST, (UINT)ms, nullptr);
}

// ---------- 全关倒计时窗 ----------
static void ExecuteAllClose();
static void CancelAllClose(const wchar_t* why);

LRESULT CALLBACK CountProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(RGB(28, 28, 30));
        FillRect(dc, &rc, br); DeleteObject(br);
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(200, 80, 80));
        HGDIOBJ oldPen = SelectObject(dc, pen);
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, 0, 0, rc.right, rc.bottom);
        SelectObject(dc, oldBrush); SelectObject(dc, oldPen); DeleteObject(pen);

        SetBkMode(dc, TRANSPARENT);
        HFONT f = CreateFontW(-20, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, L"Microsoft YaHei");
        HGDIOBJ old = SelectObject(dc, f);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT r1 = rc; r1.top += 22; r1.bottom = rc.top + 62; r1.left += 20; r1.right -= 20;
        std::wstring line1 = Fmt(L"%d 秒后关闭 %d 个程序", g_countLeft, (int)g_targets.size());
        DrawTextW(dc, line1.c_str(), -1, &r1, DT_SINGLELINE | DT_LEFT | DT_NOPREFIX);
        SelectObject(dc, old); DeleteObject(f);

        HFONT f2 = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH, L"Microsoft YaHei");
        old = SelectObject(dc, f2);
        SetTextColor(dc, RGB(190, 190, 195));
        RECT r2 = rc; r2.top = rc.top + 66; r2.left += 20; r2.right -= 20;
        DrawTextW(dc, L"点击本窗口，或再按一次全关热键，可取消",
                  -1, &r2, DT_SINGLELINE | DT_LEFT | DT_NOPREFIX);
        SelectObject(dc, old); DeleteObject(f2);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONUP:
        // 窗口可能正好弹在指针下方，短暂显示期内的点击不算数，避免"自动取消"
        if (GetTickCount() - g_countShownTick > 400) CancelAllClose(L"clicked");
        return 0;
    case WM_TIMER:
        if (w == TIMER_COUNT) {
            g_countLeft--;
            if (g_countLeft <= 0) {
                KillTimer(h, TIMER_COUNT);
                ExecuteAllClose();
            } else {
                InvalidateRect(h, nullptr, TRUE);
            }
        }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void ShowCountdown() {
    if (g_countWnd) DestroyWindow(g_countWnd);
    int w = 480, h = 124;
    g_countWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                 L"KillFgCount", L"confirm", WS_POPUP,
                                 0, 0, w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_countWnd) return;
    ForceSize(g_countWnd, w, h);
    ShowWindow(g_countWnd, SW_SHOWNOACTIVATE);
    g_countShownTick = GetTickCount();
    RECT r; GetWindowRect(g_countWnd, &r);
    int aw = r.right - r.left, ah = r.bottom - r.top;
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int x = wa.left + (wa.right - wa.left - aw) / 2;
    int y = wa.bottom - ah - 40;
    SetWindowPos(g_countWnd, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    UpdateWindow(g_countWnd);
    SetTimer(g_countWnd, TIMER_COUNT, 1000, nullptr);
}

static void CancelAllClose(const wchar_t* why) {
    if (!g_countActive) return;
    g_countActive = false;
    if (g_countWnd) {
        KillTimer(g_countWnd, TIMER_COUNT);
        DestroyWindow(g_countWnd);
        g_countWnd = nullptr;
    }
    g_targets.clear();
    Log(Fmt(L"kill all canceled (%s)", why));
    ShowToast(L"已取消：没有关闭任何程序", RGB(40, 40, 40), 1800);
}

// ---------- 进程枚举与过滤 ----------
static const wchar_t* SHIELD[] = {
    L"explorer.exe", L"dwm.exe", L"csrss.exe", L"winlogon.exe", L"wininit.exe",
    L"services.exe", L"lsass.exe", L"smss.exe", L"system", L"system idle process",
    L"taskmgr.exe", L"topbar.exe", L"rs-shell.exe", L"reshell.exe", L"rust-explorer.exe",
    L"ret-host.exe", L"ret.exe", L"textinputhost.exe", L"shellexperiencehost.exe",
    L"parfait_crash_handler.exe", L"imewatchdog.exe", L"ctfmon.exe", L"cmd.exe",
    L"conhost.exe", L"searchhost.exe", L"startmenuexperiencehost.exe",
    L"runtimebroker.exe", L"applicationframehost.exe", L"dllhost.exe", L"sihost.exe",
    L"fontdrvhost.exe", L"spoolsv.exe", L"audiodg.exe", L"taskhostw.exe", L"lockapp.exe"
};
static const wchar_t* INBOX_APPS[] = {
    L"notepad.exe", L"mspaint.exe", L"calc.exe", L"wordpad.exe", L"write.exe",
    L"snippingtool.exe", L"snippingtool2.exe", L"magnify.exe", L"osk.exe",
    L"charmap.exe", L"dfrgui.exe", L"msra.exe", L"quickassist.exe"
};
static bool InList(const wchar_t* name, const wchar_t** list, size_t n) {
    for (size_t i = 0; i < n; ++i) if (_wcsicmp(name, list[i]) == 0) return true;
    return false;
}
static bool IsShield(const std::wstring& name) {
    return InList(name.c_str(), SHIELD, sizeof(SHIELD) / sizeof(SHIELD[0]));
}
static bool IsInbox(const std::wstring& name) {
    return InList(name.c_str(), INBOX_APPS, sizeof(INBOX_APPS) / sizeof(INBOX_APPS[0]));
}

static std::vector<std::wstring> g_whiteNames, g_whitePaths;
static void LoadWhitelist() {
    g_whiteNames.clear(); g_whitePaths.clear();
    HANDLE h = CreateFileW(g_whitelistPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        // 首次运行：写一份默认白名单
        std::string def =
            "# 一行一个。写进程名（不含 .exe）按名字匹配；写 path: 开头按路径片段匹配。\r\n"
            "KillForeground\r\n"
            "doubao\r\n"
            "Everything\r\n"
            "path:\\AppData\\Local\\Doubao\\\r\n";
        HANDLE w = CreateFileW(g_whitelistPath.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (w != INVALID_HANDLE_VALUE) { DWORD n; WriteFile(w, def.data(), (DWORD)def.size(), &n, nullptr); CloseHandle(w); }
        return;
    }
    std::string raw; DWORD sz = GetFileSize(h, nullptr);
    if (sz > 0 && sz < 1024 * 256) {
        raw.resize(sz); DWORD rd = 0;
        ReadFile(h, &raw[0], sz, &rd, nullptr); raw.resize(rd);
    }
    CloseHandle(h);
    int need = MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), nullptr, 0);
    std::wstring wtext;
    if (need > 0) { wtext.resize(need); MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), &wtext[0], need); }
    size_t pos = 0;
    while (pos <= wtext.size()) {
        size_t nl = wtext.find(L'\n', pos);
        std::wstring line = wtext.substr(pos, nl == std::wstring::npos ? std::wstring::npos : nl - pos);
        pos = (nl == std::wstring::npos) ? wtext.size() + 1 : nl + 1;
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ' || line.back() == L'\t')) line.pop_back();
        while (!line.empty() && (line.front() == L' ' || line.front() == L'\t')) line.erase(line.begin());
        if (line.empty() || line[0] == L'#') continue;
        if (line.rfind(L"path:", 0) == 0) g_whitePaths.push_back(Lower(line.substr(5)));
        else {
            if (line.size() > 4 && _wcsicmp(line.c_str() + line.size() - 4, L".exe") == 0)
                line = line.substr(0, line.size() - 4);
            g_whiteNames.push_back(Lower(line));
        }
    }
}
static bool IsWhitelisted(const std::wstring& name, const std::wstring& path) {
    std::wstring n = Lower(name);
    if (n.size() > 4) n = n.substr(0, n.size() - 4);
    for (auto& w : g_whiteNames) if (n == w) return true;
    std::wstring p = Lower(path);
    for (auto& w : g_whitePaths) if (!w.empty() && p.find(w) != std::wstring::npos) return true;
    return false;
}

static std::vector<ProcInfo> Snapshot() {
    std::vector<ProcInfo> list;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return list;
    PROCESSENTRY32W pe; pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            ProcInfo p;
            p.pid = pe.th32ProcessID;
            p.ppid = pe.th32ParentProcessID;
            p.name = pe.szExeFile;
            list.push_back(p);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return list;
}

static std::wstring AncestorNames(const std::vector<ProcInfo>& all, DWORD pid, int depth) {
    std::wstring chain;
    DWORD cur = pid;
    for (int i = 0; i < depth; ++i) {
        DWORD parent = 0;
        for (auto& p : all) if (p.pid == cur) { parent = p.ppid; break; }
        if (parent == 0 || parent == cur) break;
        std::wstring pname;
        for (auto& p : all) if (p.pid == parent) { pname = p.name; break; }
        if (pname.empty()) break;
        chain += Lower(pname) + L"|";
        cur = parent;
    }
    return chain;
}

static void BuildTargets() {
    g_targets.clear();
    LoadWhitelist();          // 每次重算都重读白名单，改完不用重启
    std::vector<ProcInfo> all = Snapshot();
    DWORD mySess = 0; ProcessIdToSessionId(GetCurrentProcessId(), &mySess);
    wchar_t sysroot[MAX_PATH]; GetWindowsDirectoryW(sysroot, MAX_PATH);
    std::wstring sysRootLower = Lower(sysroot);

    for (auto& p : all) {
        if (p.pid == 0 || p.pid == 4) continue;
        if (p.pid == GetCurrentProcessId()) continue;
        if (_wcsicmp(p.name.c_str(), g_selfName.c_str()) == 0) continue;
        if (IsShield(p.name)) continue;

        DWORD sess = 0;
        if (!ProcessIdToSessionId(p.pid, &sess) || sess != mySess) continue;

        std::wstring path = ProcPath(p.pid);
        if (path.empty()) continue;              // 提权进程或已退出，读不到就走开
        std::wstring lpath = Lower(path);

        if (lpath.find(L"\\windowsapps\\") != std::wstring::npos) continue;
        if (lpath.find(sysRootLower + L"\\") == 0 && !IsInbox(p.name)) continue;

        if (IsWhitelisted(p.name, path)) continue;

        std::wstring anc = AncestorNames(all, p.pid, 20);
        bool blocked = false;
        for (auto& s : SHIELD) {
            std::wstring sn = Lower(s);
            if (anc.find(sn + L"|") != std::wstring::npos) { blocked = true; break; }
        }
        if (blocked) continue;
        for (auto& w : g_whiteNames) if (anc.find(w + L".exe|") != std::wstring::npos) { blocked = true; break; }
        if (blocked) continue;

        g_targets.push_back(p.pid);
    }
    std::sort(g_targets.begin(), g_targets.end());
    g_targets.erase(std::unique(g_targets.begin(), g_targets.end()), g_targets.end());
}

static void ExecuteAllClose() {
    g_countActive = false;
    if (g_countWnd) { DestroyWindow(g_countWnd); g_countWnd = nullptr; }
    int ok = 0, fail = 0;
    for (DWORD pid : g_targets) {
        if (KillPid(pid, nullptr)) ok++; else fail++;
    }
    Log(Fmt(L"kill all: targets=%d ok=%d fail=%d", (int)g_targets.size(), ok, fail));
    ShowToast(Fmt(L"已关闭 %d 个程序", ok), RGB(32, 32, 32), 2000);
    g_targets.clear();
}

// ---------- 单杀 ----------
static void DoKillForeground() {
    HWND fg = GetForegroundWindow();
    if (!fg) { Log(L"kill: no foreground window"); ShowToast(L"没找到前台窗口", RGB(90, 30, 30), 2200); return; }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
        Log(Fmt(L"kill: foreground is self (pid=%lu), ignored", pid));
        ShowToast(L"前台就是本程序自己，忽略", RGB(90, 30, 30), 2200);
        return;
    }
    std::wstring title = ProcTitle(fg);
    std::wstring path = ProcPath(pid);
    std::wstring name;
    size_t slash = path.find_last_of(L'\\');
    name = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
    if (name.empty()) name = L"pid " + std::to_wstring(pid);

    bool usedRet = FileExists(g_retPath);
    bool killed = KillPid(pid, &usedRet);
    Log(Fmt(L"%s: %s pid=%lu title=%s backend=%s", killed ? L"killed" : L"kill FAILED", name.c_str(), pid,
            title.empty() ? L"(无标题)" : title.c_str(), usedRet ? L"ret" : L"taskkill"));
    if (killed) ShowToast(Fmt(L"已结束 %s (PID %lu)", name.c_str(), pid), RGB(32, 32, 32), 1800);
    else        ShowToast(Fmt(L"没能结束 %s（权限不足或已退出）", name.c_str()), RGB(96, 30, 30), 2600);
}

// ---------- 命令行接口（给别的程序调用） ----------
// 两种用法：
//   1) 直接执行：自己杀完就退出，不依赖常驻实例（但会污染日志，属于正常记录）
//   2) --send：找到常驻实例，PostMessage 让它按热键的流程走（带倒计时、带提示条）
static bool g_cliQuiet = false, g_cliJson = false, g_cliForce = false, g_cliDryRun = false, g_cliYes = false;

static UINT OutCodePage() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD t = (h && h != INVALID_HANDLE_VALUE) ? GetFileType(h) : FILE_TYPE_UNKNOWN;
    if (t == FILE_TYPE_CHAR) { UINT cp = GetConsoleOutputCP(); if (cp) return cp; }
    return CP_UTF8;   // 被管道/文件接走时统一 UTF-8，方便别的程序解析
}
static void CliWrite(const std::wstring& s, UINT cp) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) return;
    int need = WideCharToMultiByte(cp, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return;
    std::string b(need, 0);
    WideCharToMultiByte(cp, 0, s.c_str(), (int)s.size(), &b[0], need, nullptr, nullptr);
    DWORD w = 0;
    WriteFile(h, b.data(), (DWORD)b.size(), &w, nullptr);
}
static void CliOut(const std::wstring& s) { if (!g_cliQuiet) CliWrite(s, OutCodePage()); }
static void CliJsonDoc(const std::wstring& s) { if (!g_cliQuiet) CliWrite(s, CP_UTF8); }

static std::wstring JsonEsc(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) {
        if (c == L'"' || c == L'\\') { o += L'\\'; o += c; }
        else if (c == L'\n') o += L"\\n";
        else if (c == L'\r') o += L"\\r";
        else if (c == L'\t') o += L"\\t";
        else o += c;
    }
    return o;
}
static std::wstring ExeNameOf(DWORD pid) {
    std::wstring p = ProcPath(pid);
    size_t s = p.find_last_of(L'\\');
    return (s == std::wstring::npos) ? p : p.substr(s + 1);
}
static std::wstring ReadUtf8File(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    DWORD size = GetFileSize(h, nullptr), n = 0;
    std::string buf(size, 0);
    if (size) ReadFile(h, &buf[0], size, &n, nullptr);
    CloseHandle(h);
    if (!n) return L"";
    int need = MultiByteToWideChar(CP_UTF8, 0, buf.data(), (int)n, nullptr, 0);
    std::wstring out(need > 0 ? need : 0, 0);
    if (need > 0) MultiByteToWideChar(CP_UTF8, 0, buf.data(), (int)n, &out[0], need);
    return out;
}
static void WriteUtf8File(const std::wstring& path, const std::wstring& text) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                           nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    int need = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string b(need > 0 ? need : 0, 0);
    if (need > 0) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &b[0], need, nullptr, nullptr);
    DWORD w = 0;
    WriteFile(h, b.data(), (DWORD)b.size(), &w, nullptr);
    CloseHandle(h);
}

static std::wstring g_statusPath, g_startedAt;

static void WriteStatusFile() {
    if (g_statusPath.empty()) return;
    std::wstring s;
    s += L"pid=" + std::to_wstring(GetCurrentProcessId()) + L"\r\n";
    s += L"backend=" + std::wstring(FileExists(g_retPath) ? L"ret" : L"taskkill") + L"\r\n";
    s += L"single_hotkey=" + g_singleKeys + L"\r\n";
    s += L"all_hotkey=" + g_allKeys + L"\r\n";
    s += L"trim=" + std::wstring(g_trim ? L"1" : L"0") + L"\r\n";
    s += L"started=" + g_startedAt + L"\r\n";
    WriteUtf8File(g_statusPath, s);
}

struct CliHit { DWORD pid; std::wstring name; bool ok; };

static bool CliSelf(DWORD pid, const std::wstring& name) {
    if (pid == 0 || pid == 4 || pid == GetCurrentProcessId()) return true;
    if (_wcsicmp(name.c_str(), g_selfName.c_str()) == 0) return true;
    return false;
}
// 显式指定目标的保护判断：--force 时只拦自己和 0/4
static bool CliBlocked(DWORD pid, const std::wstring& name) {
    if (CliSelf(pid, name)) return true;
    if (g_cliForce) return false;
    if (IsShield(name)) return true;
    std::wstring path = ProcPath(pid);
    if (path.empty()) return true;                        // 提权进程读不到路径，也杀不动
    std::wstring lpath = Lower(path);
    if (lpath.find(L"\\windowsapps\\") != std::wstring::npos) return true;
    wchar_t sysroot[MAX_PATH]; GetWindowsDirectoryW(sysroot, MAX_PATH);
    if (lpath.find(Lower(sysroot) + L"\\") == 0 && !IsInbox(name)) return true;
    return false;
}

static int CliEmit(const std::vector<CliHit>& hits, const wchar_t* verb) {
    int ok = 0, fail = 0;
    for (auto& h : hits) (h.ok ? ok : fail)++;
    if (g_cliJson) {
        std::wstring j = L"{\"action\":\"" + std::wstring(verb) + L"\",\"ok\":";
        j += (fail == 0 && !hits.empty()) ? L"true" : L"false";
        j += L",\"dry_run\":";
        j += g_cliDryRun ? L"true" : L"false";
        j += L",\"killed\":" + std::to_wstring(ok) + L",\"failed\":" + std::to_wstring(fail) + L",\"targets\":[";
        for (size_t i = 0; i < hits.size(); ++i) {
            if (i) j += L",";
            j += L"{\"pid\":" + std::to_wstring(hits[i].pid) + L",\"name\":\"" + JsonEsc(hits[i].name) +
                 L"\",\"ok\":" + (hits[i].ok ? L"true" : L"false") + L"}";
        }
        j += L"]}\r\n";
        CliJsonDoc(j);
    } else {
        for (auto& h : hits) CliOut(Fmt(L"%s\t%lu\t%s\r\n", g_cliDryRun ? L"WOULD" : (h.ok ? L"OK" : L"FAIL"), h.pid, h.name.c_str()));
        CliOut(Fmt(L"%s: 成功 %d，失败 %d\r\n", verb, ok, fail));
    }
    if (hits.empty()) return 3;
    return fail ? 1 : 0;
}

static int CliKillForeground() {
    HWND fg = GetForegroundWindow();
    if (!fg) {
        if (g_cliJson) CliJsonDoc(L"{\"action\":\"kill-foreground\",\"ok\":false,\"error\":\"no foreground window\"}\r\n");
        else CliOut(L"没有前台窗口\r\n");
        return 3;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    std::wstring name = ExeNameOf(pid);
    if (name.empty()) name = L"pid " + std::to_wstring(pid);
    bool ok = false;
    if (!CliSelf(pid, name)) ok = g_cliDryRun ? true : KillPid(pid, nullptr);
    Log(Fmt(L"cli kill-foreground: %s pid=%lu ok=%d", name.c_str(), pid, ok ? 1 : 0));
    std::vector<CliHit> hits; hits.push_back({ pid, name, ok });
    return CliEmit(hits, L"kill-foreground");
}

static int CliKillPids(const std::vector<DWORD>& pids) {
    std::vector<CliHit> hits;
    for (DWORD pid : pids) {
        std::wstring name = ExeNameOf(pid);
        if (name.empty()) name = L"pid " + std::to_wstring(pid);
        bool ok = false;
        if (!CliBlocked(pid, name)) ok = g_cliDryRun ? true : KillPid(pid, nullptr);
        Log(Fmt(L"cli kill-pid: %s pid=%lu ok=%d", name.c_str(), pid, ok ? 1 : 0));
        hits.push_back({ pid, name, ok });
    }
    return CliEmit(hits, L"kill-pid");
}

static int CliKillNames(const std::vector<std::wstring>& names) {
    std::vector<CliHit> hits;
    std::vector<ProcInfo> all = Snapshot();
    DWORD mySess = 0; ProcessIdToSessionId(GetCurrentProcessId(), &mySess);
    for (auto& p : all) {
        std::wstring want;
        bool match = false;
        for (auto& n : names) {
            std::wstring t = Lower(n);
            if (t.size() > 4 && t.substr(t.size() - 4) == L".exe") t = t.substr(0, t.size() - 4);
            std::wstring pn = Lower(p.name);
            if (pn.size() > 4 && pn.substr(pn.size() - 4) == L".exe") pn = pn.substr(0, pn.size() - 4);
            if (pn == t) { match = true; want = p.name; break; }
        }
        if (!match) continue;
        DWORD sess = 0;
        if (!ProcessIdToSessionId(p.pid, &sess) || sess != mySess) continue;
        bool ok = false;
        if (!CliBlocked(p.pid, p.name)) ok = g_cliDryRun ? true : KillPid(p.pid, nullptr);
        Log(Fmt(L"cli kill-name: %s pid=%lu ok=%d", p.name.c_str(), p.pid, ok ? 1 : 0));
        hits.push_back({ p.pid, p.name, ok });
    }
    return CliEmit(hits, L"kill-name");
}

static int CliKillAll() {
    if (!g_cliDryRun && !g_cliYes) {
        if (g_cliJson) CliJsonDoc(L"{\"action\":\"kill-all\",\"ok\":false,\"error\":\"need --yes\"}\r\n");
        else CliOut(L"kill-all 会关掉全部用户程序：先 --dry-run 看会命中谁，确认要真杀再加 --yes\r\n");
        return 2;
    }
    BuildTargets();
    std::vector<CliHit> hits;
    for (DWORD pid : g_targets) {
        std::wstring name = ExeNameOf(pid);
        bool ok = g_cliDryRun ? true : KillPid(pid, nullptr);
        hits.push_back({ pid, name, ok });
    }
    int ok = 0, fail = 0;
    for (auto& h : hits) (h.ok ? ok : fail)++;
    Log(Fmt(L"cli kill-all: targets=%d ok=%d fail=%d", (int)hits.size(), ok, fail));
    g_targets.clear();
    return CliEmit(hits, L"kill-all");
}

static int CliListTargets() {
    BuildTargets();
    std::vector<CliHit> hits;
    for (DWORD pid : g_targets) hits.push_back({ pid, ExeNameOf(pid), true });
    if (g_cliJson) {
        std::wstring j = L"{\"action\":\"list-targets\",\"count\":" + std::to_wstring(hits.size()) + L",\"targets\":[";
        for (size_t i = 0; i < hits.size(); ++i) {
            if (i) j += L",";
            j += L"{\"pid\":" + std::to_wstring(hits[i].pid) + L",\"name\":\"" + JsonEsc(hits[i].name) + L"\"}";
        }
        j += L"]}\r\n";
        CliJsonDoc(j);
    } else {
        for (auto& h : hits) CliOut(Fmt(L"%lu\t%s\r\n", h.pid, h.name.c_str()));
        CliOut(Fmt(L"共 %d 个\r\n", (int)hits.size()));
    }
    g_targets.clear();
    return 0;
}

static int CliStatus() {
    HWND h = FindWindowW(L"KillFgMain", APP_TITLE);
    bool running = h != nullptr;
    DWORD pid = 0;
    if (h) GetWindowThreadProcessId(h, &pid);
    std::wstring raw = ReadUtf8File(g_statusPath);
    std::wstring bBackend = L"?", bSingle = L"?", bAll = L"?", bTrim = L"0", bStarted = L"?";
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t e = raw.find(L'\n', pos);
        if (e == std::wstring::npos) e = raw.size();
        std::wstring line = raw.substr(pos, e - pos);
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ')) line.pop_back();
        size_t eq = line.find(L'=');
        if (eq != std::wstring::npos) {
            std::wstring k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == L"backend") bBackend = v;
            else if (k == L"single_hotkey") bSingle = v;
            else if (k == L"all_hotkey") bAll = v;
            else if (k == L"trim") bTrim = v;
            else if (k == L"started") bStarted = v;
            else if (k == L"pid" && !pid) { DWORD t = (DWORD)_wtoi(v.c_str()); if (running) pid = pid ? pid : t; }
        }
        pos = e + 1;
    }
    BuildTargets();
    int targets = (int)g_targets.size();
    g_targets.clear();
    if (g_cliJson) {
        std::wstring j = L"{\"action\":\"status\",\"running\":";
        j += running ? L"true" : L"false";
        j += L",\"pid\":" + std::to_wstring(running ? pid : 0);
        j += L",\"backend\":\"" + JsonEsc(bBackend) + L"\",\"single_hotkey\":\"" + JsonEsc(bSingle) +
             L"\",\"all_hotkey\":\"" + JsonEsc(bAll) + L"\",\"trim\":";
        j += (bTrim == L"1") ? L"true" : L"false";
        j += L",\"started\":\"" + JsonEsc(bStarted) + L"\",\"targets\":" + std::to_wstring(targets) + L"}\r\n";
        CliJsonDoc(j);
    } else {
        CliOut(Fmt(L"运行中: %s（PID %lu）\r\n", running ? L"是" : L"否", running ? pid : 0));
        CliOut(L"后端: " + bBackend + L"\r\n");
        CliOut(L"单杀键: " + bSingle + L"\r\n");
        CliOut(L"全关键: " + bAll + L"\r\n");
        CliOut(std::wstring(L"空闲修剪: ") + (bTrim == L"1" ? L"开" : L"关") + L"\r\n");
        CliOut(L"启动时间: " + bStarted + L"\r\n");
        CliOut(Fmt(L"可关闭目标: %d 个\r\n", targets));
    }
    return running ? 0 : 4;
}

static const UINT WM_KF_KILL_ALL = WM_APP + 1;
static const UINT WM_KF_CANCEL = WM_APP + 2;
static const UINT WM_KF_KILL_FOREGROUND = WM_APP + 3;

static int CliSend(const std::wstring& cmd) {
    HWND h = FindWindowW(L"KillFgMain", APP_TITLE);
    if (!h) {
        if (g_cliJson) CliJsonDoc(L"{\"action\":\"send\",\"ok\":false,\"error\":\"guard not running\"}\r\n");
        else CliOut(L"常驻实例没在跑\r\n");
        return 4;
    }
    UINT msg = 0;
    if (cmd == L"kill-all") msg = WM_KF_KILL_ALL;
    else if (cmd == L"cancel") msg = WM_KF_CANCEL;
    else if (cmd == L"kill-foreground") msg = WM_KF_KILL_FOREGROUND;
    else {
        CliOut(L"--send 只认 kill-all / kill-foreground / cancel\r\n");
        return 2;
    }
    PostMessageW(h, msg, 0, 0);
    if (g_cliJson) CliJsonDoc(L"{\"action\":\"send\",\"ok\":true,\"command\":\"" + JsonEsc(cmd) + L"\"}\r\n");
    else CliOut(L"已投递: " + cmd + L"\r\n");
    return 0;
}

static void CliHelp() {
    CliOut(
        L"KillForeground 命令行接口\r\n"
        L"\r\n"
        L"  KillForeground.exe --kill-foreground              结束当前前台窗口所属进程\r\n"
        L"  KillForeground.exe --kill-pid 1234[,5678]         结束指定 PID（可逗号分隔或重复该参数）\r\n"
        L"  KillForeground.exe --kill-name notepad[,calc]     结束同名进程（.exe 可省，大小写无关）\r\n"
        L"  KillForeground.exe --kill-all --yes                立即结束所有可关闭的用户程序（必须带 --yes）\r\n"
        L"  KillForeground.exe --list-targets                 列出 --kill-all 会命中哪些进程\r\n"
        L"  KillForeground.exe --status                       常驻实例状态（热键、后端、目标数）\r\n"
        L"  KillForeground.exe --send <命令>                  让常驻实例自己干活，命令见下\r\n"
        L"        kill-all | kill-foreground | cancel\r\n"
        L"\r\n"
        L"公共开关：\r\n"
        L"  --json     输出 JSON（UTF-8，键为英文），适合程序解析\r\n"
        L"  --quiet    不输出，只看退出码\r\n"
        L"  --dry-run  只列会命中谁，不真杀\r\n"
        L"  --force    跳过保护名单与系统目录判断（显式指定 PID/名字时用，慎用）\r\n"
        L"\r\n"
        L"退出码：0 全部成功 / 1 有失败 / 2 参数错误 / 3 没有目标 / 4 常驻实例没在跑\r\n");
}

static void StartAllClose() {
    if (g_countActive) { CancelAllClose(L"second hotkey"); return; }
    BuildTargets();
    g_countLeft = COUNTDOWN_SECS;
    g_countActive = true;
    Log(Fmt(L"kill all: targets=%d [...]", (int)g_targets.size()));
    ShowCountdown();
}

// ---------- 主窗口 ----------
LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_KF_KILL_ALL: StartAllClose(); return 0;
    case WM_KF_CANCEL: if (g_countActive) CancelAllClose(L"cli cancel"); return 0;
    case WM_KF_KILL_FOREGROUND: DoKillForeground(); return 0;
    }
    switch (m) {
    case WM_HOTKEY: {
        UINT id = (UINT)w;
        if (id >= HOT_BASE_SINGLE && id < HOT_BASE_SINGLE + 8) {
            Log(L"hotkey fired: single");
            DoKillForeground();
        } else if (id >= HOT_BASE_ALL && id < HOT_BASE_ALL + 8) {
            Log(L"hotkey fired: all");
            StartAllClose();
        }
        return 0;
    }
    case WM_TIMER:
        if (w == TIMER_TRIM) {
            SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
            Log(L"trimmed (idle)");
        } else if (w == TIMER_RETRY) {
            for (UINT i = 0; i < 8; ++i) {
                UnregisterHotKey(h, HOT_BASE_SINGLE + i);
                UnregisterHotKey(h, HOT_BASE_ALL + i);
            }
            g_singleN = BindAll(g_singleChain, HOT_BASE_SINGLE, &g_singleKeys);
            g_allN = BindAll(g_allChain, HOT_BASE_ALL, &g_allKeys);
            if ((g_singleN && g_allN) || ++g_retryCount > RETRY_MAX) KillTimer(h, TIMER_RETRY);
        } else if (w == TIMER_STATUS) {
            WriteStatusFile();
        }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    // 不声明 DPI 感知：统一在 96dpi 虚拟坐标里排版，由系统整体缩放，避免坐标空间被换算两次

    wchar_t local[MAX_PATH * 2]; local[0] = 0;
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH * 2);
    g_dir = std::wstring(local) + L"\\KillForeground";
    EnsureDir(g_dir);
    g_logPath = g_dir + L"\\killfg.log";
    g_whitelistPath = g_dir + L"\\whitelist.txt";
    g_retPath = std::wstring(local) + L"\\RustEndTask\\bin\\ret.exe";

    wchar_t self[MAX_PATH * 2]; GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    std::wstring selfPath(self);
    size_t slash = selfPath.find_last_of(L'\\');
    g_selfName = (slash == std::wstring::npos) ? selfPath : selfPath.substr(slash + 1);

    // 命令行
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring hkSingle = L"Alt+F11;Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K";
    std::wstring hkAll = L"Ctrl+Alt+Shift+Q;Ctrl+Alt+Q";
    bool listAll = false;
    int cliCmd = 0;                       // 0=无常驻以外的 CLI 动作，见下方分派
    std::vector<DWORD> cliPids;
    std::vector<std::wstring> cliNames;
    std::wstring sendCmd;
    bool cliHelp = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--hotkey" && i + 1 < argc) hkSingle = argv[++i];
        else if (a == L"--all-hotkey" && i + 1 < argc) hkAll = argv[++i];
        else if (a == L"--ret" && i + 1 < argc) g_retPath = argv[++i];
        else if (a == L"--announce") g_announce = true;
        else if (a == L"--list-all") listAll = true;
        else if (a == L"--trim") g_trim = true;
        else if (a == L"--json") g_cliJson = true;
        else if (a == L"--quiet") g_cliQuiet = true;
        else if (a == L"--force") g_cliForce = true;
        else if (a == L"--dry-run") g_cliDryRun = true;
        else if (a == L"--yes") g_cliYes = true;
        else if (a == L"--help" || a == L"-h" || a == L"/?") cliHelp = true;
        else if (a == L"--kill-foreground" || a == L"--kill-fg") cliCmd = 1;
        else if (a == L"--kill-all") cliCmd = 3;
        else if (a == L"--list-targets") cliCmd = 4;
        else if (a == L"--status") cliCmd = 5;
        else if (a == L"--kill-pid" && i + 1 < argc) {
            cliCmd = 2;
            std::wstring v = argv[++i];
            size_t p = 0;
            while (p <= v.size()) {
                size_t c = v.find(L',', p);
                if (c == std::wstring::npos) c = v.size();
                std::wstring num = v.substr(p, c - p);
                if (!num.empty()) cliPids.push_back((DWORD)_wtoi(num.c_str()));
                p = c + 1;
            }
        } else if (a == L"--kill-name" && i + 1 < argc) {
            cliCmd = 6;
            std::wstring v = argv[++i];
            size_t p = 0;
            while (p <= v.size()) {
                size_t c = v.find(L',', p);
                if (c == std::wstring::npos) c = v.size();
                std::wstring nm = v.substr(p, c - p);
                while (!nm.empty() && nm.front() == L' ') nm.erase(nm.begin());
                if (!nm.empty()) cliNames.push_back(nm);
                p = c + 1;
            }
        } else if (a == L"--send" && i + 1 < argc) { cliCmd = 7; sendCmd = argv[++i]; }
    }
    if (argv) LocalFree(argv);

    g_statusPath = g_dir + L"\\status.txt";
    {
        SYSTEMTIME st; GetLocalTime(&st);
        g_startedAt = Fmt(L"%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay,
                          st.wHour, st.wMinute, st.wSecond);
    }

    // 命令行动作：自己干完就退出，不注册热键、不抢单实例
    if (cliCmd || cliHelp || listAll) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        if (cliHelp) { CliHelp(); return 0; }
        LoadWhitelist();
        if (listAll) return CliListTargets();
        LoadWhitelist();
        switch (cliCmd) {
        case 1: return CliKillForeground();
        case 2: return CliKillPids(cliPids);
        case 3: return CliKillAll();
        case 4: return CliListTargets();
        case 5: return CliStatus();
        case 6: return CliKillNames(cliNames);
        case 7: return CliSend(sendCmd);
        default: return 2;
        }
    }

    // 单实例
    HANDLE mutex = CreateMutexW(nullptr, TRUE, MUTEX_NAME);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    // 窗口类
    WNDCLASSEXW wc; ZeroMemory(&wc, sizeof(wc)); wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainProc; wc.hInstance = hInst;
    wc.lpszClassName = L"KillFgMain";
    RegisterClassExW(&wc);

    WNDCLASSEXW wt = wc; wt.lpfnWndProc = ToastProc; wt.lpszClassName = L"KillFgToast";
    RegisterClassExW(&wt);
    WNDCLASSEXW wc2 = wc; wc2.lpfnWndProc = CountProc; wc2.lpszClassName = L"KillFgCount";
    RegisterClassExW(&wc2);

    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"KillFgMain", APP_TITLE, WS_POPUP,
                             0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;

    LoadWhitelist();
    g_singleChain = ParseChain(hkSingle);
    g_allChain = ParseChain(hkAll);

    Log(Fmt(L"start: pid=%lu backend=%s", GetCurrentProcessId(),
            FileExists(g_retPath) ? L"ret" : L"taskkill"));

    if (g_trim) SetTimer(g_hwnd, TIMER_TRIM, 60000, nullptr);

    g_singleN = BindAll(g_singleChain, HOT_BASE_SINGLE, &g_singleKeys);
    g_allN = BindAll(g_allChain, HOT_BASE_ALL, &g_allKeys);
    if (!g_singleN || !g_allN) {
        Log(L"hotkey busy, retrying every 5s");
        SetTimer(g_hwnd, TIMER_RETRY, RETRY_INTERVAL_MS, nullptr);
    }

    WriteStatusFile();
    SetTimer(g_hwnd, TIMER_STATUS, 30000, nullptr);

    if (g_announce) {
        ShowToast(L"单杀 " + g_singleKeys + L"   全关 " + g_allKeys, RGB(32, 32, 32), 2600);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (mutex) CloseHandle(mutex);
    return 0;
}