// KillForeground v2 — 纯 Win32 / C++，无 .NET、无第三方依赖、无外部 exe
//
// 只做三件事：
//   1. Alt+F11            结束前台窗口所属进程（连子进程）
//   2. Ctrl+Alt+Shift+Q   5 秒倒计时后关闭全部可关闭的程序（可取消）
//   3. 命令行接口          给别的程序调用（--kill-pid / --kill-all / --status / --send ...）
//
// 杀进程直接走系统 API（OpenProcess + TerminateProcess + Toolhelp 遍历子进程），
// 不再起 ret.exe / taskkill.exe。没有轮询、没有键盘钩子、没有卡死监控。
//
// 编译（必须带 -mwindows，否则会当控制台程序弹黑框）：
//   g++ -std=c++17 -municode -mwindows -Os -s -static -Wall
//       -o KillForeground.exe KillForeground.cpp
//       -luser32 -lgdi32 -lshell32 -lpsapi -ladvapi32

#define _WIN32_WINNT 0x0601
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <vector>
#include <string>
#include <algorithm>

// ---------- 常量 ----------
static const wchar_t* APP_TITLE = L"KillForeground";
static const wchar_t* MUTEX_NAME = L"KillForegroundHotkey_SingleInstance";
static const wchar_t* MAIN_CLASS = L"KillFgMain";       // 别的程序靠这两个找窗口发消息
static const wchar_t* TOAST_CLASS = L"KillFgToast";
static const wchar_t* COUNT_CLASS = L"KillFgCount";
static const wchar_t* MENU_CLASS = L"KillFgMenu";

static const UINT HOT_BASE_SINGLE = 0x4B50;   // 单杀键占 0x4B50..0x4B57
static const UINT HOT_BASE_ALL = 0x4B60;      // 全关键占 0x4B60..0x4B67
static const UINT TIMER_TOAST = 2;
static const UINT TIMER_RETRY = 4;
static const UINT TIMER_COUNT = 3;

static const UINT WM_KF_KILL_ALL = WM_APP + 1;        // 开始倒计时关全部
static const UINT WM_KF_CANCEL = WM_APP + 2;          // 取消倒计时
static const UINT WM_KF_KILL_FOREGROUND = WM_APP + 3; // 杀前台
static const UINT WM_KF_RELOAD = WM_APP + 4;          // 重新读设置（热键）
static const UINT WM_KF_QUIT = WM_APP + 5;            // 退出常驻实例
static const UINT WM_KF_TRAY = WM_APP + 6;            // 托盘图标回调
static const UINT WM_KF_TITLEMENU = WM_APP + 7;       // 标题栏右键：弹自己的菜单
static const UINT WM_KF_MENUCMD = WM_APP + 8;         // 菜单选中了哪一项

// 标题栏菜单命令
static const int IDM_TB_KILL = 201;
static const int IDM_TB_RESTORE = 202;
static const int IDM_TB_MIN = 203;
static const int IDM_TB_MAX = 204;
static const int IDM_TB_CLOSE = 205;

// 托盘菜单命令
static const int IDM_KILL_FG = 101;
static const int IDM_KILL_ALL = 102;
static const int IDM_RELOAD = 103;
static const int IDM_SETTINGS = 104;
static const int IDM_LOGFILE = 105;
static const int IDM_EXIT = 106;

static const wchar_t* DEFAULT_SINGLE = L"Alt+F11;Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K";
static const wchar_t* DEFAULT_ALL = L"Ctrl+Alt+Shift+Q;Ctrl+Alt+Q";

static const int COUNTDOWN_SECS = 5;
static const int RETRY_INTERVAL_MS = 5000;
static const int RETRY_MAX = 36;

// ---------- 全局 ----------
static std::wstring g_dir, g_logPath, g_whitelistPath, g_statusPath, g_settingsPath;
static std::wstring g_selfName, g_startedAt;
static HWND g_hwnd = nullptr, g_toastWnd = nullptr, g_countWnd = nullptr;
static bool g_announce = false;
static int g_singleN = 0, g_allN = 0, g_retryCount = 0;
static std::wstring g_singleKeys, g_allKeys;
static std::vector<std::wstring> g_whiteNames, g_whitePaths;
static std::vector<DWORD> g_targets;
static int g_countLeft = 0;
static bool g_countActive = false;
static COLORREF g_toastBg = RGB(32, 32, 32);
static DWORD g_countShownTick = 0;
static bool g_cliQuiet = false, g_cliJson = false, g_cliDryRun = false, g_cliYes = false;
static bool g_trayAdded = false;
static HICON g_trayIcon = nullptr;
static UINT g_taskbarCreatedMsg = 0;   // explorer 重启后要重新加图标
static HHOOK g_mouseHook = nullptr;    // 低级鼠标钩子：只在标题栏松开右键时做判断
static bool g_titlebarMenu = true;     // settings.ini 里 titlebar_menu=off 可整体关掉

struct Hotkey { UINT mods; UINT vk; std::wstring text; };
static std::vector<Hotkey> g_singleChain, g_allChain;
struct ProcInfo { DWORD pid; DWORD ppid; std::wstring name; };

// ---------- 基础工具 ----------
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
static void WriteTextFile(const std::wstring& path, const std::wstring& text, bool utf8) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    UINT cp = utf8 ? CP_UTF8 : GetACP();
    int need = WideCharToMultiByte(cp, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string b(need > 0 ? need : 0, 0);
    if (need > 0) WideCharToMultiByte(cp, 0, text.c_str(), (int)text.size(), &b[0], need, nullptr, nullptr);
    DWORD w = 0;
    WriteFile(h, b.data(), (DWORD)b.size(), &w, nullptr);
    CloseHandle(h);
}

// ---------- 键表设置文件（settings.ini） ----------
// 只有两行有用，其余是给人看的注释。改完不用重启，托盘菜单点「重新读取设置」即可。
static std::wstring ReadWholeFileUtf8(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    std::string raw;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof(buf), &got, nullptr) && got > 0) raw.append(buf, got);
    CloseHandle(f);
    if (raw.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, raw.data(), (int)raw.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, raw.data(), (int)raw.size(), &w[0], n);
    if (!w.empty() && w[0] == 0xFEFF) w.erase(0, 1);   // 记事本会加 BOM
    return w;
}
static std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}
// 读设置；文件不存在就写一份默认的，方便用户直接用记事本改
static void LoadSettings(std::wstring* single, std::wstring* all) {
    std::wstring text = ReadWholeFileUtf8(g_settingsPath);
    if (text.empty()) {
        std::wstring def = L"; KillForeground 设置\r\n"
                           L"; 单杀/全关都可以写多条候选，用分号隔开，靠前的显示在菜单里\r\n"
                           L"; 键名写法：Ctrl+Alt+K、Alt+F11、Win+Shift+X，F1-F24 也可以\r\n"
                           L"; titlebar_menu=off 可以关掉窗口标题栏右键菜单\r\n"
                           L"; 改完在托盘图标上右键 -> 重新读取设置（不用重启）\r\n"
                           L"single_hotkey=" + std::wstring(DEFAULT_SINGLE) + L"\r\n"
                           L"all_hotkey=" + std::wstring(DEFAULT_ALL) + L"\r\n"
                           L"titlebar_menu=on\r\n";
        WriteTextFile(g_settingsPath, def, true);
        *single = DEFAULT_SINGLE;
        *all = DEFAULT_ALL;
        return;
    }
    size_t p = 0;
    while (p <= text.size()) {
        size_t e = text.find(L'\n', p);
        if (e == std::wstring::npos) e = text.size();
        std::wstring line = Trim(text.substr(p, e - p));
        p = e + 1;
        if (line.empty() || line[0] == L';' || line[0] == L'#') continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring k = Lower(Trim(line.substr(0, eq)));
        std::wstring v = Trim(line.substr(eq + 1));
        if (v.empty()) continue;
        if (k == L"single_hotkey") *single = v;
        else if (k == L"all_hotkey") *all = v;
    }
}
static void SaveSettings(const std::wstring& single, const std::wstring& all) {
    std::wstring text = L"; KillForeground 设置\r\n"
                        L"; 单杀/全关都可以写多条候选，用分号隔开，靠前的显示在菜单里\r\n"
                        L"; 键名写法：Ctrl+Alt+K、Alt+F11、Win+Shift+X，F1-F24 也可以\r\n"
                        L"; 改完在托盘图标上右键 -> 重新读取设置（不用重启）\r\n"
                        L"single_hotkey=" + single + L"\r\n"
                        L"all_hotkey=" + all + L"\r\n" +
                        (g_titlebarMenu ? L"titlebar_menu=on\r\n" : L"titlebar_menu=off\r\n");
    WriteTextFile(g_settingsPath, text, true);
}

// ---------- 进程信息 ----------
static std::wstring ProcPath(DWORD pid) {
    wchar_t buf[MAX_PATH * 4]; DWORD len = MAX_PATH * 4;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, buf, &len)) out.assign(buf, len);
    CloseHandle(h);
    return out;
}
static std::wstring BaseName(const std::wstring& p) {
    size_t s = p.find_last_of(L'\\');
    return (s == std::wstring::npos) ? p : p.substr(s + 1);
}
static std::wstring ProcName(DWORD pid) {
    std::wstring n = BaseName(ProcPath(pid));
    if (n.empty()) n = L"pid " + std::to_wstring(pid);
    return n;
}
static std::wstring ProcTitle(HWND hwnd) {
    wchar_t buf[512]; buf[0] = 0;
    GetWindowTextW(hwnd, buf, 511);
    return std::wstring(buf);
}
static std::vector<ProcInfo> Snapshot() {
    std::vector<ProcInfo> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe; ZeroMemory(&pe, sizeof(pe)); pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            ProcInfo p; p.pid = pe.th32ProcessID; p.ppid = pe.th32ParentProcessID; p.name = pe.szExeFile;
            out.push_back(p);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return out;
}

// ---------- 杀进程（系统 API，无外部 exe） ----------
// 只杀一个，不做子树。TerminateProcess 对提权/系统进程会失败，返回 false 即可，不重试。
static bool KillOne(DWORD pid) {
    if (pid <= 4 || pid == GetCurrentProcessId()) return false;
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    BOOL ok = TerminateProcess(h, 1);
    if (ok) WaitForSingleObject(h, 300);
    CloseHandle(h);
    return ok != FALSE;
}

// 杀整棵子树：先按快照把子进程收集出来，再从叶子往根杀。
// 反过来（先杀父）会让子进程被系统重新挂到别的父进程下，就找不回来了。
static bool KillTree(DWORD rootPid, int* okCount, int* failCount) {
    std::vector<ProcInfo> all = Snapshot();
    std::vector<DWORD> order;
    order.push_back(rootPid);
    for (size_t i = 0; i < order.size() && order.size() < 4000; ++i) {
        DWORD parent = order[i];
        for (auto& x : all)
            if (x.ppid == parent && x.pid != parent && x.pid != 0 && x.pid != 4)
                order.push_back(x.pid);
    }
    bool rootOk = false;
    for (auto it = order.rbegin(); it != order.rend(); ++it) {
        bool ok = KillOne(*it);
        if (ok) { if (okCount) (*okCount)++; } else { if (failCount) (*failCount)++; }
        if (*it == rootPid) rootOk = ok;
    }
    return rootOk;
}

// ---------- 保护名单 ----------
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
static bool IsShield(const std::wstring& name) {
    for (auto* s : SHIELD) if (_wcsicmp(name.c_str(), s) == 0) return true;
    return false;
}
static bool IsInbox(const std::wstring& name) {
    for (auto* s : INBOX_APPS) if (_wcsicmp(name.c_str(), s) == 0) return true;
    return false;
}

// 白名单：一行一个，'#' 开头是注释；name 精确匹配，path: 后面跟路径片段
static void LoadWhitelist() {
    g_whiteNames.clear(); g_whitePaths.clear();
    HANDLE h = CreateFileW(g_whitelistPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD size = GetFileSize(h, nullptr), n = 0;
    std::string buf(size, 0);
    if (size) ReadFile(h, &buf[0], size, &n, nullptr);
    CloseHandle(h);
    if (!n) return;
    int need = MultiByteToWideChar(CP_UTF8, 0, buf.data(), (int)n, nullptr, 0);
    std::wstring text(need > 0 ? need : 0, 0);
    if (need <= 0) return;
    MultiByteToWideChar(CP_UTF8, 0, buf.data(), (int)n, &text[0], need);

    size_t pos = 0;
    while (pos <= text.size()) {
        size_t e = text.find(L'\n', pos);
        if (e == std::wstring::npos) e = text.size();
        std::wstring line = text.substr(pos, e - pos);
        pos = e + 1;
        while (!line.empty() && (line.back() == L'\r' || line.back() == L' ' || line.back() == L'\t')) line.pop_back();
        while (!line.empty() && (line.front() == L' ' || line.front() == L'\t')) line.erase(line.begin());
        if (line.empty() || line[0] == L'#') continue;
        if (line.rfind(L"path:", 0) == 0) g_whitePaths.push_back(Lower(line.substr(5)));
        else {
            std::wstring nm = Lower(line);
            if (nm.size() > 4 && nm.substr(nm.size() - 4) == L".exe") nm = nm.substr(0, nm.size() - 4);
            g_whiteNames.push_back(nm);
        }
    }
}
static bool IsWhitelisted(const std::wstring& name, const std::wstring& path) {
    std::wstring nm = Lower(name);
    if (nm.size() > 4 && nm.substr(nm.size() - 4) == L".exe") nm = nm.substr(0, nm.size() - 4);
    for (auto& w : g_whiteNames) if (nm == w) return true;
    std::wstring lp = Lower(path);
    for (auto& w : g_whitePaths) if (!w.empty() && lp.find(w) != std::wstring::npos) return true;
    return false;
}

// ---------- 关闭全部：算出该关谁 ----------
static std::wstring Ancestors(const std::vector<ProcInfo>& all, DWORD pid, int depth) {
    std::wstring out;
    DWORD cur = pid;
    for (int i = 0; i < depth && cur; ++i) {
        DWORD next = 0;
        for (auto& p : all) {
            if (p.pid == cur) { next = p.ppid; out += Lower(p.name) + L"|"; break; }
        }
        cur = next;
    }
    return out;
}
static void BuildTargets() {
    g_targets.clear();
    LoadWhitelist();
    std::vector<ProcInfo> all = Snapshot();
    DWORD mySess = 0; ProcessIdToSessionId(GetCurrentProcessId(), &mySess);
    wchar_t sysroot[MAX_PATH]; GetWindowsDirectoryW(sysroot, MAX_PATH);
    std::wstring sysRootLower = Lower(sysroot);

    for (auto& p : all) {
        if (p.pid == 0 || p.pid == 4 || p.pid == GetCurrentProcessId()) continue;
        if (_wcsicmp(p.name.c_str(), g_selfName.c_str()) == 0) continue;
        if (IsShield(p.name)) continue;

        DWORD sess = 0;
        if (!ProcessIdToSessionId(p.pid, &sess) || sess != mySess) continue;

        std::wstring path = ProcPath(p.pid);
        if (path.empty()) continue;                          // 读不到路径（提权进程），跳过
        std::wstring lpath = Lower(path);
        if (lpath.find(L"\\windowsapps\\") != std::wstring::npos) continue;
        if (lpath.find(sysRootLower + L"\\") == 0 && !IsInbox(p.name)) continue;
        if (IsWhitelisted(p.name, path)) continue;

        // 祖辈里有被保护的进程（例如豆包拉起的子进程）就不动
        std::wstring anc = Ancestors(all, p.pid, 20);
        bool blocked = false;
        for (auto* s : SHIELD) {
            std::wstring sn = Lower(s);
            if (sn.size() > 4 && sn.substr(sn.size() - 4) == L".exe") sn = sn.substr(0, sn.size() - 4);
            if (anc.find(sn + L"|") != std::wstring::npos) { blocked = true; break; }
        }
        if (blocked) continue;
        for (auto& w : g_whiteNames)
            if (anc.find(w + L".exe|") != std::wstring::npos) { blocked = true; break; }
        if (blocked) continue;

        g_targets.push_back(p.pid);
    }
    std::sort(g_targets.begin(), g_targets.end());
    g_targets.erase(std::unique(g_targets.begin(), g_targets.end()), g_targets.end());
}

// ---------- 顺手修剪 ret-host 的工作集 ----------
// ret-host 常驻 25 MB 是 UIA/COM 的共享页，私有只有 4 MB。修剪只是把页交还系统，
// 下次用它再读回来。这是可选优化：找不到进程就什么都不做。
static void TrimSelf();
static void TitleMenuSync();

static void TrimByName(const wchar_t* exeName, bool logIt) {
    std::vector<ProcInfo> all = Snapshot();
    for (auto& p : all) {
        if (_wcsicmp(p.name.c_str(), exeName) != 0) continue;
        HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p.pid);
        if (!h) continue;
        if (SetProcessWorkingSetSize(h, (SIZE_T)-1, (SIZE_T)-1) && logIt)
            Log(Fmt(L"trimmed: %s pid=%lu", exeName, p.pid));
        CloseHandle(h);
    }
}

// ---------- 提示条 ----------
// 缩放/远程桌面会让 CreateWindow 的尺寸被额外缩放，按"请求 vs 实际"反推一次。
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
        HBRUSH br = CreateSolidBrush(g_toastBg);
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
    g_toastBg = bg;
    HDC screen = GetDC(nullptr);
    HFONT f = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Microsoft YaHei");
    HGDIOBJ old = SelectObject(screen, f);
    SIZE sz; GetTextExtentPoint32W(screen, text.c_str(), (int)text.size(), &sz);
    SelectObject(screen, old); DeleteObject(f); ReleaseDC(nullptr, screen);

    int w = sz.cx + 60, h = 62;
    g_toastWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
                                 TOAST_CLASS, text.c_str(), WS_POPUP,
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
        // 窗口可能正好弹在指针下方，显示不满 400ms 的点击不算数，否则会"自动取消"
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
                                 COUNT_CLASS, L"confirm", WS_POPUP,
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

static void ExecuteAllClose() {
    g_countActive = false;
    if (g_countWnd) { DestroyWindow(g_countWnd); g_countWnd = nullptr; }
    int ok = 0, fail = 0;
    for (DWORD pid : g_targets) KillTree(pid, &ok, &fail);
    Log(Fmt(L"kill all: targets=%d ok=%d fail=%d", (int)g_targets.size(), ok, fail));
    ShowToast(Fmt(L"已关闭 %d 个程序", ok), RGB(32, 32, 32), 2000);
    g_targets.clear();
    TrimByName(L"ret-host.exe", false);
}

static void StartAllClose() {
    if (g_countActive) { CancelAllClose(L"second hotkey"); return; }
    BuildTargets();
    g_countLeft = COUNTDOWN_SECS;
    g_countActive = true;
    Log(Fmt(L"kill all: targets=%d [...]", (int)g_targets.size()));
    ShowCountdown();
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
    std::wstring name = ProcName(pid);
    int ok = 0, fail = 0;
    bool killed = KillTree(pid, &ok, &fail);
    Log(Fmt(L"%s: %s pid=%lu tree_ok=%d tree_fail=%d title=%s", killed ? L"killed" : L"kill FAILED",
            name.c_str(), pid, ok, fail, title.empty() ? L"(无标题)" : title.c_str()));
    if (killed) ShowToast(Fmt(L"已结束 %s (PID %lu)", name.c_str(), pid), RGB(32, 32, 32), 1800);
    else        ShowToast(Fmt(L"没能结束 %s（权限不足或已退出）", name.c_str()), RGB(96, 30, 30), 2600);
    TrimByName(L"ret-host.exe", false);
}

// 把自己不用的工作集还给系统：只调一次系统 API，不挂定时器。
static void TrimSelf() {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

// ---------- 热键 ----------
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
// 整条候选链全部注册：某个键被前台程序的钩子吞掉时，别的键还能用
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

// ---------- 状态文件（只在启动/重绑时写一次，不做定时刷新） ----------
static void WriteStatusFile() {
    if (g_statusPath.empty()) return;
    std::wstring s;
    s += L"pid=" + std::to_wstring(GetCurrentProcessId()) + L"\r\n";
    s += L"backend=native\r\n";
    s += L"single_hotkey=" + g_singleKeys + L"\r\n";
    s += L"all_hotkey=" + g_allKeys + L"\r\n";
    s += std::wstring(L"titlebar_menu=") + (g_titlebarMenu ? L"on\r\n" : L"off\r\n");
    s += L"started=" + g_startedAt + L"\r\n";
    WriteTextFile(g_statusPath, s, true);
}

// ---------- 命令行接口 ----------
static UINT OutCodePage() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD t = (h && h != INVALID_HANDLE_VALUE) ? GetFileType(h) : FILE_TYPE_UNKNOWN;
    if (t == FILE_TYPE_CHAR) { UINT cp = GetConsoleOutputCP(); if (cp) return cp; }
    return CP_UTF8;   // 被管道/文件接走时统一 UTF-8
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
static void CliJson(const std::wstring& s) { if (!g_cliQuiet) CliWrite(s, CP_UTF8); }
static std::wstring JsonEsc(const std::wstring& s) {
    std::wstring o;
    for (wchar_t c : s) {
        if (c == L'"' || c == L'\\') { o += L'\\'; o += c; }
        else if (c == L'\n') o += L"\\n";
        else if (c == L'\r') o += L"\\r";
        else o += c;
    }
    return o;
}

struct CliHit { DWORD pid; std::wstring name; bool ok; };
static int CliEmit(const std::vector<CliHit>& hits, const wchar_t* verb) {
    int ok = 0, fail = 0;
    for (auto& h : hits) (h.ok ? ok : fail)++;
    if (g_cliJson) {
        std::wstring j = L"{\"action\":\"" + std::wstring(verb) + L"\",\"ok\":";
        j += (fail == 0 && !hits.empty()) ? L"true" : L"false";
        j += g_cliDryRun ? L",\"dry_run\":true" : L",\"dry_run\":false";
        j += L",\"killed\":" + std::to_wstring(ok) + L",\"failed\":" + std::to_wstring(fail) + L",\"targets\":[";
        for (size_t i = 0; i < hits.size(); ++i) {
            if (i) j += L",";
            j += L"{\"pid\":" + std::to_wstring(hits[i].pid) + L",\"name\":\"" + JsonEsc(hits[i].name) +
                 L"\",\"ok\":" + (hits[i].ok ? L"true" : L"false") + L"}";
        }
        j += L"]}\r\n";
        CliJson(j);
    } else {
        for (auto& h : hits)
            CliOut(Fmt(L"%s\t%lu\t%s\r\n", g_cliDryRun ? L"WOULD" : (h.ok ? L"OK" : L"FAIL"), h.pid, h.name.c_str()));
        CliOut(Fmt(L"%s: 成功 %d，失败 %d\r\n", verb, ok, fail));
    }
    if (hits.empty()) return 3;
    return fail ? 1 : 0;
}
static bool ExplicitOk(DWORD pid, const std::wstring& name) {
    if (pid <= 4 || pid == GetCurrentProcessId()) return false;
    if (_wcsicmp(name.c_str(), g_selfName.c_str()) == 0) return false;
    return !IsShield(name);
}

static int CliKillForeground() {
    HWND fg = GetForegroundWindow();
    if (!fg) {
        if (g_cliJson) CliJson(L"{\"action\":\"kill-foreground\",\"ok\":false,\"error\":\"no foreground window\"}\r\n");
        else CliOut(L"没有前台窗口\r\n");
        return 3;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    std::wstring name = ProcName(pid);
    bool ok = false;
    if (ExplicitOk(pid, name)) ok = g_cliDryRun ? true : KillTree(pid, nullptr, nullptr);
    Log(Fmt(L"cli kill-foreground: %s pid=%lu ok=%d", name.c_str(), pid, ok ? 1 : 0));
    std::vector<CliHit> hits; hits.push_back({ pid, name, ok });
    return CliEmit(hits, L"kill-foreground");
}
static int CliKillPids(const std::vector<DWORD>& pids) {
    std::vector<CliHit> hits;
    for (DWORD pid : pids) {
        std::wstring name = ProcName(pid);
        bool ok = false;
        if (ExplicitOk(pid, name)) ok = g_cliDryRun ? true : KillTree(pid, nullptr, nullptr);
        Log(Fmt(L"cli kill-pid: %s pid=%lu ok=%d", name.c_str(), pid, ok ? 1 : 0));
        hits.push_back({ pid, name, ok });
    }
    return CliEmit(hits, L"kill-pid");
}
static int CliKillAll() {
    if (!g_cliDryRun && !g_cliYes) {
        if (g_cliJson) CliJson(L"{\"action\":\"kill-all\",\"ok\":false,\"error\":\"need --yes\"}\r\n");
        else CliOut(L"kill-all 会关掉全部用户程序：先 --dry-run 看会命中谁，确认要真杀再加 --yes\r\n");
        return 2;
    }
    BuildTargets();
    std::vector<CliHit> hits;
    for (DWORD pid : g_targets) {
        std::wstring name = ProcName(pid);
        bool ok;
        if (g_cliDryRun) ok = true;
        else { int k = 0, f = 0; ok = KillTree(pid, &k, &f); }
        hits.push_back({ pid, name, ok });
    }
    int ok = 0, fail = 0;
    for (auto& h : hits) (h.ok ? ok : fail)++;
    Log(Fmt(L"cli kill-all: targets=%d ok=%d fail=%d", (int)hits.size(), ok, fail));
    g_targets.clear();
    return CliEmit(hits, L"kill-all");
}
static std::wstring ReadStatusField(const wchar_t* key) {
    if (g_statusPath.empty()) return L"";
    HANDLE f = CreateFileW(g_statusPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    char buf[2048] = {0};
    DWORD got = 0;
    ReadFile(f, buf, sizeof(buf) - 1, &got, nullptr);
    CloseHandle(f);
    int n = MultiByteToWideChar(CP_UTF8, 0, buf, (int)got, nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, buf, (int)got, &w[0], n);
    std::wstring k = std::wstring(key) + L"=";
    size_t p = w.find(k);
    if (p == std::wstring::npos) return L"";
    p += k.size();
    size_t e = w.find_first_of(L"\r\n", p);
    return w.substr(p, e == std::wstring::npos ? std::wstring::npos : e - p);
}
static int CliStatus() {
    HWND h = FindWindowW(MAIN_CLASS, APP_TITLE);
    bool running = h != nullptr;
    DWORD pid = 0;
    if (h) GetWindowThreadProcessId(h, &pid);
    BuildTargets();                      // 这一行的成本是几次枚举，可以接受
    int targets = (int)g_targets.size();
    g_targets.clear();
    // 自己不是常驻实例，热键链是空的，改从 status.txt 取（常驻实例启动时写入）
    std::wstring single = g_singleKeys, all = g_allKeys;
    if (single.empty()) single = ReadStatusField(L"single_hotkey");
    if (all.empty()) all = ReadStatusField(L"all_hotkey");
    if (single.empty()) single = L"(未知)";
    if (all.empty()) all = L"(未知)";
    std::wstring tb = g_titlebarMenu ? std::wstring(L"on") : std::wstring(L"off");
    { std::wstring f = ReadStatusField(L"titlebar_menu"); if (!f.empty()) tb = f; }
    if (g_cliJson) {
        std::wstring j = L"{\"action\":\"status\",\"running\":";
        j += running ? L"true" : L"false";
        j += L",\"pid\":" + std::to_wstring(running ? pid : 0);
        j += L",\"backend\":\"native\",\"single_hotkey\":\"" + JsonEsc(single) +
             L"\",\"all_hotkey\":\"" + JsonEsc(all) + L"\",\"titlebar_menu\":\"" + JsonEsc(tb) + L"\",\"targets\":" + std::to_wstring(targets) + L"}\r\n";
        CliJson(j);
    } else {
        CliOut(Fmt(L"运行中: %s（PID %lu）\r\n", running ? L"是" : L"否", running ? pid : 0));
        CliOut(L"后端: native（直接调系统 API，不依赖 ret.exe）\r\n");
        CliOut(L"单杀键: " + single + L"\r\n");
        CliOut(L"全关键: " + all + L"\r\n");
        CliOut(L"标题栏右键菜单: " + tb + L"\r\n");
        CliOut(Fmt(L"可关闭目标: %d 个\r\n", targets));
    }
    return running ? 0 : 4;
}
static int CliSend(const std::wstring& cmd) {
    HWND h = FindWindowW(MAIN_CLASS, APP_TITLE);
    if (!h) {
        if (g_cliJson) CliJson(L"{\"action\":\"send\",\"ok\":false,\"error\":\"guard not running\"}\r\n");
        else CliOut(L"常驻实例没在跑\r\n");
        return 4;
    }
    UINT msg = 0;
    if (cmd == L"kill-all") msg = WM_KF_KILL_ALL;
    else if (cmd == L"cancel") msg = WM_KF_CANCEL;
    else if (cmd == L"kill-foreground") msg = WM_KF_KILL_FOREGROUND;
    else { CliOut(L"--send 只认 kill-all / kill-foreground / cancel\r\n"); return 2; }
    PostMessageW(h, msg, 0, 0);
    if (g_cliJson) CliJson(L"{\"action\":\"send\",\"ok\":true,\"command\":\"" + JsonEsc(cmd) + L"\"}\r\n");
    else CliOut(L"已投递: " + cmd + L"\r\n");
    return 0;
}
static void CliHelp() {
    CliOut(
        L"KillForeground — 结束前台程序 / 关闭全部用户程序\r\n"
        L"\r\n"
        L"  KillForeground.exe --kill-foreground              结束当前前台窗口所属进程（连子进程）\r\n"
        L"  KillForeground.exe --kill-pid 1234[,5678]         结束指定 PID（连子进程）\r\n"
        L"  KillForeground.exe --kill-all --yes               立即结束所有可关闭的用户程序\r\n"
        L"  KillForeground.exe --status                       常驻实例状态\r\n"
        L"  KillForeground.exe --send <命令>                  让常驻实例干活\r\n"
        L"        kill-all | kill-foreground | cancel\r\n"
        L"\r\n"
        L"改热键（写进 settings.ini，并让常驻实例立即生效）：\r\n"
        L"  KillForeground.exe --set-hotkey \"Ctrl+Shift+F9\"           单杀键\r\n"
        L"  KillForeground.exe --set-all-hotkey \"Ctrl+Shift+F10\"      全关键\r\n"
        L"  多条候选用分号隔开：\"Alt+F11;Ctrl+Alt+K\"\r\n"
        L"  KillForeground.exe --reload                       只重新读一遍 settings.ini\r\n"
        L"  KillForeground.exe --quit                         退出常驻实例（托盘图标一起消失）\r\n"
        L"\r\n"
        L"公共开关：--json（UTF-8）  --quiet（只留退出码）  --dry-run（只列不杀）\r\n"
        L"退出码：0 成功 / 1 有失败 / 2 参数错 / 3 没目标 / 4 常驻没在跑\r\n");
}

// ---------- 托盘图标（纯 Win32，无资源文件） ----------
// 图标是画出来的：近黑圆角方块 + 朱红叉。洋红当透明色键，画完统一刷 alpha。
static HICON MakeTrayIcon() {
    int S = GetSystemMetrics(SM_CXSMICON);
    if (S < 16) S = 16;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    BITMAPINFO bi; ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = S;
    bi.bmiHeader.biHeight = -S;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HICON icon = nullptr;
    if (color && bits) {
        HGDIOBJ oldBmp = SelectObject(dc, color);
        RECT all = {0, 0, S, S};
        HBRUSH key = CreateSolidBrush(RGB(255, 0, 255));
        FillRect(dc, &all, key);
        DeleteObject(key);

        HBRUSH bg = CreateSolidBrush(RGB(26, 26, 26));
        HPEN noPen = (HPEN)GetStockObject(NULL_PEN);
        HGDIOBJ ob = SelectObject(dc, bg), op = SelectObject(dc, noPen);
        RoundRect(dc, 0, 0, S, S, S / 2, S / 2);
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(bg);

        HPEN pen = CreatePen(PS_SOLID, S >= 24 ? 3 : 2, RGB(240, 80, 70));
        op = SelectObject(dc, pen);
        int a = S / 4, b = S - S / 4 - 1;
        MoveToEx(dc, a, a, nullptr); LineTo(dc, b, b);
        MoveToEx(dc, b, a, nullptr); LineTo(dc, a, b);
        SelectObject(dc, op);
        DeleteObject(pen);

        unsigned char* px = (unsigned char*)bits;
        for (int i = 0; i < S * S; ++i) {
            unsigned char* q = px + i * 4;                 // BGRA
            bool isKey = (q[2] > 240 && q[1] < 20 && q[0] > 240);
            q[3] = isKey ? 0 : 255;
            if (isKey) { q[0] = q[1] = q[2] = 0; }
        }
        SelectObject(dc, oldBmp);

        HBITMAP mask = CreateBitmap(S, S, 1, 1, nullptr);
        ICONINFO ii; ZeroMemory(&ii, sizeof(ii));
        ii.fIcon = TRUE;
        ii.hbmColor = color;
        ii.hbmMask = mask;
        icon = CreateIconIndirect(&ii);
        if (mask) DeleteObject(mask);
    }
    if (color) DeleteObject(color);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return icon;
}
static std::wstring FirstKey(const std::wstring& chain) {
    size_t p = chain.find(L';');
    std::wstring first = p == std::wstring::npos ? chain : chain.substr(0, p);
    return Trim(first);
}
static void TrayAdd() {
    if (!g_hwnd) return;
    if (!g_trayIcon) g_trayIcon = MakeTrayIcon();
    NOTIFYICONDATAW nid; ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_KF_TRAY;
    nid.hIcon = g_trayIcon ? g_trayIcon : LoadIconW(nullptr, IDI_APPLICATION);
    lstrcpynW(nid.szTip, L"KillForeground  |  双击杀前台，右键菜单", 128);
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) { Log(L"tray: NIM_ADD failed"); return; }
    g_trayAdded = true;
    Log(L"tray: icon added");
}
static void TrayRemove() {
    if (!g_trayAdded || !g_hwnd) return;
    NOTIFYICONDATAW nid; ZeroMemory(&nid, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_trayAdded = false;
}
static void ReloadHotkeys(const wchar_t* why) {
    std::wstring fs, fa;
    LoadSettings(&fs, &fa);
    // 先解析，解析不出来就不动原来的绑定——手改 ini 写错键名不该把热键弄丢
    std::vector<Hotkey> ns = ParseChain(fs), na = ParseChain(fa);
    if (ns.empty() || na.empty()) {
        Log(Fmt(L"reload (%s) FAILED: 解析不出可用按键 single=\"%s\" all=\"%s\"", why, fs.c_str(), fa.c_str()));
        ShowToast(ns.empty() ? L"settings.ini 的单杀键解析不出来，沿用原设置"
                             : L"settings.ini 的全关键解析不出来，沿用原设置",
                  RGB(96, 30, 30), 3000);
        return;
    }
    for (UINT i = 0; i < 8; ++i) {
        UnregisterHotKey(g_hwnd, HOT_BASE_SINGLE + i);
        UnregisterHotKey(g_hwnd, HOT_BASE_ALL + i);
    }
    g_singleChain = ns;
    g_allChain = na;
    g_singleKeys.clear();
    g_allKeys.clear();
    g_singleN = BindAll(g_singleChain, HOT_BASE_SINGLE, &g_singleKeys);
    g_allN = BindAll(g_allChain, HOT_BASE_ALL, &g_allKeys);
    if (!g_singleN || !g_allN) {
        if (!g_retryCount) SetTimer(g_hwnd, TIMER_RETRY, RETRY_INTERVAL_MS, nullptr);
    }
    TitleMenuSync();
    WriteStatusFile();
    Log(Fmt(L"reload (%s): single=%s all=%s", why, g_singleKeys.c_str(), g_allKeys.c_str()));
    ShowToast(L"单杀 " + g_singleKeys + L"   全关 " + g_allKeys,
              (g_singleN || g_allN) ? RGB(32, 32, 32) : RGB(96, 30, 30), 2600);
}
static void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    std::wstring i1 = L"结束当前前台程序";
    std::wstring i2 = L"关闭所有程序";
    std::wstring k1 = FirstKey(g_singleKeys.empty() ? std::wstring(DEFAULT_SINGLE) : g_singleKeys);
    std::wstring k2 = FirstKey(g_allKeys.empty() ? std::wstring(DEFAULT_ALL) : g_allKeys);
    if (!k1.empty()) i1 += L"  (" + k1 + L")";
    if (!k2.empty()) i2 += L"  (" + k2 + L")";
    AppendMenuW(m, MF_STRING, IDM_KILL_FG, i1.c_str());
    AppendMenuW(m, MF_STRING, IDM_KILL_ALL, i2.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_RELOAD, L"重新读取设置（热键）");
    AppendMenuW(m, MF_STRING, IDM_SETTINGS, L"打开设置文件");
    AppendMenuW(m, MF_STRING, IDM_LOGFILE, L"打开日志");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"退出");

    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);          // 不置前，点菜单外面它不会自动消失
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                  pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(m);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    switch (cmd) {
    case IDM_KILL_FG: DoKillForeground(); break;
    case IDM_KILL_ALL: StartAllClose(); break;
    case IDM_RELOAD: ReloadHotkeys(L"tray menu"); break;
    case IDM_SETTINGS: ShellExecuteW(nullptr, L"open", g_settingsPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case IDM_LOGFILE: ShellExecuteW(nullptr, L"open", g_logPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case IDM_EXIT: PostMessageW(g_hwnd, WM_KF_QUIT, 0, 0); break;
    default: break;
    }
}

// ---------- 标题栏右键菜单 ----------
// 不注入代码、不挂远程线程、不碰别人的进程内存：装一个低级鼠标钩子（跑在本进程里），
// 只在「按下去被窗口自己认作标题栏」时才吃掉这次右键，松开后弹自己的菜单。
// 菜单保留系统的还原/最小化/最大化/关闭，另加一条「结束 xxx（含子进程）」。
static HWND g_pendingWnd = nullptr;
static POINT g_pendingPt = {0, 0};
static bool g_hookDebug = false;

// ---- 坐标：钩子拿到的是屏幕物理像素，本进程（无 DPI 感知）用的是缩放后的坐标 ----
// 系统接口查不到真实缩放（对本进程一律返回 96），所以直接用"同一时刻鼠标的物理点 / 虚拟点"
// 求比值；只有比值稳定在 1~4 倍之间才采信，否则原样返回。
static POINT PhysToVirtual(POINT phys) {
    POINT v = {0, 0};
    if (!GetCursorPos(&v) || v.x <= 0 || v.y <= 0 || phys.x <= 0 || phys.y <= 0) return phys;
    double sx = (double)phys.x / v.x, sy = (double)phys.y / v.y;
    if (sx < 1.0 || sx > 4.0 || sy < 1.0 || sy > 4.0) return phys;
    if (sx - sy > 0.05 || sy - sx > 0.05) return phys;
    POINT q;
    q.x = (LONG)(phys.x / sx + 0.5);
    q.y = (LONG)(phys.y / sy + 0.5);
    return q;
}
// 问窗口自己：这个点算不算标题栏。各窗口的坐标系不一样，所以物理点和虚拟点都试一次。
static bool HitIsCaption(HWND root, POINT p) {
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutW(root, WM_NCHITTEST, 0, MAKELPARAM(p.x, p.y), SMTO_ABORTIFHUNG, 60, &res))
        return false;
    return res == HTCAPTION;         // 2
}
static int CountChildrenOf(DWORD pid) {
    std::vector<ProcInfo> all = Snapshot();
    std::vector<DWORD> queue;
    queue.push_back(pid);
    int n = 0;
    for (size_t i = 0; i < queue.size() && queue.size() < 2000; ++i)
        for (auto& p : all)
            if (p.ppid == queue[i] && p.pid != pid && p.pid > 4) { queue.push_back(p.pid); n++; }
    return n;
}
// ---------- 自绘的标题栏菜单 ----------
// 用系统 TrackPopupMenu 时我们的窗口不是前台，菜单收不到点击，只能弹出来干看着。
// 所以自己画一个 240 行的小弹窗，用 SetCapture 接管鼠标：点里面选行，点外面就关，
// 全程不抢前台、不激活任何窗口、不注入别人的进程。
static HWND g_menuWnd = nullptr;
static HWND g_menuTarget = nullptr;
static std::vector<std::wstring> g_menuText, g_menuHint;
static std::vector<int> g_menuTop, g_menuH, g_menuId;
static std::vector<bool> g_menuOn, g_menuSep;
static int g_menuHot = -1, g_menuW = 0, g_menuHH = 0, g_menuRowDown = -1;
static DWORD g_menuAt = 0;
#define MENU_ROW_H 26
#define MENU_PAD_TOP 6
#define MENU_PAD_X 14
#define MENU_HINT_W 52

static int MenuIndexAt(int cy) {
    for (size_t i = 0; i < g_menuTop.size(); ++i) {
        if (g_menuSep[i]) continue;
        if (cy >= g_menuTop[i] && cy < g_menuTop[i] + g_menuH[i]) return (int)i;
    }
    return -1;
}
static LRESULT CALLBACK MenuProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH bg = CreateSolidBrush(RGB(37, 37, 40));
        FillRect(dc, &rc, bg); DeleteObject(bg);
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(92, 92, 99));
        HGDIOBJ op = SelectObject(dc, pen);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, 0, 0, rc.right, rc.bottom);
        SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(pen);

        SetBkMode(dc, TRANSPARENT);
        HFONT f = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, L"Microsoft YaHei");
        HGDIOBJ of = SelectObject(dc, f);
        for (size_t i = 0; i < g_menuText.size(); ++i) {
            if (g_menuSep[i]) {
                HPEN sp = CreatePen(PS_SOLID, 1, RGB(70, 70, 76));
                HGDIOBJ o2 = SelectObject(dc, sp);
                int y = g_menuTop[i] + g_menuH[i] / 2;
                MoveToEx(dc, 10, y, nullptr); LineTo(dc, rc.right - 10, y);
                SelectObject(dc, o2); DeleteObject(sp);
                continue;
            }
            RECT row = { 1, g_menuTop[i], rc.right - 1, g_menuTop[i] + g_menuH[i] };
            bool hot = ((int)i == g_menuHot) && g_menuOn[i];
            if (hot) {
                HBRUSH hb = CreateSolidBrush(RGB(58, 58, 65));
                FillRect(dc, &row, hb); DeleteObject(hb);
            }
            SetTextColor(dc, g_menuOn[i] ? RGB(240, 240, 242) : RGB(118, 118, 124));
            RECT tr = row; tr.left += MENU_PAD_X; tr.right -= (g_menuHint[i].empty() ? MENU_PAD_X : MENU_HINT_W);
            DrawTextW(dc, g_menuText[i].c_str(), -1, &tr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX);
            if (!g_menuHint[i].empty()) {
                RECT hr = row; hr.right -= MENU_PAD_X;
                SetTextColor(dc, RGB(150, 150, 158));
                DrawTextW(dc, g_menuHint[i].c_str(), -1, &hr, DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
            }
        }
        SelectObject(dc, of); DeleteObject(f);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        int idx = MenuIndexAt((int)(short)HIWORD(l));
        if (idx != g_menuHot) { g_menuHot = idx; InvalidateRect(h, nullptr, TRUE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (GetTickCount() - g_menuAt < 150) return 0;   // 刚弹出就来的点击不算
        int idx = MenuIndexAt((int)(short)HIWORD(l));
        if (idx >= 0 && g_menuOn[idx]) {
            int id = g_menuId[idx];
            DestroyWindow(h);
            PostMessageW(g_hwnd, WM_KF_MENUCMD, (WPARAM)id, 0);
            return 0;
        }
        DestroyWindow(h);                                // 点在空白处＝关掉
        return 0;
    }
    case WM_RBUTTONUP:
        DestroyWindow(h);
        return 0;
    case WM_CAPTURECHANGED:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (GetCapture() == h) ReleaseCapture();
        if (g_menuWnd == h) g_menuWnd = nullptr;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void MenuAddItem(const std::wstring& text, int id, const std::wstring& hint, bool on) {
    g_menuText.push_back(text); g_menuHint.push_back(hint);
    g_menuId.push_back(id);     g_menuOn.push_back(on);
    g_menuSep.push_back(false); g_menuH.push_back(MENU_ROW_H);
}
static void MenuAddSep() {
    g_menuText.push_back(L""); g_menuHint.push_back(L"");
    g_menuId.push_back(0);     g_menuOn.push_back(false);
    g_menuSep.push_back(true); g_menuH.push_back(9);
}
static void ShowTitleBarMenu(HWND target, POINT pt) {
    if (!target || !IsWindow(target)) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(target, &pid);
    if (!pid || pid == GetCurrentProcessId()) return;
    std::wstring name = ProcName(pid);
    bool shielded = IsShield(name);
    int kids = CountChildrenOf(pid);
    bool min = IsIconic(target) != FALSE, max = IsZoomed(target) != FALSE;

    g_menuText.clear(); g_menuHint.clear(); g_menuId.clear(); g_menuOn.clear();
    g_menuSep.clear(); g_menuH.clear(); g_menuTop.clear(); g_menuHot = -1;
    std::wstring kill = L"结束 " + name;
    if (kids > 0) kill += Fmt(L"（含 %d 个子进程）", kids);
    MenuAddItem(kill, IDM_TB_KILL, L"", !shielded);
    MenuAddSep();
    MenuAddItem(L"还原", IDM_TB_RESTORE, L"", min);
    MenuAddItem(L"最小化", IDM_TB_MIN, L"", !min);
    MenuAddItem(L"最大化", IDM_TB_MAX, L"", !max);
    MenuAddItem(L"关闭", IDM_TB_CLOSE, L"Alt+F4", true);

    // 量宽度
    HDC screen = GetDC(nullptr);
    HFONT f = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Microsoft YaHei");
    HGDIOBJ old = SelectObject(screen, f);
    int w = 0;
    for (size_t i = 0; i < g_menuText.size(); ++i) {
        if (g_menuSep[i]) continue;
        SIZE sz; GetTextExtentPoint32W(screen, g_menuText[i].c_str(), (int)g_menuText[i].size(), &sz);
        int extra = g_menuHint[i].empty() ? 0 : MENU_HINT_W;
        if (sz.cx + extra > w) w = sz.cx + extra;
    }
    SelectObject(screen, old); DeleteObject(f); ReleaseDC(nullptr, screen);
    w += MENU_PAD_X * 2 + 12;

    int hh = MENU_PAD_TOP * 2;
    for (size_t i = 0; i < g_menuH.size(); ++i) hh += g_menuH[i];
    if (w < 180) w = 180;

    // 摆位置：默认右下，贴边就翻到上面/左边
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int x = pt.x, y = pt.y;
    if (x + w > wa.right) x = wa.right - w;
    if (y + hh > wa.bottom) y = wa.bottom - hh;
    if (x < wa.left) x = wa.left;
    if (y < wa.top) y = wa.top;

    int top = MENU_PAD_TOP;
    for (size_t i = 0; i < g_menuH.size(); ++i) { g_menuTop.push_back(top); top += g_menuH[i]; }

    if (g_menuWnd) DestroyWindow(g_menuWnd);
    g_menuWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                MENU_CLASS, L"kfmenu", WS_POPUP,
                                x, y, w, hh, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_menuWnd) return;
    g_menuTarget = target;
    g_menuW = w; g_menuHH = hh;
    ForceSize(g_menuWnd, w, hh);
    SetWindowPos(g_menuWnd, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    g_menuAt = GetTickCount();
    UpdateWindow(g_menuWnd);         // 不抢捕获、不抢前台：点击由低级鼠标钩子统一转进来
}

// 菜单开着的时候，由钩子把"点在菜单里/外面"翻译成选择或关闭
static bool MenuHitTest(POINT v, int* row) {
    if (!g_menuWnd) return false;
    RECT r; GetWindowRect(g_menuWnd, &r);
    if (!PtInRect(&r, v)) return false;
    if (row) *row = MenuIndexAt(v.y - r.top);
    return true;
}
static bool MenuTryCommand(int row) {
    if (g_hookDebug) Log(Fmt(L"menudbg: try row=%d size=%d sep=%d on=%d", row,
                             (int)g_menuId.size(), (row >= 0 && row < (int)g_menuSep.size()) ? (int)g_menuSep[row] : -1,
                             (row >= 0 && row < (int)g_menuOn.size()) ? (int)g_menuOn[row] : -1));
    if (row < 0 || row >= (int)g_menuId.size()) return false;
    if (g_menuSep[row] || !g_menuOn[row]) return false;
    int id = g_menuId[row];
    if (g_menuWnd) { DestroyWindow(g_menuWnd); g_menuWnd = nullptr; }
    PostMessageW(g_hwnd, WM_KF_MENUCMD, (WPARAM)id, 0);
    return true;
}

// 菜单选中之后真正干活（在消息里做，不在菜单的绘制/鼠标处理里做）
static void RunTitleBarCommand(int id) {
    HWND target = g_menuTarget;
    if (g_hookDebug) Log(Fmt(L"menudbg: run cmd=%d target=%p", id, (void*)target));
    if (!target || !IsWindow(target)) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(target, &pid);
    if (!pid) return;
    if (id == IDM_TB_KILL) {
        std::wstring name = ProcName(pid);
        if (IsShield(name)) { ShowToast(L"这个名字在屏蔽名单里，没动它", RGB(96, 30, 30), 2200); return; }
        int ok = 0, fail = 0;
        bool killed = KillTree(pid, &ok, &fail);
        Log(Fmt(L"titlebar menu kill: %s pid=%lu tree_ok=%d tree_fail=%d", name.c_str(), pid, ok, fail));
        if (killed) ShowToast(Fmt(L"已结束 %s (PID %lu)", name.c_str(), pid), RGB(32, 32, 32), 1800);
        else        ShowToast(Fmt(L"没能结束 %s（权限不足或已退出）", name.c_str()), RGB(96, 30, 30), 2600);
        TrimByName(L"ret-host.exe", false);
        return;
    }
    if (id == IDM_TB_RESTORE) PostMessageW(target, WM_SYSCOMMAND, SC_RESTORE, 0);
    else if (id == IDM_TB_MIN) PostMessageW(target, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    else if (id == IDM_TB_MAX) PostMessageW(target, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    else if (id == IDM_TB_CLOSE) PostMessageW(target, WM_CLOSE, 0, 0);
}
// 低级鼠标钩子：每个鼠标事件都会进来一次，所以这里只做几次廉价判断，绝不阻塞
static LRESULT CALLBACK MouseHookProc(int code, WPARAM w, LPARAM l) {
    if (code != HC_ACTION || !g_titlebarMenu) return CallNextHookEx(g_mouseHook, code, w, l);
    MSLLHOOKSTRUCT* ms = (MSLLHOOKSTRUCT*)l;
    if (!ms) return CallNextHookEx(g_mouseHook, code, w, l);
    // 菜单开着：左键的按下/抬起都先经过这里，别让底下的窗口（和被右键的那个程序）收到
    if (g_menuWnd && !IsWindow(g_menuWnd)) g_menuWnd = nullptr;
    if (g_menuWnd && (w == WM_LBUTTONDOWN || w == WM_LBUTTONUP)) {
        POINT v = PhysToVirtual(ms->pt);
        int row = -1;
        bool inside = MenuHitTest(v, &row);
        if (g_hookDebug) {
            RECT rr = {0,0,0,0}; if (g_menuWnd) GetWindowRect(g_menuWnd, &rr);
            Log(Fmt(L"menudbg: %s phys=%ld,%ld v=%ld,%ld rect=%ld,%ld,%ld,%ld inside=%d row=%d",
                    w == WM_LBUTTONDOWN ? L"down" : L"up", (long)ms->pt.x, (long)ms->pt.y,
                    (long)v.x, (long)v.y, (long)rr.left, (long)rr.top, (long)rr.right, (long)rr.bottom,
                    (int)inside, row));
        }
        if (w == WM_LBUTTONDOWN) {
            if (!inside) { DestroyWindow(g_menuWnd); g_menuWnd = nullptr; }
            g_menuRowDown = row;
            return 1;
        }
        int rowDown = g_menuRowDown;
        g_menuRowDown = -1;
        if (inside && row == rowDown && GetTickCount() - g_menuAt > 120) {
            if (!MenuTryCommand(row) && g_menuWnd) { DestroyWindow(g_menuWnd); g_menuWnd = nullptr; }
        } else if (g_menuWnd) {
            DestroyWindow(g_menuWnd); g_menuWnd = nullptr;
        }
        return 1;
    }
    if (g_menuWnd && w == WM_MOUSEMOVE) {
        POINT v = PhysToVirtual(ms->pt);
        int row = -1;
        if (MenuHitTest(v, &row) && row != g_menuHot) {
            g_menuHot = row;
            InvalidateRect(g_menuWnd, nullptr, FALSE);
        }
        return CallNextHookEx(g_mouseHook, code, w, l);
    }
    if (g_menuWnd && w == WM_RBUTTONDOWN) {          // 菜单开着时右键＝关掉菜单
        DestroyWindow(g_menuWnd); g_menuWnd = nullptr;
        return 1;
    }
    if (w == WM_RBUTTONDOWN) {
        g_pendingWnd = nullptr;
        HWND h = WindowFromPhysicalPoint(ms->pt);
        if (!h) return CallNextHookEx(g_mouseHook, code, w, l);
        HWND root = GetAncestor(h, GA_ROOT);
        if (!root || root == g_hwnd) return CallNextHookEx(g_mouseHook, code, w, l);
        DWORD pid = 0;
        GetWindowThreadProcessId(root, &pid);
        if (!pid || pid == GetCurrentProcessId()) return CallNextHookEx(g_mouseHook, code, w, l);
        // 让窗口自己回答"这里是不是标题栏"，比按坐标猜靠得住（自绘标题栏也认）。
        // 物理像素 vs 缩放后的虚拟坐标两套都试一遍：各窗口的坐标系不一样，命中一个就算。
        POINT v = PhysToVirtual(ms->pt);
        bool cap = HitIsCaption(root, ms->pt);
        if (!cap && (v.x != ms->pt.x || v.y != ms->pt.y)) cap = HitIsCaption(root, v);
        if (g_hookDebug)
            Log(Fmt(L"hookdbg: down phys=%ld,%ld virt=%ld,%ld root=%p cap=%d",
                    (long)ms->pt.x, (long)ms->pt.y, (long)v.x, (long)v.y, (void*)root, (int)cap));
        if (!cap)
            return CallNextHookEx(g_mouseHook, code, w, l);
        g_pendingWnd = root;               // 吃掉这次按下：目标进程收不到，就不会弹系统菜单
        g_pendingPt = ms->pt;
        return 1;
    }
    if (w == WM_RBUTTONUP) {
        HWND pend = g_pendingWnd;
        g_pendingWnd = nullptr;
        if (!pend) return CallNextHookEx(g_mouseHook, code, w, l);
        int dx = ms->pt.x - g_pendingPt.x, dy = ms->pt.y - g_pendingPt.y;
        if (g_hookDebug)
            Log(Fmt(L"hookdbg: up dx=%d dy=%d alive=%d", dx, dy, (int)IsWindow(pend)));
        if (dx * dx + dy * dy > 36 || !IsWindow(pend)) return CallNextHookEx(g_mouseHook, code, w, l);
        POINT vp = PhysToVirtual(ms->pt);   // 菜单位置也必须是本进程的坐标
        PostMessageW(g_hwnd, WM_KF_TITLEMENU, (WPARAM)pend, MAKELPARAM(vp.x, vp.y));
        return 1;                          // 吃掉松开，系统菜单不会冒出来
    }
    return CallNextHookEx(g_mouseHook, code, w, l);
}
static void TitleMenuSync() {
    if (g_titlebarMenu && !g_mouseHook) {
        g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseHookProc, GetModuleHandleW(nullptr), 0);
        Log(g_mouseHook ? L"titlebar menu: hook on" : L"titlebar menu: hook FAILED");
    } else if (!g_titlebarMenu && g_mouseHook) {
        UnhookWindowsHookEx(g_mouseHook);
        g_mouseHook = nullptr;
        Log(L"titlebar menu: hook off");
    }
}

// ---------- 主窗口 ----------
LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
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
    case WM_KF_KILL_ALL: StartAllClose(); return 0;
    case WM_KF_CANCEL: if (g_countActive) CancelAllClose(L"cli cancel"); return 0;
    case WM_KF_KILL_FOREGROUND: DoKillForeground(); return 0;
    case WM_KF_RELOAD: ReloadHotkeys(L"message"); return 0;
    case WM_KF_QUIT:
        Log(L"quit: by menu/message");
        TrayRemove();
        DestroyWindow(h);
        return 0;
    case WM_CLOSE: TrayRemove(); DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_KF_TRAY:
        if (l == WM_RBUTTONUP || l == WM_CONTEXTMENU) ShowTrayMenu();
        else if (l == WM_LBUTTONDBLCLK) DoKillForeground();
        return 0;
    case WM_KF_TITLEMENU: {
        POINT pt;
        pt.x = (LONG)(short)LOWORD(l);
        pt.y = (LONG)(short)HIWORD(l);
        ShowTitleBarMenu((HWND)w, pt);
        return 0;
    }
    case WM_KF_MENUCMD:
        RunTitleBarCommand((int)w);
        return 0;
    case WM_TIMER:
        if (w == TIMER_RETRY) {
            for (UINT i = 0; i < 8; ++i) {
                UnregisterHotKey(h, HOT_BASE_SINGLE + i);
                UnregisterHotKey(h, HOT_BASE_ALL + i);
            }
            g_singleN = BindAll(g_singleChain, HOT_BASE_SINGLE, &g_singleKeys);
            g_allN = BindAll(g_allChain, HOT_BASE_ALL, &g_allKeys);
            if (g_singleN && g_allN) { KillTimer(h, RETRY_INTERVAL_MS); WriteStatusFile(); }
            else if (++g_retryCount > RETRY_MAX) KillTimer(h, RETRY_INTERVAL_MS);
        }
        return 0;
    }
    if (g_taskbarCreatedMsg && m == g_taskbarCreatedMsg) {
        g_trayAdded = false;      // explorer 重启后老图标已经没了，重新加
        TrayAdd();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    // 不声明 DPI 感知：统一在 96dpi 虚拟坐标里排版，由系统整体缩放
    wchar_t local[MAX_PATH * 2]; local[0] = 0;
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH * 2);
    g_dir = std::wstring(local) + L"\\KillForeground";
    CreateDirectoryW(g_dir.c_str(), nullptr);
    g_logPath = g_dir + L"\\killfg.log";
    g_whitelistPath = g_dir + L"\\whitelist.txt";
    g_statusPath = g_dir + L"\\status.txt";
    g_settingsPath = g_dir + L"\\settings.ini";

    wchar_t self[MAX_PATH * 2]; GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    g_selfName = BaseName(self);
    {
        SYSTEMTIME st; GetLocalTime(&st);
        g_startedAt = Fmt(L"%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay,
                          st.wHour, st.wMinute, st.wSecond);
    }

    // 命令行
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring hkSingle, hkAll;
    LoadSettings(&hkSingle, &hkAll);      // 先读 settings.ini，命令行参数再覆盖
    int cliCmd = 0;                 // 1 前台 2 pid 3 全部 5 状态 7 send 8/9 改键 10 重载 11 退出
    bool cliHelp = false;
    std::wstring setSingle, setAll;
    std::vector<DWORD> cliPids;
    std::wstring sendCmd;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--hotkey" && i + 1 < argc) hkSingle = argv[++i];
        else if (a == L"--all-hotkey" && i + 1 < argc) hkAll = argv[++i];
        else if (a == L"--announce") g_announce = true;
        else if (a == L"--json") g_cliJson = true;
        else if (a == L"--quiet") g_cliQuiet = true;
        else if (a == L"--dry-run") g_cliDryRun = true;
        else if (a == L"--yes") g_cliYes = true;
        else if (a == L"--help" || a == L"-h" || a == L"/?") cliHelp = true;
        else if (a == L"--kill-foreground" || a == L"--kill-fg") cliCmd = 1;
        else if (a == L"--kill-all") cliCmd = 3;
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
        } else if (a == L"--send" && i + 1 < argc) { cliCmd = 7; sendCmd = argv[++i]; }
        else if (a == L"--set-hotkey" && i + 1 < argc) { cliCmd = 8; setSingle = argv[++i]; }
        else if (a == L"--set-all-hotkey" && i + 1 < argc) { cliCmd = 9; setAll = argv[++i]; }
        else if (a == L"--reload") cliCmd = 10;
        else if (a == L"--quit") cliCmd = 11;
    }
    if (argv) LocalFree(argv);

    // 命令行动作：自己干完就退出，不注册热键、不抢单实例
    if (cliCmd || cliHelp) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        if (cliHelp) { CliHelp(); return 0; }
        LoadWhitelist();
        switch (cliCmd) {
        case 1: return CliKillForeground();
        case 2: return CliKillPids(cliPids);
        case 3: return CliKillAll();
        case 5: return CliStatus();
        case 7: return CliSend(sendCmd);
        case 8: {
            std::wstring s = DEFAULT_SINGLE, a = DEFAULT_ALL;
            LoadSettings(&s, &a);
            SaveSettings(setSingle, a);
            HWND w = FindWindowW(MAIN_CLASS, APP_TITLE);
            if (w) PostMessageW(w, WM_KF_RELOAD, 0, 0);
            CliOut(L"已写入 settings.ini：" + setSingle + L"\r\n");
            return 0;
        }
        case 9: {
            std::wstring s = DEFAULT_SINGLE, a = DEFAULT_ALL;
            LoadSettings(&s, &a);
            SaveSettings(s, setAll);
            HWND w = FindWindowW(MAIN_CLASS, APP_TITLE);
            if (w) PostMessageW(w, WM_KF_RELOAD, 0, 0);
            CliOut(L"已写入 settings.ini：" + setAll + L"\r\n");
            return 0;
        }
        case 10: {
            HWND w = FindWindowW(MAIN_CLASS, APP_TITLE);
            if (!w) { CliOut(L"常驻实例没在跑\r\n"); return 4; }
            PostMessageW(w, WM_KF_RELOAD, 0, 0);
            CliOut(L"已让常驻实例重新读取 settings.ini\r\n");
            return 0;
        }
        case 11: {
            HWND w = FindWindowW(MAIN_CLASS, APP_TITLE);
            if (!w) { CliOut(L"常驻实例没在跑\r\n"); return 4; }
            PostMessageW(w, WM_KF_QUIT, 0, 0);
            CliOut(L"已退出\r\n");
            return 0;
        }
        default: return 2;
        }
    }

    // 单实例
    HANDLE mutex = CreateMutexW(nullptr, TRUE, MUTEX_NAME);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    WNDCLASSEXW wc; ZeroMemory(&wc, sizeof(wc)); wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainProc; wc.hInstance = hInst; wc.lpszClassName = MAIN_CLASS;
    RegisterClassExW(&wc);
    WNDCLASSEXW wt = wc; wt.lpfnWndProc = ToastProc; wt.lpszClassName = TOAST_CLASS;
    RegisterClassExW(&wt);
    WNDCLASSEXW wc2 = wc; wc2.lpfnWndProc = CountProc; wc2.lpszClassName = COUNT_CLASS;
    RegisterClassExW(&wc2);
    WNDCLASSEXW wc3 = wc; wc3.lpfnWndProc = MenuProc; wc3.lpszClassName = MENU_CLASS;
    wc3.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc3);

    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, MAIN_CLASS, APP_TITLE, WS_POPUP,
                             0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;

    g_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
    TrayAdd();
    {   wchar_t dbg[8]; dbg[0] = 0;
        GetEnvironmentVariableW(L"KILLFG_DEBUG_HOOK", dbg, 8);
        g_hookDebug = (dbg[0] == L'1');
    }
    TitleMenuSync();

    LoadWhitelist();
    g_singleChain = ParseChain(hkSingle);
    g_allChain = ParseChain(hkAll);
    if (g_singleChain.empty()) { Log(Fmt(L"single_hotkey 无效: %s，回退默认", hkSingle.c_str())); g_singleChain = ParseChain(DEFAULT_SINGLE); }
    if (g_allChain.empty()) { Log(Fmt(L"all_hotkey 无效: %s，回退默认", hkAll.c_str())); g_allChain = ParseChain(DEFAULT_ALL); }

    Log(Fmt(L"start: pid=%lu backend=native exe=%s", GetCurrentProcessId(), g_selfName.c_str()));

    g_singleN = BindAll(g_singleChain, HOT_BASE_SINGLE, &g_singleKeys);
    g_allN = BindAll(g_allChain, HOT_BASE_ALL, &g_allKeys);
    if (!g_singleN || !g_allN) {
        Log(L"hotkey busy, retrying every 5s");
        SetTimer(g_hwnd, TIMER_RETRY, RETRY_INTERVAL_MS, nullptr);
    }
    WriteStatusFile();

    if (g_announce) ShowToast(L"单杀 " + g_singleKeys + L"   全关 " + g_allKeys, RGB(32, 32, 32), 2600);

    TrimSelf();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (mutex) CloseHandle(mutex);
    return 0;
}