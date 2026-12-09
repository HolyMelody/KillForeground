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

    const int WM_HOTKEY = 0x0312;
    const uint MOD_ALT = 1, MOD_CONTROL = 2, MOD_SHIFT = 4, MOD_WIN = 8;
    const int HOTKEY_ID = 0x4B46;

    const uint MB_YESNO = 0x4;
    const uint MB_ICONWARNING = 0x30;
    const uint MB_ICONERROR = 0x10;
    const uint MB_TOPMOST = 0x40000;
    const uint MB_SETFOREGROUND = 0x10000;
    const int IDYES = 6;

    static bool g_ask = false;
    static bool g_announce = false;
    static string g_retExe = "";
    static string g_activeHotkey = "";
    static List<HotkeySpec> g_candidates = new List<HotkeySpec>();
    static Host g_host = null;
    static System.Windows.Forms.Timer g_retry = null;

    static readonly string LogPath = Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        @"KillForeground\killfg.log");

    static readonly HashSet<string> Shield = new HashSet<string>(StringComparer.OrdinalIgnoreCase) {
        "explorer", "dwm", "csrss", "winlogon", "wininit", "services", "lsass", "smss", "system",
        "topbar", "rs-shell", "rust-explorer", "ret-host", "ret", "结束前台程序", "textinputhost", "shellexperiencehost"
    };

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
            string dir = Path.GetDirectoryName(LogPath);
            if (!Directory.Exists(dir)) { Directory.CreateDirectory(dir); }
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
            if (m.Msg == WM_HOTKEY) { DoKill(); }
            base.WndProc(ref m);
        }
    }

    static bool TryBind()
    {
        foreach (HotkeySpec spec in g_candidates)
        {
            if (RegisterHotKey(g_host.Handle, HOTKEY_ID, spec.Mods, spec.Vk))
            {
                g_activeHotkey = spec.Text;
                Log("hotkey bound: " + spec.Text);
                if (g_announce) { ShowToast("已就绪  " + spec.Text, false); }
                return true;
            }
            Log("hotkey busy: " + spec.Text);
        }
        return false;
    }

    static void DoKill()
    {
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
            ProcessStartInfo psi = new ProcessStartInfo(g_retExe, "kill --pid " + pid + " --tree --silent");
            psi.UseShellExecute = false;
            psi.CreateNoWindow = true;
            Process child = Process.Start(psi);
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
        bool selftest = false;

        for (int i = 0; i < args.Length; i++)
        {
            string a = args[i].ToLowerInvariant();
            if (a == "--ask") { g_ask = true; }
            else if (a == "--announce") { g_announce = true; }
            else if (a == "--selftest") { selftest = true; }
            else if (a == "--hotkey" && i + 1 < args.Length) { hotkeyArg = args[i + 1]; i++; }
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

        if (g_retExe.Length == 0)
        {
            g_retExe = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                @"RustEndTask\bin\ret.exe");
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

        Log("start: pid=" + Process.GetCurrentProcess().Id + " candidates=" + hotkeyArg);

        g_host = new Host();
        bool ok = TryBind();

        if (selftest)
        {
            string path = Path.Combine(Path.GetTempPath(), "killfg_selftest.txt");
            File.WriteAllText(path, ok ? ("register_ok " + g_activeHotkey) : "register_failed");
            if (ok) { UnregisterHotKey(g_host.Handle, HOTKEY_ID); }
            g_host.DestroyHandle();
            return ok ? 0 : 3;
        }

        if (!ok)
        {
            // 开机时其它程序可能还没释放热键，5 秒后重试，最多试 3 分钟
            Log("all candidates busy, retry every 5s");
            g_retry = new System.Windows.Forms.Timer();
            g_retry.Interval = 5000;
            int tries = 0;
            g_retry.Tick += delegate
            {
                tries++;
                if (TryBind())
                {
                    g_retry.Stop();
                }
                else if (tries >= 36)
                {
                    g_retry.Stop();
                    Log("give up after 36 retries");
                    ShowToast("热键全被占用，请改 --hotkey 参数", true);
                }
            };
            g_retry.Start();
        }

        Application.Run();

        if (g_retry != null) { g_retry.Stop(); }
        UnregisterHotKey(g_host.Handle, HOTKEY_ID);
        Log("exit");
        return 0;
    }
}