using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Windows.Forms;

class KillForeground
{
    [DllImport("user32.dll")] static extern bool RegisterHotKey(IntPtr hWnd, int id, uint fsModifiers, uint vk);
    [DllImport("user32.dll")] static extern bool UnregisterHotKey(IntPtr hWnd, int id);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr hWnd, StringBuilder s, int n);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int MessageBoxW(IntPtr hWnd, string text, string caption, uint type);
    [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr hWnd, IntPtr after, int x, int y, int cx, int cy, uint flags);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct PROCESSENTRY32
    {
        public uint dwSize;
        public uint cntUsage;
        public uint th32ProcessID;
        public IntPtr th32DefaultHeapID;
        public uint th32ModuleID;
        public uint cntThreads;
        public uint th32ParentProcessID;
        public int pcPriClassBase;
        public uint dwFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string szExeFile;
    }
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr CreateToolhelp32Snapshot(uint flags, uint pid);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool Process32First(IntPtr snap, ref PROCESSENTRY32 pe);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern bool Process32Next(IntPtr snap, ref PROCESSENTRY32 pe);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool CloseHandle(IntPtr h);
    [DllImport("psapi.dll")] static extern bool EmptyWorkingSet(IntPtr hProcess);
    [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();

    const int WM_HOTKEY = 0x0312;
    const uint MOD_ALT = 1, MOD_CONTROL = 2, MOD_SHIFT = 4, MOD_WIN = 8;
    const int HOTKEY_ID = 0x4B46;
    const int HOTKEY_ID_ALL = 0x4B47;

    const uint MB_YESNO = 0x4;
    const uint MB_ICONWARNING = 0x30;
    const uint MB_ICONERROR = 0x10;
    const uint MB_TOPMOST = 0x40000;
    const uint MB_SETFOREGROUND = 0x10000;
    const int IDYES = 6;

    const int COUNTDOWN_SECS = 5;

    static bool g_ask = false;
    static bool g_announce = false;
    static string g_retExe = "";
    static string g_activeHotkey = "";
    static string g_activeAllHotkey = "";
    static string g_allOnly = "";
    static int g_session = 0;
    static List<HotkeySpec> g_candidates = new List<HotkeySpec>();
    static List<HotkeySpec> g_allCandidates = new List<HotkeySpec>();
    static Host g_host = null;
    static System.Windows.Forms.Timer g_retry = null;
    static CountdownForm g_countdown = null;
    static bool g_noTrim = false;
    static DateTime g_lastActivity = DateTime.Now;

    static readonly string DataDir = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "KillForeground");
    static readonly string LogPath = Path.Combine(DataDir, "killfg.log");
    static readonly string WhitelistPath = Path.Combine(DataDir, "whitelist.txt");

    static readonly HashSet<string> Shield = new HashSet<string>(StringComparer.OrdinalIgnoreCase) {
        "explorer", "dwm", "csrss", "winlogon", "wininit", "services", "lsass", "smss", "system",
        "topbar", "rs-shell", "rust-explorer", "ret-host", "ret", "结束前台程序", "textinputhost", "shellexperiencehost",
        "reshell", "parfait_crash_handler", "imewatchdog", "ctfmon", "cmd", "conhost"
    };

    // 由这些外壳进程直接拉起的，视为"用户自己启动的应用顶层"
    static readonly HashSet<string> ShellParents = new HashSet<string>(StringComparer.OrdinalIgnoreCase) {
        "explorer", "topbar", "reshell", "rust-explorer", "winlogon", "userinit"
    };

    // 这些进程的子孙一律不动（外壳与工具自身，不是"应用"）
    static readonly HashSet<string> ProtectedTree = new HashSet<string>(StringComparer.OrdinalIgnoreCase) {
        "topbar", "rs-shell", "reshell", "rust-explorer", "ret-host", "ret",
        "textinputhost", "shellexperiencehost", "imewatchdog", "parfait_crash_handler", "结束前台程序"
    };

    // 系统自带但属于"用户应用"的，允许被一起关掉
    static readonly HashSet<string> InboxApps = new HashSet<string>(StringComparer.OrdinalIgnoreCase) {
        "notepad", "mspaint", "calc", "wordpad", "write", "snippingtool", "snippingtool2",
        "magnify", "osk", "charmap", "dfrgui", "msra", "quickassist"
    };

    static Dictionary<int, int> g_ppid = new Dictionary<int, int>();
    static Dictionary<int, string> g_pname = new Dictionary<int, string>();

    const string WhitelistDefault =
        "# 一键全关时跳过的程序（进程名，不含 .exe，一行一个，大小写不敏感）\r\n" +
        "# 以 # 开头是注释。改完不用重启程序，下次触发自动重新读取。\r\n" +
        "# 想连自己一起关，就把下面这些行删掉。\r\n" +
        "# path: 开头按完整路径里的片段匹配，用来挡掉某个目录下的所有进程。\r\n" +
        "结束前台程序\r\n" +
        "doubao\r\n" +
        "Everything\r\n" +
        "path:\\AppData\\Local\\Doubao\\\r\n";

    class HotkeySpec
    {
        public uint Mods;
        public uint Vk;
        public string Text;
    }

    static void Log(string s)
    {
        try
        {
            if (!Directory.Exists(DataDir)) { Directory.CreateDirectory(DataDir); }
            FileInfo fi = new FileInfo(LogPath);
            if (fi.Exists && fi.Length > 1000000) { fi.Delete(); }
            File.AppendAllText(LogPath,
                DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss") + "  " + s + Environment.NewLine,
                new UTF8Encoding(false));
        }
        catch { }
    }

    class Toast : Form
    {
        System.Windows.Forms.Timer timer;
        public Toast(string text, bool warn)
        {
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.Manual;
            TopMost = true;
            ShowInTaskbar = false;
            BackColor = warn ? Color.FromArgb(96, 32, 32) : Color.FromArgb(30, 30, 30);
            Size = new Size(360, 66);
            Label lbl = new Label();
            lbl.Text = text;
            lbl.ForeColor = Color.White;
            lbl.Dock = DockStyle.Fill;
            lbl.TextAlign = ContentAlignment.MiddleLeft;
            lbl.Padding = new Padding(14, 0, 10, 0);
            lbl.Font = new Font("Microsoft YaHei UI", 9.5f);
            Controls.Add(lbl);

            Rectangle wa = Screen.PrimaryScreen.WorkingArea;
            Location = new Point(wa.Right - Width - 24, wa.Bottom - Height - 80);

            timer = new System.Windows.Forms.Timer();
            timer.Interval = warn ? 2600 : 1800;
            timer.Tick += delegate { timer.Stop(); Close(); };
        }
        protected override bool ShowWithoutActivation { get { return true; } }
        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams cp = base.CreateParams;
                cp.ExStyle |= 0x08000000; // WS_EX_NOACTIVATE
                cp.ExStyle |= 0x00000080; // WS_EX_TOOLWINDOW
                return cp;
            }
        }
        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            SetWindowPos(Handle, new IntPtr(-1), 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0010 | 0x0040);
            timer.Start();
        }
    }

    static void ShowToast(string text, bool warn)
    {
        try { new Toast(text, warn).Show(); } catch { }
    }

    class CountdownForm : Form
    {
        public bool Canceled = false;
        bool finishing = false;
        System.Windows.Forms.Timer timer;
        Label lbl;
        Button btn;
        int left;

        public CountdownForm(int secs)
        {
            left = secs;
            Text = "KillForegroundCountdown";
            FormBorderStyle = FormBorderStyle.None;
            StartPosition = FormStartPosition.Manual;
            TopMost = true;
            ShowInTaskbar = false;
            BackColor = Color.FromArgb(30, 30, 30);
            Size = new Size(420, 118);

            lbl = new Label();
            lbl.ForeColor = Color.White;
            lbl.Font = new Font("Microsoft YaHei UI", 11f, FontStyle.Bold);
            lbl.TextAlign = ContentAlignment.MiddleCenter;
            lbl.SetBounds(12, 18, 396, 34);
            lbl.Text = "即将关闭全部程序 · " + left + " 秒";
            Controls.Add(lbl);

            Label hint = new Label();
            hint.ForeColor = Color.FromArgb(170, 170, 170);
            hint.Font = new Font("Microsoft YaHei UI", 8.5f);
            hint.TextAlign = ContentAlignment.MiddleCenter;
            hint.SetBounds(12, 54, 396, 20);
            hint.Text = "点“取消” 或 再按一次热键 可中止";
            Controls.Add(hint);

            btn = new Button();
            btn.Text = "取 消";
            btn.SetBounds(160, 80, 100, 28);
            btn.FlatStyle = FlatStyle.Flat;
            btn.ForeColor = Color.White;
            btn.BackColor = Color.FromArgb(60, 60, 60);
            btn.Click += delegate { Cancel(); };
            Controls.Add(btn);

            Click += delegate { Cancel(); };

            Rectangle wa = Screen.PrimaryScreen.WorkingArea;
            Location = new Point(wa.Right - Width - 24, wa.Bottom - Height - 160);

            timer = new System.Windows.Forms.Timer();
            timer.Interval = 1000;
            timer.Tick += delegate
            {
                left--;
                if (left <= 0) { timer.Stop(); finishing = true; Close(); return; }
                lbl.Text = "即将关闭全部程序 · " + left + " 秒";
            };
        }

        void Cancel()
        {
            Canceled = true;
            finishing = true;
            if (timer != null) { timer.Stop(); }
            Close();
        }

        public void CancelFromHotkey()
        {
            Cancel();
        }

        protected override void OnFormClosing(FormClosingEventArgs e)
        {
            // 被外部关掉（Alt+F4、WM_CLOSE）一律当成取消，绝不因为关窗口就清场
            if (!finishing) { Canceled = true; }
            base.OnFormClosing(e);
        }

        protected override bool ShowWithoutActivation { get { return true; } }
        protected override CreateParams CreateParams
        {
            get
            {
                CreateParams cp = base.CreateParams;
                cp.ExStyle |= 0x08000000; // WS_EX_NOACTIVATE
                cp.ExStyle |= 0x00000080; // WS_EX_TOOLWINDOW
                return cp;
            }
        }
        protected override void OnShown(EventArgs e)
        {
            base.OnShown(e);
            SetWindowPos(Handle, new IntPtr(-1), 0, 0, 0, 0, 0x0001 | 0x0002 | 0x0010 | 0x0040);
            timer.Start();
        }
    }

    class Host : NativeWindow
    {
        public Host()
        {
            CreateParams cp = new CreateParams();
            cp.Caption = "KillForegroundHotkeyWindow";
            cp.Parent = new IntPtr(-3); // HWND_MESSAGE
            CreateHandle(cp);
        }
        protected override void WndProc(ref Message m)
        {
            if (m.Msg == WM_HOTKEY)
            {
                int id = m.WParam.ToInt32();
                if (id == HOTKEY_ID) { DoKill(); }
                else if (id == HOTKEY_ID_ALL) { DoKillAllFlow(); }
            }
            base.WndProc(ref m);
        }
    }

    static bool BindOne(List<HotkeySpec> list, int id, ref string active)
    {
        foreach (HotkeySpec spec in list)
        {
            if (RegisterHotKey(g_host.Handle, id, spec.Mods, spec.Vk))
            {
                active = spec.Text;
                Log("hotkey bound: " + spec.Text + " (id=" + id + ")");
                return true;
            }
            Log("hotkey busy: " + spec.Text + " (id=" + id + ")");
        }
        return false;
    }

    static bool TryBind()
    {
        bool ok = BindOne(g_candidates, HOTKEY_ID, ref g_activeHotkey);
        if (ok && g_announce) { ShowToast("已就绪  单杀 " + g_activeHotkey, false); }
        return ok;
    }

    static bool TryBindAll()
    {
        if (g_allCandidates.Count == 0) { return true; }
        bool ok = BindOne(g_allCandidates, HOTKEY_ID_ALL, ref g_activeAllHotkey);
        if (ok && g_announce) { ShowToast("已就绪  全关 " + g_activeAllHotkey, false); }
        return ok;
    }

    // 派发结束进程：有 ret 就用 ret（能整棵树、能明确报"受保护进程"），
    // 没装 RustEndTask 就退回系统自带 taskkill，保证换台电脑拷过去也能用
    static Process StartKill(int pid)
    {
        string file, args;
        if (File.Exists(g_retExe))
        {
            file = g_retExe;
            args = "kill --pid " + pid + " --tree --silent";
        }
        else
        {
            file = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.System), "taskkill.exe");
            args = "/F /T /PID " + pid;
        }
        ProcessStartInfo psi = new ProcessStartInfo(file, args);
        psi.UseShellExecute = false;
        psi.CreateNoWindow = true;
        return Process.Start(psi);
    }

    // ---------- 单杀：前台窗口 ----------
    static void DoKill()
    {
        g_lastActivity = DateTime.Now;
        IntPtr h = GetForegroundWindow();
        if (h == IntPtr.Zero) { ShowToast("没有前台窗口", true); return; }

        uint pid;
        GetWindowThreadProcessId(h, out pid);
        if (pid == 0) { ShowToast("取不到前台窗口的进程", true); return; }

        Process p = null;
        try { p = Process.GetProcessById((int)pid); } catch { }
        if (p == null) { return; }

        string name = p.ProcessName;
        if (Shield.Contains(name)) { Log("shielded, ignored: " + name + " pid=" + pid); return; }

        StringBuilder sb = new StringBuilder(512);
        GetWindowText(h, sb, sb.Capacity);
        string title = sb.ToString();
        if (title.Length > 40) { title = title.Substring(0, 40) + "…"; }

        if (g_ask)
        {
            string msg = "结束下面这个程序？\n\n名称：" + name + "\nPID：" + pid + "\n标题：" + title;
            int r = MessageBoxW(IntPtr.Zero, msg, "结束前台程序", MB_YESNO | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
            if (r != IDYES) { return; }
        }

        try
        {
            Process child = StartKill((int)pid);
            child.WaitForExit(15000);
            if (child.ExitCode == 0)
            {
                Log("killed: " + name + " pid=" + pid + " title=" + title);
                ShowToast("已结束  " + name + "  (PID " + pid + ")", false);
            }
            else
            {
                Log("kill failed: " + name + " pid=" + pid + " exit=" + child.ExitCode);
                ShowToast("结束失败：" + name + " 退出码 " + child.ExitCode, true);
            }
        }
        catch (Exception ex)
        {
            Log("spawn failed: " + ex.Message);
            ShowToast("调用失败：" + ex.Message, true);
        }
    }

    // ---------- 全关：倒计时 + 取消 ----------
    static void DoKillAllFlow()
    {
        g_lastActivity = DateTime.Now;
        if (g_countdown != null)
        {
            // 倒计时期间又按了一次 => 取消
            g_countdown.CancelFromHotkey();
            Log("kill all canceled by second hotkey");
            return;
        }

        List<Process> preview = CollectAllTargets();
        if (preview.Count == 0) { ShowToast("没有可关闭的程序", true); return; }

        CountdownForm f = new CountdownForm(COUNTDOWN_SECS);
        g_countdown = f;
        f.ShowDialog();
        g_countdown = null;

        if (f.Canceled) { Log("kill all canceled"); return; }

        List<Process> targets = CollectAllTargets();
        if (targets.Count == 0) { ShowToast("没有可关闭的程序", true); return; }

        StringBuilder names = new StringBuilder();
        foreach (Process p in targets)
        {
            if (names.Length > 0) { names.Append(","); }
            names.Append(p.ProcessName);
        }
        Log("kill all: targets=" + targets.Count + " [" + names.ToString() + "]");

        List<Process> children = new List<Process>();
        List<Process> owners = new List<Process>();
        int ok = 0, fail = 0;
        foreach (Process p in targets)
        {
            try
            {
                children.Add(StartKill(p.Id));
                owners.Add(p);
            }
            catch (Exception ex)
            {
                fail++;
                Log("spawn failed: " + p.ProcessName + " " + ex.Message);
            }
        }

        for (int i = 0; i < children.Count; i++)
        {
            Process c = children[i];
            Process o = owners[i];
            try
            {
                if (!c.WaitForExit(15000)) { fail++; Log("kill timeout: " + o.ProcessName + " pid=" + o.Id); continue; }
                if (c.ExitCode == 0) { ok++; Log("killed: " + o.ProcessName + " pid=" + o.Id); }
                else { fail++; Log("kill failed: " + o.ProcessName + " pid=" + o.Id + " exit=" + c.ExitCode); }
            }
            catch
            {
                fail++;
            }
        }

        Log("kill all done: ok=" + ok + " fail=" + fail);
        if (fail == 0) { ShowToast("已关闭 " + ok + " 个程序", false); }
        else { ShowToast("已关闭 " + ok + " 个，失败 " + fail + " 个", true); }
    }

    static void LoadWhitelist(out HashSet<string> names, out List<string> paths)
    {
        names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        paths = new List<string>();
        try
        {
            if (!File.Exists(WhitelistPath))
            {
                if (!Directory.Exists(DataDir)) { Directory.CreateDirectory(DataDir); }
                File.WriteAllText(WhitelistPath, WhitelistDefault, new UTF8Encoding(true));
            }
            foreach (string raw in File.ReadAllLines(WhitelistPath, Encoding.UTF8))
            {
                string line = raw.Trim();
                if (line.Length == 0 || line.StartsWith("#")) { continue; }
                if (line.StartsWith("path:", StringComparison.OrdinalIgnoreCase))
                {
                    string frag = line.Substring(5).Trim();
                    if (frag.Length > 0) { paths.Add(frag); }
                    continue;
                }
                if (line.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) { line = line.Substring(0, line.Length - 4); }
                names.Add(line);
            }
        }
        catch (Exception ex) { Log("whitelist read failed: " + ex.Message); }
    }

    static void SnapshotTree()
    {
        g_ppid.Clear();
        g_pname.Clear();
        IntPtr snap = CreateToolhelp32Snapshot(2, 0);
        if (snap == IntPtr.Zero || snap == new IntPtr(-1)) { return; }
        try
        {
            PROCESSENTRY32 pe = new PROCESSENTRY32();
            pe.dwSize = (uint)Marshal.SizeOf(typeof(PROCESSENTRY32));
            if (!Process32First(snap, ref pe)) { return; }
            do
            {
                string n = pe.szExeFile;
                if (n != null && n.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) { n = n.Substring(0, n.Length - 4); }
                g_ppid[(int)pe.th32ProcessID] = (int)pe.th32ParentProcessID;
                g_pname[(int)pe.th32ProcessID] = n;
            }
            while (Process32Next(snap, ref pe));
        }
        finally { CloseHandle(snap); }
    }

    static bool AncestorBlocked(int pid, HashSet<string> wlNames, List<string> wlPaths, HashSet<int> ignorePids)
    {
        int cur = pid;
        for (int guard = 0; guard < 32; guard++)
        {
            int pp;
            if (!g_ppid.TryGetValue(cur, out pp)) { return false; }
            if (pp == 0 || pp == cur || pp == 4) { return false; }
            string pn;
            if (!g_pname.TryGetValue(pp, out pn)) { return false; }
            if (ProtectedTree.Contains(pn) || wlNames.Contains(pn)) { return true; }
            if (ignorePids != null && ignorePids.Contains(pp)) { return true; }
            cur = pp;
        }
        return false;
    }

    static bool PathWhitelisted(string path, List<string> wlPaths)
    {
        foreach (string frag in wlPaths)
        {
            if (path.IndexOf(frag, StringComparison.OrdinalIgnoreCase) >= 0) { return true; }
        }
        return false;
    }

    // 目标 = 当前用户会话 + 不在屏蔽/白名单 + 可执行文件在 %SystemRoot% 与 WindowsApps 之外
    //        且为"应用顶层"：有可见窗口，或由外壳进程直接启动；子进程交给 ret kill --tree 连带
    static List<Process> CollectAllTargets()
    {
        List<Process> list = new List<Process>();
        string winDir = Environment.GetFolderPath(Environment.SpecialFolder.Windows);
        if (winDir.EndsWith("\\")) { winDir = winDir.Substring(0, winDir.Length - 1); }
        string winApps = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "WindowsApps");
        string winApps86 = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), "WindowsApps");
        HashSet<string> wlNames;
        List<string> wlPaths;
        LoadWhitelist(out wlNames, out wlPaths);
        int selfPid = Process.GetCurrentProcess().Id;
        HashSet<string> only = null;
        if (g_allOnly.Length > 0)
        {
            only = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (string s in g_allOnly.Split(new char[] { ',', ';' }, StringSplitOptions.RemoveEmptyEntries))
            {
                only.Add(s.Trim());
            }
        }

        SnapshotTree();

        foreach (Process p in Process.GetProcesses())
        {
            try
            {
                if (p.Id == selfPid) { continue; }
                if (p.SessionId != g_session) { continue; }
                string name = p.ProcessName;
                if (Shield.Contains(name)) { continue; }
                if (wlNames.Contains(name)) { continue; }
                if (only != null && !only.Contains(name)) { continue; }

                string path = "";
                try { path = p.MainModule.FileName; } catch { continue; }
                if (path == null || path.Length == 0) { continue; }
                if (PathWhitelisted(path, wlPaths)) { continue; }
                bool inbox = InboxApps.Contains(name);
                if (!inbox)
                {
                    if (path.StartsWith(winDir + "\\", StringComparison.OrdinalIgnoreCase)) { continue; }
                    if (path.StartsWith(winApps + "\\", StringComparison.OrdinalIgnoreCase)) { continue; }
                    if (path.StartsWith(winApps86 + "\\", StringComparison.OrdinalIgnoreCase)) { continue; }
                }

                // --all-only 是调试/定点清理用，显式点名时不套祖辈规则
                if (only == null && AncestorBlocked(p.Id, wlNames, wlPaths, null)) { continue; }
                list.Add(p);
            }
            catch { }
        }

        // 去掉"祖辈也在目标里"的进程：由 --tree 连带，不必重复杀
        HashSet<int> pids = new HashSet<int>();
        foreach (Process p in list) { pids.Add(p.Id); }
        List<Process> final = new List<Process>();
        HashSet<string> emptyNames = new HashSet<string>();
        List<string> emptyPaths = new List<string>();
        foreach (Process p in list)
        {
            if (only != null || !AncestorBlocked(p.Id, emptyNames, emptyPaths, pids)) { final.Add(p); }
        }
        return final;
    }

    static HotkeySpec ParseHotkey(string text)
    {
        string[] parts = text.Split('+');
        uint mods = 0, vk = 0;
        foreach (string raw in parts)
        {
            string t = raw.Trim();
            if (t.Length == 0) { continue; }
            if (t.Equals("Ctrl", StringComparison.OrdinalIgnoreCase)) { mods |= MOD_CONTROL; }
            else if (t.Equals("Alt", StringComparison.OrdinalIgnoreCase)) { mods |= MOD_ALT; }
            else if (t.Equals("Shift", StringComparison.OrdinalIgnoreCase)) { mods |= MOD_SHIFT; }
            else if (t.Equals("Win", StringComparison.OrdinalIgnoreCase)) { mods |= MOD_WIN; }
            else if (t.Equals("Pause", StringComparison.OrdinalIgnoreCase)) { vk = 0x13; }
            else if (t.Length >= 2 && (t[0] == 'F' || t[0] == 'f'))
            {
                int n;
                if (int.TryParse(t.Substring(1), out n) && n >= 1 && n <= 24) { vk = (uint)(0x6F + n); }
            }
            else if (t.Length == 1) { vk = (uint)char.ToUpperInvariant(t[0]); }
        }
        if (vk == 0) { return null; }
        HotkeySpec s = new HotkeySpec();
        s.Mods = mods; s.Vk = vk; s.Text = text.Trim();
        return s;
    }

    [STAThread]
    static int Main(string[] args)
    {
        string hotkeyArg = "Alt+F12;Ctrl+Alt+Shift+F12;Ctrl+Alt+K";
        string allHotkeyArg = "Ctrl+Alt+Shift+Q;Ctrl+Alt+Q";
        bool selftest = false;
        bool listAll = false;
        bool testAll = false;
        bool testKill = false;

        for (int i = 0; i < args.Length; i++)
        {
            string a = args[i].ToLowerInvariant();
            if (a == "--ask") { g_ask = true; }
            else if (a == "--announce") { g_announce = true; }
            else if (a == "--selftest") { selftest = true; }
            else if (a == "--list-all") { listAll = true; }
            else if (a == "--test-all") { testAll = true; }
            else if (a == "--test-kill") { testKill = true; }
            else if (a == "--no-trim") { g_noTrim = true; }
            else if (a == "--hotkey" && i + 1 < args.Length) { hotkeyArg = args[i + 1]; i++; }
            else if (a == "--all-hotkey" && i + 1 < args.Length) { allHotkeyArg = args[i + 1]; i++; }
            else if (a == "--all-only" && i + 1 < args.Length) { g_allOnly = args[i + 1]; i++; }
            else if (a == "--ret" && i + 1 < args.Length) { g_retExe = args[i + 1]; i++; }
        }

        string[] pieces = hotkeyArg.Split(new char[] { ';', ',' }, StringSplitOptions.RemoveEmptyEntries);
        foreach (string piece in pieces)
        {
            HotkeySpec spec = ParseHotkey(piece);
            if (spec != null) { g_candidates.Add(spec); }
        }
        if (g_candidates.Count == 0)
        {
            HotkeySpec d = ParseHotkey("Alt+F12");
            if (d != null) { g_candidates.Add(d); }
        }

        string[] pieces2 = allHotkeyArg.Split(new char[] { ';', ',' }, StringSplitOptions.RemoveEmptyEntries);
        foreach (string piece in pieces2)
        {
            HotkeySpec spec = ParseHotkey(piece);
            if (spec != null) { g_allCandidates.Add(spec); }
        }

        if (g_retExe.Length == 0)
        {
            g_retExe = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                @"RustEndTask\bin\ret.exe");
        }

        g_session = Process.GetCurrentProcess().SessionId;

        if (listAll)
        {
            List<Process> ts = CollectAllTargets();
            StringBuilder sbOut = new StringBuilder();
            sbOut.AppendLine("session=" + g_session + " targets=" + ts.Count);
            foreach (Process p in ts)
            {
                string path = "";
                try { path = p.MainModule.FileName; } catch { }
                sbOut.AppendLine("  " + p.ProcessName + "\t" + p.Id + "\t" + path);
            }
            // GUI 子系统程序拿不到控制台输出，落盘一份供验证
            File.WriteAllText(Path.Combine(Path.GetTempPath(), "killfg_list.txt"), sbOut.ToString(), new UTF8Encoding(false));
            Console.WriteLine(sbOut.ToString());
            return 0;
        }

        bool created = false;
        Mutex mutex = new Mutex(true, "KillForegroundHotkey_SingleInstance", out created);
        if (!created)
        {
            if (selftest)
            {
                File.WriteAllText(Path.Combine(Path.GetTempPath(), "killfg_selftest.txt"), "already_running");
            }
            return 0;
        }

        Log("start: pid=" + Process.GetCurrentProcess().Id + " candidates=" + hotkeyArg + " all=" + allHotkeyArg
            + " backend=" + (File.Exists(g_retExe) ? "ret" : "taskkill"));

        g_host = new Host();
        bool ok = TryBind();
        bool okAll = TryBindAll();

        if (selftest)
        {
            string path = Path.Combine(Path.GetTempPath(), "killfg_selftest.txt");
            string text = (ok ? ("register_ok " + g_activeHotkey) : "register_failed")
                        + " | all="
                        + (okAll ? (g_activeAllHotkey.Length > 0 ? g_activeAllHotkey : "disabled") : "register_failed");
            File.WriteAllText(path, text);
            if (ok) { UnregisterHotKey(g_host.Handle, HOTKEY_ID); }
            if (okAll) { UnregisterHotKey(g_host.Handle, HOTKEY_ID_ALL); }
            g_host.DestroyHandle();
            return ok ? 0 : 3;
        }

        if (!ok || !okAll)
        {
            // 开机时其它程序可能还没释放热键，5 秒后重试，最多试 3 分钟
            Log("some candidates busy, retry every 5s");
            g_retry = new System.Windows.Forms.Timer();
            g_retry.Interval = 5000;
            int tries = 0;
            g_retry.Tick += delegate
            {
                tries++;
                bool a = ok || TryBind();
                ok = a;
                bool b = okAll || TryBindAll();
                okAll = b;
                if (ok && okAll) { g_retry.Stop(); }
                else if (tries >= 36)
                {
                    g_retry.Stop();
                    Log("give up after 36 retries");
                    ShowToast("热键全被占用，请改 --hotkey 参数", true);
                }
            };
            g_retry.Start();
        }

        if (!g_noTrim)
        {
            // 立刻把启动时加载的页面交还给系统，之后每分钟空闲时再修剪一次
            System.Windows.Forms.Timer trim0 = new System.Windows.Forms.Timer();
            trim0.Interval = 1500;
            trim0.Tick += delegate
            {
                trim0.Stop();
                try { if (EmptyWorkingSet(GetCurrentProcess())) { Log("trimmed (startup)"); } } catch { }
            };
            trim0.Start();

            System.Windows.Forms.Timer trim = new System.Windows.Forms.Timer();
            trim.Interval = 60000;
            trim.Tick += delegate
            {
                if ((DateTime.Now - g_lastActivity).TotalSeconds < 30) { return; }
                try { if (EmptyWorkingSet(GetCurrentProcess())) { Log("trimmed (idle)"); } } catch { }
            };
            trim.Start();
        }

        if (testKill)
        {
            System.Windows.Forms.Timer t3 = new System.Windows.Forms.Timer();
            t3.Interval = 2000;
            t3.Tick += delegate { t3.Stop(); DoKill(); };
            t3.Start();
        }

        if (testAll)
        {
            System.Windows.Forms.Timer t2 = new System.Windows.Forms.Timer();
            t2.Interval = 2000;
            t2.Tick += delegate { t2.Stop(); DoKillAllFlow(); };
            t2.Start();
        }

        Application.Run();

        if (g_retry != null) { g_retry.Stop(); }
        UnregisterHotKey(g_host.Handle, HOTKEY_ID);
        UnregisterHotKey(g_host.Handle, HOTKEY_ID_ALL);
        Log("exit");
        return 0;
    }
}

