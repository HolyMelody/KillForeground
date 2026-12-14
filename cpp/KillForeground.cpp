// KillForeground v3 — 纯 Win32 / C++，无 .NET、无第三方依赖、无外部 exe
//
// 做三件事：
//   1. 结束当前前台程序（连同它的后台进程，且不让它自己爬起来）
//   2. 结束同一个程序的全部实例（同 exe 路径，回退按名字）
//   3. 关闭全部可见程序 / 深度清理（连后台一起）
// 外加命令行接口，供其它程序调用。
//
// 设计原则：
//   * 判据是"属性"而不是"名字清单"：会话、系统目录、shell 窗口、输入法窗口、签名路径、
//     提权进程，都是看着进程本身判断的；名字清单只做"额外保护"。
//   * 先礼后兵：有可见窗口的先 WM_CLOSE，给 700ms 存盘，再 TerminateProcess 兜底。
//   * 杀完要复检：残留的再杀两轮，被拉起来的（watchdog 架构）按签名再压一次。
//   * 全程只调系统 API，无钩子、无轮询、无常驻线程。
//
// 编译（必须带 -mwindows，否则会当控制台程序弹黑框）：
//   g++ -std=c++17 -municode -mwindows -Os -s -static -Wall -Wextra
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
#include <cwchar>
#include <cstdarg>
#include <cstdio>

// ---------- 常量 ----------
static const wchar_t* APP_TITLE = L"KillForeground";
static const wchar_t* MUTEX_NAME = L"KillForegroundHotkey_SingleInstance";
static const wchar_t* MAIN_CLASS = L"KillFgMain";
static const wchar_t* TOAST_CLASS = L"KillFgToast";
static const wchar_t* COUNT_CLASS = L"KillFgCount";

static const UINT HOT_BASE_SINGLE = 0x4B50;   // 单杀 0x4B50..57
static const UINT HOT_BASE_FAMILY = 0x4B58;   // 同族 0x4B58..5F
static const UINT HOT_BASE_ALL = 0x4B60;      // 全关 0x4B60..67

static const UINT TIMER_TOAST = 2;
static const UINT TIMER_RETRY = 4;
static const UINT TIMER_COUNT = 3;

static const UINT WM_KF_KILL_ALL = WM_APP + 1;
static const UINT WM_KF_CANCEL = WM_APP + 2;
static const UINT WM_KF_KILL_FOREGROUND = WM_APP + 3;
static const UINT WM_KF_RELOAD = WM_APP + 4;
static const UINT WM_KF_QUIT = WM_APP + 5;
static const UINT WM_KF_TRAY = WM_APP + 6;
static const UINT WM_KF_KILL_FAMILY = WM_APP + 7;
static const UINT WM_KF_KILL_ALL_DEEP = WM_APP + 8;

// 托盘菜单命令
static const int IDM_KILL_FG = 101;
static const int IDM_KILL_FAMILY = 107;
static const int IDM_KILL_ALL = 102;
static const int IDM_KILL_ALL_DEEP = 108;
static const int IDM_CANCEL = 109;
static const int IDM_RELOAD = 103;
static const int IDM_SETTINGS = 104;
static const int IDM_WHITELIST = 110;
static const int IDM_LOGFILE = 105;
static const int IDM_EXIT = 106;

static const wchar_t* DEFAULT_SINGLE = L"Alt+F11;Alt+F12";
static const wchar_t* DEFAULT_FAMILY = L"Ctrl+Alt+Shift+F11;Ctrl+Shift+F11";
static const wchar_t* DEFAULT_ALL = L"Ctrl+Alt+Shift+Q;Ctrl+Alt+Q";

static const int COUNTDOWN_SECS = 5;
static const int RETRY_INTERVAL_MS = 5000;
static const int RETRY_MAX = 36;
static const int GRACE_MS = 700;          // 先礼后兵：等程序自己关的宽限
static const int RESCAN_ROUNDS = 2;       // 复检轮数（防残留、防被拉起）
static const int RESCAN_GAP_MS = 220;
static const size_t WATCH_MAX = 64;       // 防复活签名上限

// ---------- 全局 ----------
static std::wstring g_dir, g_logPath, g_settingsPath, g_statusPath;
static std::wstring g_whiteUserPath, g_whiteDefaultPath;
static std::wstring g_selfName, g_selfDirLower, g_startedAt;
static HWND g_hwnd = nullptr, g_toastWnd = nullptr, g_countWnd = nullptr;
static bool g_announce = false;
static int g_singleN = 0, g_familyN = 0, g_allN = 0, g_retryCount = 0;
static std::wstring g_singleKeys, g_familyKeys, g_allKeys;
static std::vector<std::wstring> g_whiteNames, g_whitePaths;
static std::vector<DWORD> g_pending;      // 倒计时期间待处理进程
static int g_pendingApps = 0;             // 待处理"程序"数（按映像名去重）
static bool g_pendingDeep = false;
static int g_countLeft = 0;
static bool g_countActive = false;
static COLORREF g_toastBg = RGB(32, 32, 32);
static DWORD g_countShownTick = 0;
static bool g_cliQuiet = false, g_cliJson = false, g_cliDryRun = false, g_cliYes = false;
static bool g_cliDeep = false;
static bool g_trayAdded = false;
static HICON g_trayIcon = nullptr;
static UINT g_taskbarCreatedMsg = 0;

struct Hotkey { UINT mods; UINT vk; std::wstring text; };
static std::vector<Hotkey> g_singleChain, g_familyChain, g_allChain;

// 进程图：一次快照 + 一次窗口扫描，之后所有判断都在内存里做
struct ProcInfo {
    DWORD pid = 0, ppid = 0;
    std::wstring name, path;
    ULONGLONG createTime = 0;
    DWORD sess = 0;
    bool appWindow = false;
    bool shell = false;
    bool appContainer = false;   // 只有真 AppContainer 才算 UWP
    int parent = -1;
    int why = 0;
    bool filled = false;
    bool prot = false;
};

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
    if (!w.empty() && w[0] == 0xFEFF) w.erase(0, 1);
    return w;
}
static std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}
static std::wstring BaseName(const std::wstring& p) {
    size_t s = p.find_last_of(L'\\');
    return (s == std::wstring::npos) ? p : p.substr(s + 1);
}
static std::wstring StripExe(std::wstring n) {
    std::wstring l = Lower(n);
    if (l.size() > 4 && l.substr(l.size() - 4) == L".exe") l = l.substr(0, l.size() - 4);
    return l;
}

// ---------- 设置文件（settings.ini） ----------
static void LoadSettings(std::wstring* single, std::wstring* family, std::wstring* all) {
    std::wstring text = ReadWholeFileUtf8(g_settingsPath);
    if (text.empty()) {
        std::wstring def = L"; KillForeground 设置\r\n"
                           L"; 三种动作各自可以写多条候选，用分号隔开，靠前的显示在菜单里\r\n"
                           L"; 键名写法：Ctrl+Alt+K、Alt+F11、Win+Shift+X，F1-F24 也可以\r\n"
                           L"; 改完在托盘图标上右键 -> 重新读取设置（不用重启）\r\n"
                           L"single_hotkey=" + std::wstring(DEFAULT_SINGLE) + L"\r\n"
                           L"family_hotkey=" + std::wstring(DEFAULT_FAMILY) + L"\r\n"
                           L"all_hotkey=" + std::wstring(DEFAULT_ALL) + L"\r\n";
        WriteTextFile(g_settingsPath, def, true);
        *single = DEFAULT_SINGLE; *family = DEFAULT_FAMILY; *all = DEFAULT_ALL;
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
        else if (k == L"family_hotkey") *family = v;
        else if (k == L"all_hotkey") *all = v;
    }
}
// 老版本没有 family_hotkey 这一项：补一行默认值，不动用户已经改过的键
static void EnsureSettingsKeys() {
    std::wstring text = ReadWholeFileUtf8(g_settingsPath);
    if (text.empty()) return;
    bool need = false;
    if (Lower(text).find(L"family_hotkey") == std::wstring::npos) need = true;
    if (Lower(text).find(L"countdown_sec") == std::wstring::npos) need = true;
    if (!need) return;
    if (text.back() != L'\n') text += L"\r\n";
    if (Lower(text).find(L"family_hotkey") == std::wstring::npos)
        text += std::wstring(L"family_hotkey=") + DEFAULT_FAMILY + L"\r\n";
    if (Lower(text).find(L"countdown_sec") == std::wstring::npos)
        text += L"countdown_sec=5\r\n";
    WriteTextFile(g_settingsPath, text, true);
}
// 倒计时秒数：用户可改，2–60 之间；改坏了就用 5
static int g_countdownSecs = 5;
static void LoadCountdownSetting() {
    std::wstring text = ReadWholeFileUtf8(g_settingsPath);
    int v = COUNTDOWN_SECS;
    size_t p = 0;
    while (p <= text.size()) {
        size_t e = text.find(L'\n', p);
        if (e == std::wstring::npos) e = text.size();
        std::wstring line = Trim(text.substr(p, e - p));
        p = e + 1;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        if (Lower(Trim(line.substr(0, eq))) == L"countdown_sec") {
            int n = _wtoi(Trim(line.substr(eq + 1)).c_str());
            if (n >= 2 && n <= 60) v = n;
        }
    }
    g_countdownSecs = v;
}
static void SaveSettings(const std::wstring& single, const std::wstring& family, const std::wstring& all) {
    std::wstring text = L"; KillForeground 设置\r\n"
                        L"; 三种动作各自可以写多条候选，用分号隔开，靠前的显示在菜单里\r\n"
                        L"; 键名写法：Ctrl+Alt+K、Alt+F11、Win+Shift+X，F1-F24 也可以\r\n"
                        L"; 改完在托盘图标上右键 -> 重新读取设置（不用重启）\r\n"
                        L"single_hotkey=" + single + L"\r\n"
                        L"family_hotkey=" + family + L"\r\n"
                        L"all_hotkey=" + all + L"\r\n"
                        L"countdown_sec=" + std::to_wstring(g_countdownSecs) + L"\r\n";
    WriteTextFile(g_settingsPath, text, true);
}

// ---------- 白名单（两级：随包默认 + 用户） ----------
static void LoadWhiteFile(const std::wstring& path) {
    std::wstring text = ReadWholeFileUtf8(path);
    if (text.empty()) return;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t e = text.find(L'\n', pos);
        if (e == std::wstring::npos) e = text.size();
        std::wstring line = Trim(text.substr(pos, e - pos));
        pos = e + 1;
        if (line.empty() || line[0] == L';' || line[0] == L'#') continue;
        if (line.rfind(L"path:", 0) == 0) g_whitePaths.push_back(Lower(Trim(line.substr(5))));
        else g_whiteNames.push_back(Lower(StripExe(line)));
    }
}
// 名单匹配：支持 * 和 ? 通配（"NotchMon*" 能盖住 NotchMonSens、NotchMonTray 这些变体）
static bool WildEq(const std::wstring& pat, const std::wstring& s) {
    size_t pi = 0, si = 0, star = std::wstring::npos, mark = 0;
    while (si < s.size()) {
        if (pi < pat.size() && (pat[pi] == s[si] || pat[pi] == L'?')) { ++pi; ++si; }
        else if (pi < pat.size() && pat[pi] == L'*') { star = pi++; mark = si; }
        else if (star != std::wstring::npos) { pi = star + 1; si = ++mark; }
        else return false;
    }
    while (pi < pat.size() && pat[pi] == L'*') ++pi;
    return pi == pat.size();
}
static void EnsureDefaultWhitelist() {
    static bool done = false;
    if (done) return;
    done = true;
    // 名单内容带版本号：随包升级时自动换新，用户自己的 whitelist.txt 不动
    const wchar_t* kVer = L"; ver=2";
    std::wstring cur = ReadWholeFileUtf8(g_whiteDefaultPath);
    if (cur.find(kVer) != std::wstring::npos) return;
    const wchar_t* body =
        L"; ver=2\r\n"
        L"; KillForeground 默认保护名单 —— 这是\"额外保护\"，不是安全底线。\r\n"
        L"; 系统进程、shell、输入法、提权进程另有内置判据，不依赖本文件。\r\n"
        L"; 一行一个：写进程名（.exe 可省，支持 * ? 通配）；path: 开头写路径片段，命中即保护。\r\n"
        L"; 想临时放行某个程序就往这里加名字，改完在托盘菜单点\"重新读取设置\"。\r\n"
        L"\r\n"
        L"; —— 输入法：名字兜底（输入法进程通常带窗口、由系统目录判据挡住，这里是双保险） ——\r\n"
        L"ImeService\r\n"
        L"ImeWatchdog\r\n"
        L"ChsIME\r\n"
        L"SogouIme*\r\n"
        L"WeaselServer\r\n"
        L"ctfmon\r\n"
        L"TextInputHost\r\n"
        L"ImeBroker*\r\n"
        L"InputApp\r\n"
        L"\r\n"
        L"; —— 托盘常驻 / 播放器（随手放着的，一起关掉最烦人） ——\r\n"
        L"NotchMon*\r\n"
        L"Sampan*\r\n"
        L"Everything\r\n"
        L"rtaskmgr-win32\r\n"
        L"\r\n"
        L"; —— 安全软件：杀它没好处，还会被系统立刻拉起来 ——\r\n"
        L"Mp*\r\n"
        L"Defender*\r\n"
        L"SecurityHealth*\r\n"
        L"WinDefend\r\n"
        L"NisSrv\r\n"
        L"SgrmBroker\r\n"
        L"SMartscreen\r\n"
        L"path:\\microsoft\\windows defender\\\r\n"
        L"path:\\windows defender\\\r\n"
        L"path:\\microsoft\\securityhealth\\\r\n"
        L"\r\n"
        L"; —— 豆包客户端与输入法安装目录：关掉它等于关掉当前对话 ——\r\n"
        L"path:\\doubao\\\r\n"
        L"path:\\doubaoime\\\r\n"
        L"\r\n"
        L"; —— 本工具自己 ——\r\n"
        L"path:\\killforeground\\\r\n";
    WriteTextFile(g_whiteDefaultPath, body, true);
}
static void LoadWhitelist() {
    g_whiteNames.clear(); g_whitePaths.clear();
    EnsureDefaultWhitelist();
    LoadWhiteFile(g_whiteDefaultPath);
    LoadWhiteFile(g_whiteUserPath);
}


// ---------- 进程图 ----------
// ---------- 进程图 ----------
// 设计要点：快照只拿"名字 + 父子关系 + 有没有窗口"，这些都是免费的；
// 路径、会话、是否受保护改成"要用的时候才查"。
// 以前对 290 个进程无差别开句柄查路径，一次按键光建图就 300ms；现在只查真会动的那几个。
static std::vector<DWORD> g_scanApp, g_scanShell;
static std::wstring g_sysRoot;
static DWORD g_mySess = 0;

static bool HasPid(const std::vector<DWORD>& v, DWORD pid) {
    return std::find(v.begin(), v.end(), pid) != v.end();
}
static bool IsAppWindow(HWND h) {
    if (!IsWindowVisible(h)) return false;
    if (GetWindow(h, GW_OWNER) != nullptr) return false;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return false;
    RECT r;
    if (!GetWindowRect(h, &r)) return false;
    return (r.right - r.left) >= 40 && (r.bottom - r.top) >= 24;
}
static BOOL CALLBACK ScanWindowProc(HWND h, LPARAM) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid) return TRUE;
    wchar_t cls[128] = {0};
    GetClassNameW(h, cls, 127);
    if (!_wcsicmp(cls, L"Shell_TrayWnd") || !_wcsicmp(cls, L"Shell_SecondaryTrayWnd") ||
        !_wcsicmp(cls, L"Progman") || !_wcsicmp(cls, L"WorkerW")) {
        g_scanShell.push_back(pid);
    }
    if (IsAppWindow(h)) g_scanApp.push_back(pid);
    return TRUE;
}
static void QueryProc(DWORD pid, std::wstring* path, ULONGLONG* ct) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return;
    if (path) {
        wchar_t buf[MAX_PATH * 4];
        DWORD len = MAX_PATH * 4;
        if (QueryFullProcessImageNameW(h, 0, buf, &len)) path->assign(buf, len);
    }
    if (ct) {
        FILETIME c, e, k, u;
        if (GetProcessTimes(h, &c, &e, &k, &u))
            *ct = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
    }
    CloseHandle(h);
}
// 真 UWP 的唯一可靠标志：进程令牌里有 AppContainer 标记。
// 早先用"路径里含 \WindowsApps\" 判断，会把商店分发的常规桌面程序（ChatGPT 之类，
// 它们是有窗口的普通进程）一起当成 UWP 拒掉，于是出现"什么都关不掉"。
static bool IsAppContainerPid(DWORD pid) {
    bool ac = false;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    HANDLE tok = nullptr;
    if (OpenProcessToken(h, TOKEN_QUERY, &tok)) {
        DWORD v = 0, ret = 0;
        if (GetTokenInformation(tok, TokenIsAppContainer, &v, sizeof(v), &ret)) ac = (v != 0);
        CloseHandle(tok);
    }
    CloseHandle(h);
    return ac;
}
// 内置判据：只看进程自身的属性，不看名字清单。
// 返回 0 表示可杀，其它值是"为什么不动它"，也用于给用户解释。
enum ProtWhy {
    PW_NONE = 0, PW_SELF = 1, PW_KERNEL = 2, PW_SESSION = 3, PW_SHELL = 4, PW_NOPATH = 6,
    PW_UWP = 7, PW_SYSDIR = 8, PW_SELFDIR = 9, PW_WLIST_NAME = 10, PW_WLIST_PATH = 11
};
static int ProtectReason(const ProcInfo& p, const std::wstring& sysRoot, DWORD mySess) {
    if (p.pid == 0 || p.pid == 4 || p.pid == GetCurrentProcessId()) return PW_SELF;
    if (_wcsicmp(p.name.c_str(), g_selfName.c_str()) == 0) return PW_SELF;
    if (!_wcsicmp(p.name.c_str(), L"System") || !_wcsicmp(p.name.c_str(), L"Registry") ||
        !_wcsicmp(p.name.c_str(), L"Memory Compression") || !_wcsicmp(p.name.c_str(), L"Secure System")) return PW_KERNEL;
    if (p.shell) return PW_SHELL;
    if (p.sess && p.sess != mySess) return PW_SESSION;
    // 读不到路径：没有可见窗口的按稳妥不动；有窗口的说明是用户开的应用（可能提权了），
    // 放行到后面按名字判名单，杀不动会在结果里如实报"权限不足"。
    if (p.path.empty() && !p.appWindow) return PW_NOPATH;
    std::wstring lp = Lower(p.path);
    if (p.appContainer) return PW_UWP;
    // 系统目录里"有可见窗口"的多半是记事本、画图、任务管理器这类用户开的应用，
    // 该杀就杀；没有窗口的才是服务、内核侧组件，保持不动。
    if (lp.size() > sysRoot.size() && lp.compare(0, sysRoot.size() + 1, sysRoot + L"\\") == 0) {
        if (!p.appWindow) return PW_SYSDIR;
    }
    if (!g_selfDirLower.empty() && lp.rfind(g_selfDirLower, 0) == 0) return PW_SELFDIR;
    std::wstring nm = Lower(StripExe(p.name));
    for (auto& w : g_whiteNames) if (WildEq(w, nm)) return PW_WLIST_NAME;
    for (auto& w : g_whitePaths) if (!w.empty() && lp.find(w) != std::wstring::npos) return PW_WLIST_PATH;
    return PW_NONE;
}
static const wchar_t* WhyText(int why) {
    switch (why) {
    case PW_SELF: return L"这是它自己";
    case PW_KERNEL: return L"系统内核进程";
    case PW_SESSION: return L"属于其它登录会话";
    case PW_SHELL: return L"桌面 / 任务栏，关掉就什么都没有了";
    case PW_NOPATH: return L"读不到路径且没有可见窗口（多半是提权或系统侧进程）";
    case PW_UWP: return L"UWP 应用（AppContainer），交给系统卸载更稳";
    case PW_SYSDIR: return L"系统目录里的无窗口进程";
    case PW_SELFDIR: return L"跟本工具在同一个目录";
    case PW_WLIST_NAME: return L"在保护名单里（按名字）";
    case PW_WLIST_PATH: return L"在保护名单里（按路径）";
    default: return L"受保护";
    }
}
// 需要路径/会话时才查，同一个进程只查一次
static void Enrich(ProcInfo& p) {
    if (p.filled) return;
    p.filled = true;
    QueryProc(p.pid, &p.path, &p.createTime);
    p.appContainer = IsAppContainerPid(p.pid);
    p.sess = 0;
    ProcessIdToSessionId(p.pid, &p.sess);
    p.why = ProtectReason(p, g_sysRoot, g_mySess);
    p.prot = (p.why != PW_NONE);
}
static std::vector<ProcInfo> BuildGraph(DWORD* mySessOut = nullptr) {
    std::vector<ProcInfo> v;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe; ZeroMemory(&pe, sizeof(pe)); pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                ProcInfo p;
                p.pid = pe.th32ProcessID;
                p.ppid = pe.th32ParentProcessID;
                p.name = pe.szExeFile;
                v.push_back(p);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);
    }
    g_scanApp.clear(); g_scanShell.clear();
    EnumWindows(ScanWindowProc, 0);

    g_mySess = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &g_mySess);
    if (mySessOut) *mySessOut = g_mySess;
    wchar_t winRoot[MAX_PATH] = {0};
    GetWindowsDirectoryW(winRoot, MAX_PATH);
    g_sysRoot = Lower(winRoot);

    for (auto& p : v) {
        p.appWindow = HasPid(g_scanApp, p.pid);
        p.shell = HasPid(g_scanShell, p.pid);
    }
    // 父指针只按 PID 连；是不是真父子，等真的要杀它时再用创建时间核对（见 CollectTree）
    for (auto& p : v) {
        if (!p.ppid) continue;
        for (size_t i = 0; i < v.size(); ++i) {
            if (v[i].pid != p.ppid || v[i].pid == p.pid) continue;
            p.parent = (int)i;
            break;
        }
    }
    // 不做"保护继承"：父保护子看着合理，实际会连锁爆炸（services.exe、explorer.exe
    // 这类进程拉起半台机器，一旦继承，全关就变成"一个都关不掉"）。谁被保护只看它自己。
    return v;
}
static int FindIdx(const std::vector<ProcInfo>& g, DWORD pid) {
    for (size_t i = 0; i < g.size(); ++i) if (g[i].pid == pid) return (int)i;
    return -1;
}
// 整棵树（含自己），叶子在前。父子关系要过一遍创建时间校验：
// 父进程比子进程还年轻，说明那个 PID 已经被复用了，这条边不成立。
static std::vector<DWORD> CollectTree(std::vector<ProcInfo>& g, DWORD rootPid) {
    std::vector<DWORD> order;
    int ri = FindIdx(g, rootPid);
    if (ri < 0) return order;
    Enrich(g[(size_t)ri]);
    if (g[(size_t)ri].prot) return order;      // 根被保护，整棵树都不碰（防止"杀它儿子"式绕过）

    struct Node { int idx; int depth; };
    std::vector<Node> picked;
    std::vector<Node> stack;
    stack.push_back({ri, 0});
    int guard = 0;
    while (!stack.empty() && guard++ < 6000) {
        Node cur = stack.back(); stack.pop_back();
        ProcInfo& cp = g[(size_t)cur.idx];
        if (cur.idx != ri) {
            if (cp.parent < 0 || g[(size_t)cp.parent].pid != cp.ppid) continue;   // 找不到父，不当后代
            Enrich(cp);
            Enrich(g[(size_t)cp.parent]);
            ULONGLONG pa = g[(size_t)cp.parent].createTime, ch = cp.createTime;
            if (pa && ch && pa > ch) continue;                                    // 父比子年轻 = PID 复用
        }
        picked.push_back(cur);
        for (size_t i = 0; i < g.size(); ++i)
            if (g[i].parent == cur.idx && g[i].pid != cp.pid) stack.push_back({(int)i, cur.depth + 1});
    }
    std::sort(picked.begin(), picked.end(), [](const Node& a, const Node& b) { return a.depth > b.depth; });
    for (auto& n : picked) {
        ProcInfo& p = g[(size_t)n.idx];
        if (!p.prot) order.push_back(p.pid);
    }
    return order;
}
// 同族：同一 exe 路径的全部实例（路径读不到时退回同名），再加各自的后代。
// 先用名字免费筛一遍，再对同名候选核对路径——这样不用给所有进程开句柄。
static std::vector<DWORD> CollectFamily(std::vector<ProcInfo>& g, DWORD rootPid, std::wstring* rootPathOut) {
    std::vector<DWORD> out;
    int ri = FindIdx(g, rootPid);
    if (ri < 0) return out;
    Enrich(g[(size_t)ri]);
    std::wstring rp = Lower(g[(size_t)ri].path);
    std::wstring rn = StripExe(g[(size_t)ri].name);
    if (rootPathOut) *rootPathOut = g[(size_t)ri].path;

    std::vector<DWORD> seeds;
    for (auto& p : g) {
        if (p.pid == rootPid) {
            if (g[(size_t)ri].prot) continue;     // 根被保护，整族不动
            seeds.push_back(p.pid);
            continue;
        }
        if (StripExe(p.name) != rn) continue;
        Enrich(p);
        if (p.prot) continue;
        if (!rp.empty() && Lower(p.path) != rp) continue;
        seeds.push_back(p.pid);
    }
    std::vector<DWORD> seen;
    for (DWORD s : seeds) {
        for (DWORD pid : CollectTree(g, s)) {
            if (!HasPid(seen, pid)) { seen.push_back(pid); out.push_back(pid); }
        }
    }
    return out;
}
// 全关：普通档 = 有可见窗口的程序 + 它们没被保护的后代；深度档 = 所有非保护进程
static std::vector<DWORD> CollectAll(std::vector<ProcInfo>& g, bool deep, int* appCount) {
    std::vector<DWORD> out;
    std::vector<std::wstring> names;
    auto addApp = [&](const ProcInfo& p) {
        std::wstring key = Lower(p.path.empty() ? p.name : p.path);
        if (std::find(names.begin(), names.end(), key) == names.end()) names.push_back(key);
    };
    if (deep) {
        for (auto& p : g) {
            if (p.pid == 0 || p.pid == 4) continue;
            Enrich(p);
            if (p.prot) continue;
            out.push_back(p.pid);
            addApp(p);
        }
    } else {
        std::vector<DWORD> seeds;
        for (auto& p : g) {
            if (!p.appWindow) continue;
            Enrich(p);
            if (p.prot) continue;
            seeds.push_back(p.pid);
            addApp(p);
        }
        std::vector<DWORD> seen;
        for (DWORD s : seeds) {
            for (DWORD pid : CollectTree(g, s)) {
                if (!HasPid(seen, pid)) { seen.push_back(pid); out.push_back(pid); }
            }
        }
    }
    if (appCount) *appCount = (int)names.size();
    return out;
}
// ---------- 杀 ----------
enum KillRc { KR_OK = 0, KR_DENIED = 1, KR_GONE = 2, KR_SKIP = 3 };

static bool ProcAlive(DWORD pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    bool alive = (GetExitCodeProcess(h, &code) && code == STILL_ACTIVE);
    CloseHandle(h);
    return alive;
}
static KillRc KillOne(DWORD pid) {
    if (pid <= 4 || pid == GetCurrentProcessId()) return KR_SKIP;
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return ProcAlive(pid) ? KR_DENIED : KR_GONE;
    DWORD code = 0;
    if (GetExitCodeProcess(h, &code) && code != STILL_ACTIVE) { CloseHandle(h); return KR_GONE; }
    BOOL ok = TerminateProcess(h, 1);
    if (ok) WaitForSingleObject(h, 250);
    CloseHandle(h);
    if (ok) return KR_OK;
    return ProcAlive(pid) ? KR_DENIED : KR_GONE;
}

struct KillReport {
    int requested = 0;
    int closed = 0;
    int denied = 0;
    int blocked = 0;      // 命中保护判据、按策略不动的
    int survivors = 0;
    int respawned = 0;
    std::vector<std::wstring> survivedNames;
};

struct Sig { std::wstring pathLower; std::wstring nameLower; };

// 先礼后兵：给带可见窗口的程序发 WM_CLOSE，让它自己保存
static std::vector<DWORD>* g_closeSet = nullptr;
static BOOL CALLBACK CloseWindowProc(HWND h, LPARAM) {
    if (!g_closeSet || !IsAppWindow(h)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid && HasPid(*g_closeSet, pid)) PostMessageW(h, WM_CLOSE, 0, 0);
    return TRUE;
}
static void AskClose(const std::vector<DWORD>& pids) {
    g_closeSet = const_cast<std::vector<DWORD>*>(&pids);
    EnumWindows(CloseWindowProc, 0);
    g_closeSet = nullptr;
}
static bool SigNameMatch(const std::vector<Sig>& sigs, const ProcInfo& p) {
    std::wstring ln = StripExe(p.name);
    for (auto& s : sigs) if (s.nameLower == ln) return true;
    return false;
}
static bool MatchSig(const std::vector<Sig>& sigs, const ProcInfo& p) {
    std::wstring lp = Lower(p.path);
    std::wstring ln = StripExe(p.name);
    for (auto& s : sigs) {
        if (!s.pathLower.empty() && lp == s.pathLower) return true;
        if (s.pathLower.empty() && ln == s.nameLower) return true;
    }
    return false;
}

// 等这批进程自己退：每 50ms 探一次，全没了立刻收工——快程序不会被硬等
static int DepthOf(const std::vector<ProcInfo>& g, int idx) {
    int d = 0;
    while (idx >= 0 && d < 64) { idx = g[(size_t)idx].parent; ++d; }
    return d;
}
static bool WaitGone(const std::vector<DWORD>& pids, int timeoutMs) {
    int waited = 0;
    while (waited < timeoutMs) {
        bool any = false;
        for (DWORD p : pids) if (ProcAlive(p)) { any = true; break; }
        if (!any) return true;
        Sleep(50);
        waited += 50;
    }
    return false;
}

// 执行：先礼（WM_CLOSE + 最多 700ms 等它自己关）-> 硬杀（叶到根）-> 复检（残留补刀 / 被拉起来的再压）
static KillReport ExecuteKill(const std::vector<DWORD>& pids, bool graceful, bool watchRespawn) {
    KillReport rep;
    rep.requested = (int)pids.size();
    if (pids.empty()) return rep;

    if (graceful) {
        AskClose(pids);
        WaitGone(pids, GRACE_MS);
    }

    // 叶到根：先杀子进程，父进程就带不走它了
    DWORD mySess = 0;
    std::vector<ProcInfo> g = BuildGraph(&mySess);
    for (DWORD pid : pids) {
        int i = FindIdx(g, pid);
        if (i >= 0) Enrich(g[(size_t)i]);
    }
    std::vector<DWORD> ordered = pids;
    std::sort(ordered.begin(), ordered.end(), [&](DWORD a, DWORD b) {
        return DepthOf(g, FindIdx(g, a)) > DepthOf(g, FindIdx(g, b));
    });

    std::vector<Sig> sigs;
    for (DWORD pid : ordered) {
        int i = FindIdx(g, pid);
        if (i >= 0) {
            Sig s;
            s.pathLower = Lower(g[(size_t)i].path);
            s.nameLower = StripExe(g[(size_t)i].name);
            bool dup = false;
            for (auto& x : sigs) if (x.pathLower == s.pathLower && x.nameLower == s.nameLower) { dup = true; break; }
            if (!dup && sigs.size() < WATCH_MAX) sigs.push_back(s);
        }
        if (i >= 0 && g[(size_t)i].prot) { rep.blocked++; continue; }   // 执行前最后一道闸
        KillRc rc = KillOne(pid);
        if (rc == KR_DENIED) rep.denied++;
    }

    // 复检：还有活的才等这一轮（死的就不浪费 240ms）
    for (int round = 0; round < RESCAN_ROUNDS; ++round) {
        bool anyAlive = false;
        for (DWORD p : ordered) if (ProcAlive(p)) { anyAlive = true; break; }
        if (!anyAlive) break;
        Sleep(RESCAN_GAP_MS);
        std::vector<ProcInfo> gg = BuildGraph();
        for (auto& p : gg) {
            if (p.pid <= 4) continue;
            bool listed = HasPid(ordered, p.pid);
            if (!listed && !(watchRespawn && SigNameMatch(sigs, p))) continue;   // 名字先免费筛
            Enrich(p);
            if (p.prot) continue;
            bool revived = watchRespawn && MatchSig(sigs, p);
            if (!ProcAlive(p.pid)) continue;
            if (KillOne(p.pid) == KR_OK) {
                if (revived && !listed) rep.respawned++;
            }
        }
    }

    // 收尾统计：以"现在还活着没有"为准，这是唯一诚实的口径
    for (DWORD pid : ordered) {
        if (ProcAlive(pid)) {
            rep.survivors++;
            int i = FindIdx(g, pid);
            std::wstring n = (i >= 0) ? g[(size_t)i].name : (L"pid " + std::to_wstring(pid));
            if (rep.survivedNames.size() < 6) rep.survivedNames.push_back(n);
        } else {
            rep.closed++;
        }
    }
    return rep;
}

// ---------- 提示条 ----------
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
static std::wstring g_toastText;
static void ShowToast(const std::wstring& text, COLORREF bg, int ms);

LRESULT CALLBACK ToastProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(g_toastBg);
        FillRect(dc, &rc, br); DeleteObject(br);
        SetBkMode(dc, TRANSPARENT);
        HFONT f = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, L"Microsoft YaHei");
        HGDIOBJ old = SelectObject(dc, f);
        SetTextColor(dc, RGB(240, 240, 240));
        RECT r = rc; r.left += 14; r.right -= 14;
        DrawTextW(dc, g_toastText.c_str(), -1, &r,
                  DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, old); DeleteObject(f);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_TIMER:
        if (w == TIMER_TOAST) { KillTimer(h, TIMER_TOAST); DestroyWindow(h); }
        return 0;
    case WM_DESTROY:
        if (g_toastWnd == h) g_toastWnd = nullptr;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
static void ShowToast(const std::wstring& text, COLORREF bg, int ms) {
    if (g_toastWnd) { DestroyWindow(g_toastWnd); g_toastWnd = nullptr; }
    g_toastText = text;
    g_toastBg = bg;
    int w = 360, h = 44;
    SIZE sz = {0, 0};
    HDC dc = GetDC(nullptr);
    HFONT f = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Microsoft YaHei");
    HGDIOBJ old = SelectObject(dc, f);
    GetTextExtentPoint32W(dc, text.c_str(), (int)text.size(), &sz);
    SelectObject(dc, old); DeleteObject(f); ReleaseDC(nullptr, dc);
    w = sz.cx + 36 > w ? sz.cx + 36 : w;
    g_toastWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                 TOAST_CLASS, L"", WS_POPUP, 0, 0, w, h,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_toastWnd) return;
    ForceSize(g_toastWnd, w, h);
    ShowWindow(g_toastWnd, SW_SHOWNOACTIVATE);
    PlaceBottomRight(g_toastWnd, 16, 16);
    UpdateWindow(g_toastWnd);
    SetTimer(g_toastWnd, TIMER_TOAST, (UINT)ms, nullptr);
}

// ---------- 倒计时确认 ----------
static void ExecuteAllClose();
static void CancelAllClose(const wchar_t* why);

// 干完活把工作集还给系统：常驻时显示的内存一直是几百 KB 级
static void TrimSelf() {
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}LRESULT CALLBACK CountProc(HWND h, UINT m, WPARAM w, LPARAM l) {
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
        std::wstring line1 = Fmt(L"%d 秒后关闭 %d 个程序%s", g_countLeft, g_pendingApps,
                                 g_pendingDeep ? L"（深度：含后台）" : L"");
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
    if (g_countWnd) { DestroyWindow(g_countWnd); g_countWnd = nullptr; }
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
    g_pending.clear();
    Log(Fmt(L"kill all canceled (%s)", why));
    ShowToast(L"已取消：没有关闭任何程序", RGB(40, 40, 40), 1800);
    TrimSelf();
}

static void ReportToast(const wchar_t* verb, const KillReport& rep) {
    std::wstring msg = Fmt(L"%s：关闭 %d 个进程", verb, rep.closed);
    if (rep.respawned) msg += Fmt(L"，压掉复活 %d", rep.respawned);
    if (rep.blocked) msg += Fmt(L"，受保护 %d", rep.blocked);
    if (rep.denied) msg += Fmt(L"，权限不足 %d", rep.denied);
    if (rep.survivors) msg += Fmt(L"，仍存活 %d", rep.survivors);
    ShowToast(msg, (rep.survivors || rep.denied) ? RGB(96, 60, 30) : RGB(32, 32, 32), 2400);
}
static void ExecuteAllClose() {
    g_countActive = false;
    if (g_countWnd) { DestroyWindow(g_countWnd); g_countWnd = nullptr; }
    std::vector<DWORD> pids = g_pending;
    bool deep = g_pendingDeep;
    g_pending.clear();
    KillReport rep = ExecuteKill(pids, true, true);
    Log(Fmt(L"kill all: deep=%d targets=%d closed=%d blocked=%d denied=%d respawn=%d alive=%d",
            deep ? 1 : 0, rep.requested, rep.closed, rep.blocked, rep.denied, rep.respawned, rep.survivors));
    ReportToast(deep ? L"深度清理" : L"关闭全部", rep);
}
static void StartAllClose(bool deep) {
    if (g_countActive) { CancelAllClose(L"second hotkey"); return; }
    std::vector<ProcInfo> g = BuildGraph();
    int apps = 0;
    g_pending = CollectAll(g, deep, &apps);
    g_pendingApps = apps;
    g_pendingDeep = deep;
    g_countLeft = g_countdownSecs;
    g_countActive = true;
    Log(Fmt(L"kill all armed: deep=%d apps=%d procs=%d", deep ? 1 : 0, apps, (int)g_pending.size()));
    if (g_pending.empty()) {
        g_countActive = false;
        ShowToast(L"没有可关闭的程序", RGB(32, 32, 32), 1800);
        return;
    }
    ShowCountdown();
}

// ---------- 三种动作 ----------
static DWORD ForegroundPid() {
    HWND fg = GetForegroundWindow();
    if (!fg) return 0;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid;
}
static void DoKillForeground() {
    DWORD pid = ForegroundPid();
    if (!pid) { Log(L"kill: no foreground window"); ShowToast(L"没找到前台窗口", RGB(90, 30, 30), 2200); return; }
    std::vector<ProcInfo> g = BuildGraph();
    int idx = FindIdx(g, pid);
    if (pid == GetCurrentProcessId() || idx < 0) {
        ShowToast(L"前台就是本程序自己，忽略", RGB(90, 30, 30), 2200);
        return;
    }
    Enrich(g[(size_t)idx]);
    if (g[(size_t)idx].prot) {
        std::wstring why = WhyText(g[(size_t)idx].why);
        Log(Fmt(L"kill: protected pid=%lu name=%s", pid, g[(size_t)idx].name.c_str()));
        ShowToast(why, RGB(96, 60, 30), 2600);
        return;
    }
    std::vector<DWORD> pids = CollectTree(g, pid);
    std::wstring name = g[(size_t)idx].name;
    KillReport rep = ExecuteKill(pids, true, true);
    Log(Fmt(L"kill foreground: %s pid=%lu procs=%d closed=%d denied=%d respawn=%d alive=%d",
            name.c_str(), pid, rep.requested, rep.closed, rep.denied, rep.respawned, rep.survivors));
    ReportToast((L"已结束 " + name).c_str(), rep);
}
static void DoKillFamily() {
    DWORD pid = ForegroundPid();
    if (!pid) { ShowToast(L"没找到前台窗口", RGB(90, 30, 30), 2200); return; }
    std::vector<ProcInfo> g = BuildGraph();
    int idx = FindIdx(g, pid);
    if (pid == GetCurrentProcessId() || idx < 0) {
        ShowToast(L"前台就是本程序自己，忽略", RGB(90, 30, 30), 2200);
        return;
    }
    Enrich(g[(size_t)idx]);
    if (g[(size_t)idx].prot) {
        ShowToast(L"不动它：" + std::wstring(WhyText(g[(size_t)idx].why)), RGB(96, 60, 30), 3000);
        return;
    }
    std::wstring name = g[(size_t)idx].name;
    std::vector<DWORD> pids = CollectFamily(g, pid, nullptr);
    KillReport rep = ExecuteKill(pids, true, true);
    Log(Fmt(L"kill family: %s pid=%lu procs=%d closed=%d denied=%d respawn=%d alive=%d",
            name.c_str(), pid, rep.requested, rep.closed, rep.denied, rep.respawned, rep.survivors));
    ReportToast((L"已清空 " + name + L" 的全部实例").c_str(), rep);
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
static void WriteStatusFile() {
    if (g_statusPath.empty()) return;
    std::wstring s;
    s += L"pid=" + std::to_wstring(GetCurrentProcessId()) + L"\r\n";
    s += L"backend=native\r\n";
    s += L"single_hotkey=" + g_singleKeys + L"\r\n";
    s += L"family_hotkey=" + g_familyKeys + L"\r\n";
    s += L"all_hotkey=" + g_allKeys + L"\r\n";
    s += L"started=" + g_startedAt + L"\r\n";
    WriteTextFile(g_statusPath, s, true);
}
static std::wstring FirstKey(const std::wstring& chain) {
    size_t p = chain.find(L';');
    return Trim(p == std::wstring::npos ? chain : chain.substr(0, p));
}

// ---------- 命令行 ----------
static UINT OutCodePage() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD t = (h && h != INVALID_HANDLE_VALUE) ? GetFileType(h) : FILE_TYPE_UNKNOWN;
    if (t == FILE_TYPE_CHAR) { UINT cp = GetConsoleOutputCP(); if (cp) return cp; }
    return CP_UTF8;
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
struct CliHit { DWORD pid; std::wstring name; bool ok; bool skip = false; };
static int EmitReport(const KillReport& rep, const std::vector<CliHit>& hits, const wchar_t* verb) {
    if (g_cliJson) {
        std::wstring j = L"{\"action\":\"" + std::wstring(verb) + L"\",\"ok\":";
        j += (rep.survivors == 0 && rep.denied == 0) ? L"true" : L"false";
        j += g_cliDryRun ? L",\"dry_run\":true" : L",\"dry_run\":false";
        j += L",\"requested\":" + std::to_wstring(rep.requested);
        j += L",\"closed\":" + std::to_wstring(rep.closed);
        j += L",\"blocked\":" + std::to_wstring(rep.blocked) + L",\"denied\":" + std::to_wstring(rep.denied);
        j += L",\"respawned\":" + std::to_wstring(rep.respawned);
        j += L",\"survivors\":" + std::to_wstring(rep.survivors);
        j += L",\"targets\":[";
        for (size_t i = 0; i < hits.size(); ++i) {
            if (i) j += L",";
            j += L"{\"pid\":" + std::to_wstring(hits[i].pid) + L",\"name\":\"" + JsonEsc(hits[i].name) +
                 L"\",\"ok\":" + (hits[i].ok ? L"true" : L"false") + L"}";
        }
        j += L"]}\r\n";
        CliJson(j);
    } else {
        for (auto& h : hits)
            CliOut(Fmt(L"%s\t%lu\t%s\r\n", g_cliDryRun ? L"WOULD" : (h.skip ? L"SKIP" : (h.ok ? L"OK" : L"FAIL")),
                       h.pid, h.name.c_str()));
        CliOut(Fmt(L"%s: 目标 %d 个进程，关闭 %d，受保护 %d，权限不足 %d，压掉复活 %d，仍存活 %d\r\n",
                   verb, rep.requested, rep.closed, rep.blocked, rep.denied, rep.respawned, rep.survivors));
    }
    if (hits.empty()) return 3;
    if (rep.blocked && !rep.survivors && !rep.denied) return 5;   // 命中保护：按策略不动，不算失败
    return (rep.survivors || rep.denied) ? 1 : 0;
}
static CliHit HitOf(const std::vector<ProcInfo>& g, DWORD pid, bool ok) {
    CliHit h; h.pid = pid; h.ok = ok;
    int i = FindIdx(g, pid);
    h.name = (i >= 0) ? g[(size_t)i].name : (L"pid " + std::to_wstring(pid));
    return h;
}
static int CliKillForeground() {
    DWORD pid = ForegroundPid();
    if (!pid) {
        if (g_cliJson) CliJson(L"{\"action\":\"kill-foreground\",\"ok\":false,\"error\":\"no foreground window\"}\r\n");
        else CliOut(L"没有前台窗口\r\n");
        return 3;
    }
    std::vector<ProcInfo> g = BuildGraph();
    int idx = FindIdx(g, pid);
    if (idx < 0) {
        std::vector<CliHit> hits; hits.push_back(HitOf(g, pid, false));
        KillReport rep; rep.requested = 1; rep.denied = 1;
        return EmitReport(rep, hits, L"kill-foreground");
    }
    Enrich(g[(size_t)idx]);
    if (g[(size_t)idx].prot) {
        CliHit hh = HitOf(g, pid, false); hh.skip = true;
        std::vector<CliHit> hits; hits.push_back(hh);
        KillReport rep; rep.requested = 1; rep.blocked = 1;
        CliOut(std::wstring(L"已拒绝：") + g[(size_t)idx].name + L" —— " + WhyText(g[(size_t)idx].why) + L"\r\n");
        Log(Fmt(L"cli kill-foreground refused: pid=%lu why=%d", pid, g[(size_t)idx].why));
        return EmitReport(rep, hits, L"kill-foreground");
    }
    std::vector<DWORD> pids = CollectTree(g, pid);
    KillReport rep;
    if (g_cliDryRun) {
        rep.requested = (int)pids.size();
        std::vector<CliHit> hits;
        for (DWORD p : pids) hits.push_back(HitOf(g, p, true));
        Log(Fmt(L"cli kill-foreground dry-run: targets=%d", rep.requested));
        return EmitReport(rep, hits, L"kill-foreground");
    }
    rep = ExecuteKill(pids, true, true);
    std::vector<CliHit> hits;
    for (DWORD p : pids) hits.push_back(HitOf(g, p, !ProcAlive(p)));
    Log(Fmt(L"cli kill-foreground: pid=%lu procs=%d closed=%d denied=%d alive=%d",
            pid, rep.requested, rep.closed, rep.denied, rep.survivors));
    return EmitReport(rep, hits, L"kill-foreground");
}
static int CliKillFamily() {
    if (!g_cliDryRun && !g_cliYes) {
        if (g_cliJson) CliJson(L"{\"action\":\"kill-family\",\"ok\":false,\"error\":\"need --yes\"}\r\n");
        else CliOut(L"kill-family 会关掉同一程序的全部实例（含后台）：先 --dry-run 看命中，确认后加 --yes\r\n");
        return 2;
    }
    DWORD pid = ForegroundPid();
    if (!pid) {
        if (g_cliJson) CliJson(L"{\"action\":\"kill-family\",\"ok\":false,\"error\":\"no foreground window\"}\r\n");
        else CliOut(L"没有前台窗口\r\n");
        return 3;
    }
    std::vector<ProcInfo> g = BuildGraph();
    int idx = FindIdx(g, pid);
    if (idx < 0) {
        std::vector<CliHit> hits; hits.push_back(HitOf(g, pid, false));
        KillReport rep; rep.requested = 1; rep.denied = 1;
        return EmitReport(rep, hits, L"kill-family");
    }
    Enrich(g[(size_t)idx]);
    if (g[(size_t)idx].prot) {
        CliHit hh = HitOf(g, pid, false); hh.skip = true;
        std::vector<CliHit> hits; hits.push_back(hh);
        KillReport rep; rep.requested = 1; rep.blocked = 1;
        CliOut(std::wstring(L"已拒绝：") + g[(size_t)idx].name + L" —— " + WhyText(g[(size_t)idx].why) + L"\r\n");
        Log(Fmt(L"cli kill-family refused: pid=%lu why=%d", pid, g[(size_t)idx].why));
        return EmitReport(rep, hits, L"kill-family");
    }
    std::vector<DWORD> pids = CollectFamily(g, pid, nullptr);
    KillReport rep;
    std::vector<CliHit> hits;
    if (g_cliDryRun) {
        rep.requested = (int)pids.size();
        for (DWORD p : pids) hits.push_back(HitOf(g, p, true));
    } else {
        rep = ExecuteKill(pids, true, true);
        for (DWORD p : pids) hits.push_back(HitOf(g, p, !ProcAlive(p)));
    }
    Log(Fmt(L"cli kill-family: root=%lu procs=%d closed=%d denied=%d alive=%d",
            pid, rep.requested, rep.closed, rep.denied, rep.survivors));
    return EmitReport(rep, hits, L"kill-family");
}
static int CliKillPids(const std::vector<DWORD>& pids) {
    std::vector<ProcInfo> g = BuildGraph();
    std::vector<DWORD> all;
    std::vector<CliHit> hits;
    int blockedN = 0, missingN = 0;
    for (DWORD pid : pids) {
        int idx = FindIdx(g, pid);
        if (idx < 0) {
            ++missingN;
            CliHit hh; hh.pid = pid; hh.name = Fmt(L"pid %lu", pid); hh.ok = false; hh.skip = true;
            hits.push_back(hh);
            CliOut(std::wstring(L"未找到：") + hh.name + L" —— 该进程已经退出\r\n");
            continue;
        }
        Enrich(g[(size_t)idx]);
        if (g[(size_t)idx].prot) {
            ++blockedN;
            CliHit hh = HitOf(g, pid, false); hh.skip = true;
            hits.push_back(hh);
            CliOut(std::wstring(L"已拒绝：") + g[(size_t)idx].name + L" —— " + WhyText(g[(size_t)idx].why) + L"\r\n");
            Log(Fmt(L"cli kill-pid refused: pid=%lu why=%d", pid, g[(size_t)idx].why));
            continue;
        }
        for (DWORD p : CollectTree(g, pid)) if (!HasPid(all, p)) all.push_back(p);
    }
    if (all.empty() && !g_cliDryRun) {
        KillReport rep; rep.requested = blockedN + missingN; rep.blocked = blockedN; rep.denied = missingN;
        return EmitReport(rep, hits, L"kill-pid");
    }
    KillReport rep;
    if (g_cliDryRun) {
        rep.requested = (int)all.size() + blockedN + missingN;
        rep.blocked = blockedN;
        rep.denied = missingN;
        for (DWORD p : all) hits.push_back(HitOf(g, p, true));
    } else {
        rep = ExecuteKill(all, true, true);
        rep.blocked += blockedN;
        rep.denied += missingN;
        for (DWORD p : all) hits.push_back(HitOf(g, p, !ProcAlive(p)));
    }
    Log(Fmt(L"cli kill-pid: procs=%d closed=%d denied=%d alive=%d",
            rep.requested, rep.closed, rep.denied, rep.survivors));
    return EmitReport(rep, hits, L"kill-pid");
}
static int CliKillAll() {
    if (!g_cliDryRun && !g_cliYes) {
        if (g_cliJson) CliJson(L"{\"action\":\"kill-all\",\"ok\":false,\"error\":\"need --yes\"}\r\n");
        else CliOut(L"kill-all 会关掉全部可见程序：先 --dry-run 看会命中谁，确认再加 --yes（连后台加 --deep）\r\n");
        return 2;
    }
    std::vector<ProcInfo> g = BuildGraph();
    int apps = 0;
    std::vector<DWORD> pids = CollectAll(g, g_cliDeep, &apps);
    std::vector<CliHit> hits;
    KillReport rep;
    if (g_cliDryRun) {
        rep.requested = (int)pids.size();
        for (DWORD p : pids) hits.push_back(HitOf(g, p, true));
    } else {
        rep = ExecuteKill(pids, true, true);
        for (DWORD p : pids) hits.push_back(HitOf(g, p, !ProcAlive(p)));
    }
    Log(Fmt(L"cli kill-all: deep=%d apps=%d targets=%d closed=%d denied=%d respawn=%d alive=%d",
            g_cliDeep ? 1 : 0, apps, rep.requested, rep.closed, rep.denied, rep.respawned, rep.survivors));
    if (!g_cliJson) CliOut(Fmt(L"（按程序去重：%d 个）\r\n", apps));
    return EmitReport(rep, hits, L"kill-all");
}
static std::wstring ReadStatusField(const wchar_t* key) {
    if (g_statusPath.empty()) return L"";
    HANDLE f = CreateFileW(g_statusPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    char buf[4096] = {0};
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
static int CliDebugGraph() {
    DWORD dbgSess = 0;
    std::vector<ProcInfo> g = BuildGraph(&dbgSess);
    Log(Fmt(L"debug-graph: mySess=%lu", dbgSess));
    for (auto& p : g) Enrich(p);
    std::wstring out = L"pid\tppid\tname\tsess\tprot\twhy\twin\tshell\tpathlen\tpath\r\n";
    for (auto& p : g) {
        out += Fmt(L"%lu\t%lu\t%s\t%lu\t%d\t%d\t%d\t%d\t%d\t%s\r\n",
                   p.pid, p.ppid, p.name.c_str(), p.sess, p.prot ? 1 : 0, p.why,
                   p.appWindow ? 1 : 0, p.shell ? 1 : 0,
                   (int)p.path.size(), p.path.c_str());
    }
    WriteTextFile(g_dir + L"\\graph.tsv", out, true);
    CliOut(Fmt(L"已写出 graph.tsv：%d 个进程\r\n", (int)g.size()));
    return 0;
}
static int CliStatus() {
    HWND h = FindWindowW(MAIN_CLASS, APP_TITLE);
    bool running = h != nullptr;
    DWORD pid = 0;
    if (h) GetWindowThreadProcessId(h, &pid);
    std::vector<ProcInfo> g = BuildGraph();
    int appsNormal = 0, appsDeep = 0;
    CollectAll(g, false, &appsNormal);
    CollectAll(g, true, &appsDeep);
    int totalProcs = (int)g.size(), winProcs = 0, protProcs = 0;
    for (auto& p : g) { Enrich(p); if (p.appWindow) winProcs++; if (p.prot) protProcs++; }
    std::wstring single = g_singleKeys, family = g_familyKeys, all = g_allKeys;
    if (single.empty()) single = ReadStatusField(L"single_hotkey");
    if (family.empty()) family = ReadStatusField(L"family_hotkey");
    if (all.empty()) all = ReadStatusField(L"all_hotkey");
    if (single.empty()) single = L"(未知)";
    if (family.empty()) family = L"(未知)";
    if (all.empty()) all = L"(未知)";
    if (g_cliJson) {
        std::wstring j = L"{\"action\":\"status\",\"running\":";
        j += running ? L"true" : L"false";
        j += L",\"pid\":" + std::to_wstring(running ? pid : 0);
        j += L",\"backend\":\"native\"";
        j += L",\"single_hotkey\":\"" + JsonEsc(single) + L"\"";
        j += L",\"family_hotkey\":\"" + JsonEsc(family) + L"\"";
        j += L",\"all_hotkey\":\"" + JsonEsc(all) + L"\"";
        j += L",\"total\":" + std::to_wstring(totalProcs) + L",\"windowed\":" + std::to_wstring(winProcs) + L",\"protected\":" + std::to_wstring(protProcs);
        j += L",\"targets\":" + std::to_wstring(appsNormal);
        j += L",\"targets_deep\":" + std::to_wstring(appsDeep) + L"}\r\n";
        CliJson(j);
    } else {
        CliOut(Fmt(L"运行中: %s（PID %lu）\r\n", running ? L"是" : L"否", running ? pid : 0));
        CliOut(L"后端: native（直接调系统 API，不依赖外部 exe）\r\n");
        CliOut(L"前台键: " + single + L"\r\n");
        CliOut(L"同族键: " + family + L"\r\n");
        CliOut(L"全关键: " + all + L"\r\n");
        CliOut(Fmt(L"进程总数 %d，有可见窗口 %d，受保护 %d\r\n", totalProcs, winProcs, protProcs));
        CliOut(Fmt(L"可关闭: %d 个程序（深度 %d 个）\r\n", appsNormal, appsDeep));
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
    else if (cmd == L"kill-all-deep") msg = WM_KF_KILL_ALL_DEEP;
    else if (cmd == L"kill-foreground") msg = WM_KF_KILL_FOREGROUND;
    else if (cmd == L"kill-family") msg = WM_KF_KILL_FAMILY;
    else if (cmd == L"cancel") msg = WM_KF_CANCEL;
    else { CliOut(L"--send 只认 kill-all / kill-all-deep / kill-foreground / kill-family / cancel\r\n"); return 2; }
    PostMessageW(h, msg, 0, 0);
    if (g_cliJson) CliJson(L"{\"action\":\"send\",\"ok\":true,\"command\":\"" + JsonEsc(cmd) + L"\"}\r\n");
    else CliOut(L"已投递: " + cmd + L"\r\n");
    return 0;
}
static void CliHelp() {
    CliOut(
        L"KillForeground — 结束程序（前台 / 同族 / 全部）\r\n"
        L"\r\n"
        L"  --kill-foreground               结束前台程序，连它的后台进程\r\n"
        L"  --kill-family --yes             结束同一程序的全部实例（同 exe 路径），连后台\r\n"
        L"  --kill-pid 1234[,5678]          结束指定 PID，连它的后代\r\n"
        L"  --kill-all --yes                关闭所有可见程序（后台常驻默认不动）\r\n"
        L"  --kill-all --deep --yes         深度清理：连后台进程一起关\r\n"
        L"  --status                        常驻实例状态与可关目标数\r\n"
        L"  --send <命令>                    让常驻实例干活\r\n"
        L"        kill-all | kill-all-deep | kill-foreground | kill-family | cancel\r\n"
        L"\r\n"
        L"改热键（写进 settings.ini 并立即生效）：\r\n"
        L"  --set-hotkey \"Alt+F11;Alt+F12\"          前台键\r\n"
        L"  --set-family-hotkey \"Ctrl+Alt+F12\"      同族键\r\n"
        L"  --set-all-hotkey \"Ctrl+Alt+Q\"           全关键\r\n"
        L"  --reload / --quit\r\n"
        L"\r\n"
        L"公共开关：--json（UTF-8）  --quiet（只留退出码）  --dry-run（只列不杀）\r\n"
        L"退出码：0 成功 / 1 有失败（权限不足或有残留）/ 2 参数错 / 3 没目标 / 4 常驻没在跑 / 5 命中保护，未执行\r\n");
}

// ---------- 托盘图标 ----------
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
            unsigned char* q = px + i * 4;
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
        DeleteObject(color);
    }
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return icon;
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
    lstrcpynW(nid.szTip, L"KillForeground  |  双击结束前台，右键菜单", 128);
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
    std::wstring fs, ff, fa;
    LoadSettings(&fs, &ff, &fa);
    std::vector<Hotkey> ns = ParseChain(fs), nf = ParseChain(ff), na = ParseChain(fa);
    if (ns.empty() || nf.empty() || na.empty()) {
        Log(Fmt(L"reload (%s) FAILED: 解析不出可用按键", why));
        ShowToast(ns.empty() ? L"settings.ini 的前台键解析不出来，沿用原设置"
                  : nf.empty() ? L"settings.ini 的同族键解析不出来，沿用原设置"
                  : L"settings.ini 的全关键解析不出来，沿用原设置",
                  RGB(96, 30, 30), 3000);
        return;
    }
    for (UINT i = 0; i < 8; ++i) {
        UnregisterHotKey(g_hwnd, HOT_BASE_SINGLE + i);
        UnregisterHotKey(g_hwnd, HOT_BASE_FAMILY + i);
        UnregisterHotKey(g_hwnd, HOT_BASE_ALL + i);
    }
    g_singleChain = ns; g_familyChain = nf; g_allChain = na;
    g_singleKeys.clear(); g_familyKeys.clear(); g_allKeys.clear();
    g_singleN = BindAll(g_singleChain, HOT_BASE_SINGLE, &g_singleKeys);
    g_familyN = BindAll(g_familyChain, HOT_BASE_FAMILY, &g_familyKeys);
    g_allN = BindAll(g_allChain, HOT_BASE_ALL, &g_allKeys);
    if (!g_singleN || !g_familyN || !g_allN) {
        if (!g_retryCount) SetTimer(g_hwnd, TIMER_RETRY, RETRY_INTERVAL_MS, nullptr);
    }
    WriteStatusFile();
    Log(Fmt(L"reload (%s): single=%s family=%s all=%s", why,
            g_singleKeys.c_str(), g_familyKeys.c_str(), g_allKeys.c_str()));
    ShowToast(L"前台 " + g_singleKeys + L"  同族 " + g_familyKeys + L"  全关 " + g_allKeys,
              (g_singleN || g_familyN || g_allN) ? RGB(32, 32, 32) : RGB(96, 30, 30), 2600);
}
static void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    std::wstring i1 = L"结束当前前台程序（连同子进程）";
    std::wstring iF = L"结束同一程序的全部实例";
    std::wstring i2 = L"关闭所有可见程序";
    std::wstring iD = L"深度清理（连后台一起关）";
    std::wstring k1 = FirstKey(g_singleKeys.empty() ? std::wstring(DEFAULT_SINGLE) : g_singleKeys);
    std::wstring kf = FirstKey(g_familyKeys.empty() ? std::wstring(DEFAULT_FAMILY) : g_familyKeys);
    std::wstring k2 = FirstKey(g_allKeys.empty() ? std::wstring(DEFAULT_ALL) : g_allKeys);
    if (!k1.empty()) i1 += L"  (" + k1 + L")";
    if (!kf.empty()) iF += L"  (" + kf + L")";
    if (!k2.empty()) { i2 += L"  (" + k2 + L")"; iD += L"  (" + k2 + L")"; }
    AppendMenuW(m, MF_STRING, IDM_KILL_FG, i1.c_str());
    AppendMenuW(m, MF_STRING, IDM_KILL_FAMILY, iF.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_KILL_ALL, i2.c_str());
    AppendMenuW(m, MF_STRING, IDM_KILL_ALL_DEEP, iD.c_str());
    AppendMenuW(m, g_countActive ? MF_STRING : MF_STRING | MF_GRAYED, IDM_CANCEL, L"取消倒计时");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_RELOAD, L"重新读取设置（热键）");
    AppendMenuW(m, MF_STRING, IDM_SETTINGS, L"打开设置文件");
    AppendMenuW(m, MF_STRING, IDM_WHITELIST, L"打开保护名单");
    AppendMenuW(m, MF_STRING, IDM_LOGFILE, L"打开日志");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"退出");

    POINT pt; GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                  pt.x, pt.y, 0, g_hwnd, nullptr);
    DestroyMenu(m);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    switch (cmd) {
    case IDM_KILL_FG: DoKillForeground(); break;
    case IDM_KILL_FAMILY: DoKillFamily(); break;
    case IDM_KILL_ALL: StartAllClose(false); break;
    case IDM_KILL_ALL_DEEP: StartAllClose(true); break;
    case IDM_CANCEL: CancelAllClose(L"tray menu"); break;
    case IDM_RELOAD: ReloadHotkeys(L"tray menu"); break;
    case IDM_SETTINGS: ShellExecuteW(nullptr, L"open", g_settingsPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case IDM_WHITELIST: ShellExecuteW(nullptr, L"open", g_whiteUserPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case IDM_LOGFILE: ShellExecuteW(nullptr, L"open", g_logPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case IDM_EXIT: PostMessageW(g_hwnd, WM_KF_QUIT, 0, 0); break;
    default: break;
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
        } else if (id >= HOT_BASE_FAMILY && id < HOT_BASE_FAMILY + 8) {
            Log(L"hotkey fired: family");
            DoKillFamily();
        } else if (id >= HOT_BASE_ALL && id < HOT_BASE_ALL + 8) {
            Log(L"hotkey fired: all");
            StartAllClose(false);
        }
        return 0;
    }
    case WM_KF_KILL_ALL: StartAllClose(false); return 0;
    case WM_KF_KILL_ALL_DEEP: StartAllClose(true); return 0;
    case WM_KF_KILL_FAMILY: DoKillFamily(); return 0;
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
    case WM_TIMER:
        if (w == TIMER_RETRY) {
            for (UINT i = 0; i < 8; ++i) {
                UnregisterHotKey(h, HOT_BASE_SINGLE + i);
                UnregisterHotKey(h, HOT_BASE_FAMILY + i);
                UnregisterHotKey(h, HOT_BASE_ALL + i);
            }
            g_singleN = BindAll(g_singleChain, HOT_BASE_SINGLE, &g_singleKeys);
            g_familyN = BindAll(g_familyChain, HOT_BASE_FAMILY, &g_familyKeys);
            g_allN = BindAll(g_allChain, HOT_BASE_ALL, &g_allKeys);
            if (g_singleN && g_familyN && g_allN) { KillTimer(h, TIMER_RETRY); WriteStatusFile(); }
            else if (++g_retryCount > RETRY_MAX) KillTimer(h, TIMER_RETRY);
        }
        return 0;
    }
    if (g_taskbarCreatedMsg && m == g_taskbarCreatedMsg) {
        g_trayAdded = false;
        TrayAdd();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    wchar_t local[MAX_PATH * 2]; local[0] = 0;
    GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH * 2);
    g_dir = std::wstring(local) + L"\\KillForeground";
    CreateDirectoryW(g_dir.c_str(), nullptr);
    g_logPath = g_dir + L"\\killfg.log";
    g_settingsPath = g_dir + L"\\settings.ini";
    g_statusPath = g_dir + L"\\status.txt";
    g_whiteUserPath = g_dir + L"\\whitelist.txt";
    g_whiteDefaultPath = g_dir + L"\\whitelist.default.txt";

    wchar_t self[MAX_PATH * 2]; self[0] = 0;
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    g_selfName = BaseName(self);
    g_selfDirLower = Lower(g_selfName.empty() ? std::wstring() : std::wstring(self).substr(0, std::wstring(self).size() - g_selfName.size()));
    {
        SYSTEMTIME st; GetLocalTime(&st);
        g_startedAt = Fmt(L"%04d-%02d-%02d %02d:%02d:%02d", st.wYear, st.wMonth, st.wDay,
                          st.wHour, st.wMinute, st.wSecond);
    }

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    EnsureSettingsKeys();
    std::wstring hkSingle, hkFamily, hkAll;
    LoadSettings(&hkSingle, &hkFamily, &hkAll);
    LoadCountdownSetting();
    LoadCountdownSetting();
    int cliCmd = 0;      // 1 前台 2 pid 3 全部 4 同族 5 状态 7 send 8 前台键 9 全关键 10 重载 11 退出 12 同族键
    bool cliHelp = false;
    std::wstring setSingle, setAll, setFamily;
    std::vector<DWORD> cliPids;
    std::wstring sendCmd;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--hotkey" && i + 1 < argc) hkSingle = argv[++i];
        else if (a == L"--family-hotkey" && i + 1 < argc) hkFamily = argv[++i];
        else if (a == L"--all-hotkey" && i + 1 < argc) hkAll = argv[++i];
        else if (a == L"--announce") g_announce = true;
        else if (a == L"--json") g_cliJson = true;
        else if (a == L"--quiet") g_cliQuiet = true;
        else if (a == L"--dry-run") g_cliDryRun = true;
        else if (a == L"--yes") g_cliYes = true;
        else if (a == L"--deep") g_cliDeep = true;
        else if (a == L"--help" || a == L"-h" || a == L"/?") cliHelp = true;
        else if (a == L"--kill-foreground" || a == L"--kill-fg") cliCmd = 1;
        else if (a == L"--kill-all") cliCmd = 3;
        else if (a == L"--kill-family") cliCmd = 4;
        else if (a == L"--status") cliCmd = 5;
        else if (a == L"--debug-graph") cliCmd = 20;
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
        else if (a == L"--set-family-hotkey" && i + 1 < argc) { cliCmd = 12; setFamily = argv[++i]; }
        else if (a == L"--reload") cliCmd = 10;
        else if (a == L"--quit") cliCmd = 11;
    }
    if (argv) LocalFree(argv);

    if (cliCmd || cliHelp) {
        AttachConsole(ATTACH_PARENT_PROCESS);
        if (cliHelp) { CliHelp(); return 0; }
        LoadWhitelist();
        switch (cliCmd) {
        case 1: return CliKillForeground();
        case 2: return CliKillPids(cliPids);
        case 3: return CliKillAll();
        case 4: return CliKillFamily();
        case 5: return CliStatus();
        case 7: return CliSend(sendCmd);
        case 20: return CliDebugGraph();
        case 8: {
            std::wstring s = DEFAULT_SINGLE, f = DEFAULT_FAMILY, a = DEFAULT_ALL;
            LoadSettings(&s, &f, &a);
            SaveSettings(setSingle, f, a);
            HWND w = FindWindowW(MAIN_CLASS, APP_TITLE);
            if (w) PostMessageW(w, WM_KF_RELOAD, 0, 0);
            WriteTextFile(g_whiteUserPath, ReadWholeFileUtf8(g_whiteUserPath), true);  // 首次运行时把文件落盘
            CliOut(L"已写入 settings.ini：" + setSingle + L"\r\n");
            return 0;
        }
        case 9: {
            std::wstring s = DEFAULT_SINGLE, f = DEFAULT_FAMILY, a = DEFAULT_ALL;
            LoadSettings(&s, &f, &a);
            SaveSettings(s, f, setAll);
            HWND w = FindWindowW(MAIN_CLASS, APP_TITLE);
            if (w) PostMessageW(w, WM_KF_RELOAD, 0, 0);
            CliOut(L"已写入 settings.ini：" + setAll + L"\r\n");
            return 0;
        }
        case 12: {
            std::wstring s = DEFAULT_SINGLE, f = DEFAULT_FAMILY, a = DEFAULT_ALL;
            LoadSettings(&s, &f, &a);
            SaveSettings(s, setFamily, a);
            HWND w = FindWindowW(MAIN_CLASS, APP_TITLE);
            if (w) PostMessageW(w, WM_KF_RELOAD, 0, 0);
            CliOut(L"已写入 settings.ini：" + setFamily + L"\r\n");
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

    HANDLE mutex = CreateMutexW(nullptr, TRUE, MUTEX_NAME);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    WNDCLASSEXW wc; ZeroMemory(&wc, sizeof(wc)); wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainProc; wc.hInstance = hInst; wc.lpszClassName = MAIN_CLASS;
    RegisterClassExW(&wc);
    WNDCLASSEXW wt = wc; wt.lpfnWndProc = ToastProc; wt.lpszClassName = TOAST_CLASS;
    RegisterClassExW(&wt);
    WNDCLASSEXW wc2 = wc; wc2.lpfnWndProc = CountProc; wc2.lpszClassName = COUNT_CLASS;
    RegisterClassExW(&wc2);

    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, MAIN_CLASS, APP_TITLE, WS_POPUP,
                             0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;

    g_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
    LoadWhitelist();
    TrayAdd();

    g_singleChain = ParseChain(hkSingle);
    g_familyChain = ParseChain(hkFamily);
    g_allChain = ParseChain(hkAll);
    if (g_singleChain.empty()) { Log(Fmt(L"single_hotkey 无效: %s，回退默认", hkSingle.c_str())); g_singleChain = ParseChain(DEFAULT_SINGLE); }
    if (g_familyChain.empty()) { Log(Fmt(L"family_hotkey 无效: %s，回退默认", hkFamily.c_str())); g_familyChain = ParseChain(DEFAULT_FAMILY); }
    if (g_allChain.empty()) { Log(Fmt(L"all_hotkey 无效: %s，回退默认", hkAll.c_str())); g_allChain = ParseChain(DEFAULT_ALL); }

    Log(Fmt(L"start: pid=%lu backend=native v3 exe=%s", GetCurrentProcessId(), g_selfName.c_str()));

    g_singleN = BindAll(g_singleChain, HOT_BASE_SINGLE, &g_singleKeys);
    g_familyN = BindAll(g_familyChain, HOT_BASE_FAMILY, &g_familyKeys);
    g_allN = BindAll(g_allChain, HOT_BASE_ALL, &g_allKeys);
    if (!g_singleN || !g_familyN || !g_allN) {
        Log(L"hotkey busy, retrying every 5s");
        SetTimer(g_hwnd, TIMER_RETRY, RETRY_INTERVAL_MS, nullptr);
    }
    WriteStatusFile();

    if (g_announce)
        ShowToast(L"前台 " + g_singleKeys + L"  同族 " + g_familyKeys + L"  全关 " + g_allKeys,
                  RGB(32, 32, 32), 2600);

    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (mutex) CloseHandle(mutex);
    return 0;
}
