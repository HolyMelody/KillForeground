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
static UINT g_singleId = 0, g_allId = 0;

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

static bool BindHotkey(const std::vector<Hotkey>& chain, UINT id, std::wstring* bound) {
    for (const auto& hk : chain) {
        if (RegisterHotKey(g_hwnd, id, hk.mods, hk.vk)) {
            if (bound) *bound = hk.text;
            Log(L"hotkey bound: " + hk.text + Fmt(L" (id=%u)", id));
            return true;
        }
    }
    return false;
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
    if (!fg) { ShowToast(L"没找到前台窗口", RGB(90, 30, 30), 2200); return; }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == 0 || pid == GetCurrentProcessId()) {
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

// ---------- 主窗口 ----------
LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_HOTKEY: {
        UINT id = (UINT)w;
        if (id == ID_HOT_SINGLE) {
            DoKillForeground();
        } else if (id == ID_HOT_ALL) {
            if (g_countActive) { CancelAllClose(L"second hotkey"); }
            else {
                BuildTargets();
                g_countLeft = COUNTDOWN_SECS;
                g_countActive = true;
                Log(Fmt(L"kill all: targets=%d [...]", (int)g_targets.size()));
                ShowCountdown();
            }
        }
        return 0;
    }
    case WM_TIMER:
        if (w == TIMER_TRIM) {
            SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
            Log(L"trimmed (idle)");
        } else if (w == TIMER_RETRY) {
            if (!g_singleId && BindHotkey(g_singleChain, ID_HOT_SINGLE, &g_singleKeys)) g_singleId = ID_HOT_SINGLE;
            if (!g_allId && BindHotkey(g_allChain, ID_HOT_ALL, &g_allKeys)) g_allId = ID_HOT_ALL;
            if ((g_singleId && g_allId) || ++g_retryCount > RETRY_MAX) KillTimer(h, TIMER_RETRY);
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
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--hotkey" && i + 1 < argc) hkSingle = argv[++i];
        else if (a == L"--all-hotkey" && i + 1 < argc) hkAll = argv[++i];
        else if (a == L"--ret" && i + 1 < argc) g_retPath = argv[++i];
        else if (a == L"--announce") g_announce = true;
        else if (a == L"--list-all") listAll = true;
        else if (a == L"--trim") g_trim = true;
    }
    if (argv) LocalFree(argv);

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

    if (listAll) {
        BuildTargets();
        std::wstring out;
        for (DWORD pid : g_targets) {
            std::wstring p = ProcPath(pid);
            size_t s = p.find_last_of(L'\\');
            out += Fmt(L"%lu\t%s\t%s\r\n", pid, (s == std::wstring::npos ? p : p.substr(s + 1)).c_str(), p.c_str());
        }
        wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
        std::wstring f = std::wstring(tmp) + L"killfg_list.txt";
        HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            int need = WideCharToMultiByte(CP_UTF8, 0, out.c_str(), -1, nullptr, 0, nullptr, nullptr);
            std::string u(need > 0 ? need - 1 : 0, 0);
            if (need > 1) WideCharToMultiByte(CP_UTF8, 0, out.c_str(), -1, &u[0], need, nullptr, nullptr);
            DWORD n; WriteFile(h, u.data(), (DWORD)u.size(), &n, nullptr);
            CloseHandle(h);
        }
        return 0;
    }

    if (g_trim) SetTimer(g_hwnd, TIMER_TRIM, 60000, nullptr);

    bool ok1 = BindHotkey(g_singleChain, ID_HOT_SINGLE, &g_singleKeys);
    if (ok1) g_singleId = ID_HOT_SINGLE;
    bool ok2 = BindHotkey(g_allChain, ID_HOT_ALL, &g_allKeys);
    if (ok2) g_allId = ID_HOT_ALL;
    if (!ok1 || !ok2) {
        Log(L"hotkey busy, retrying every 5s");
        SetTimer(g_hwnd, TIMER_RETRY, RETRY_INTERVAL_MS, nullptr);
    }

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