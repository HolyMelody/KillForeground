using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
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
    static string g_retExe = "";

    static readonly HashSet<string> Shield = new HashSet<string>(StringComparer.OrdinalIgnoreCase) {
        "explorer", "dwm", "csrss", "winlogon", "wininit", "services", "lsass", "smss", "system",
        "topbar", "rs-shell", "rust-explorer", "ret-host", "ret", "结束前台程序", "textinputhost", "shellexperiencehost"
    };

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
            // 置顶之后再强制提到最顶层，避免被其它置顶窗口压住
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
        if (Shield.Contains(name)) { return; }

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
                ShowToast("已结束  " + name + "  (PID " + pid + ")", false);
            }
            else
            {
                ShowToast("结束失败：" + name + " 退出码 " + child.ExitCode, true);
            }
        }
        catch (Exception ex)
        {
            ShowToast("调用失败：" + ex.Message, true);
        }
    }

    [STAThread]
    static int Main(string[] args)
    {
        uint mods = MOD_CONTROL | MOD_ALT;
        uint vk = (uint)Keys.K;
        bool selftest = false;

        for (int i = 0; i < args.Length; i++)
        {
            string a = args[i].ToLowerInvariant();
            if (a == "--ask") { g_ask = true; }
            else if (a == "--selftest") { selftest = true; }
            else if (a == "--hotkey" && i + 1 < args.Length)
            {
                mods = 0; vk = 0;
                string[] parts = args[i + 1].Split('+');
                foreach (string raw in parts)
                {
                    string t = raw.Trim();
                    if (t.Equals("Ctrl", StringComparison.OrdinalIgnoreCase)) { mods |= MOD_CONTROL; }
                    else if (t.Equals("Alt", StringComparison.OrdinalIgnoreCase)) { mods |= MOD_ALT; }
                    else if (t.Equals("Shift", StringComparison.OrdinalIgnoreCase)) { mods |= MOD_SHIFT; }
                    else if (t.Equals("Win", StringComparison.OrdinalIgnoreCase)) { mods |= MOD_WIN; }
                    else if (t.Equals("F1", StringComparison.OrdinalIgnoreCase)) { vk = 0x70; }
                    else if (t.Equals("F2", StringComparison.OrdinalIgnoreCase)) { vk = 0x71; }
                    else if (t.Equals("F3", StringComparison.OrdinalIgnoreCase)) { vk = 0x72; }
                    else if (t.Equals("F4", StringComparison.OrdinalIgnoreCase)) { vk = 0x73; }
                    else if (t.Equals("F5", StringComparison.OrdinalIgnoreCase)) { vk = 0x74; }
                    else if (t.Equals("F6", StringComparison.OrdinalIgnoreCase)) { vk = 0x75; }
                    else if (t.Equals("F7", StringComparison.OrdinalIgnoreCase)) { vk = 0x76; }
                    else if (t.Equals("F8", StringComparison.OrdinalIgnoreCase)) { vk = 0x77; }
                    else if (t.Equals("F9", StringComparison.OrdinalIgnoreCase)) { vk = 0x78; }
                    else if (t.Equals("F10", StringComparison.OrdinalIgnoreCase)) { vk = 0x79; }
                    else if (t.Equals("F11", StringComparison.OrdinalIgnoreCase)) { vk = 0x7A; }
                    else if (t.Equals("F12", StringComparison.OrdinalIgnoreCase)) { vk = 0x7B; }
                    else if (t.Equals("Pause", StringComparison.OrdinalIgnoreCase)) { vk = 0x13; }
                    else if (t.Length == 1) { vk = (uint)char.ToUpperInvariant(t[0]); }
                }
                i++;
            }
            else if (a == "--ret" && i + 1 < args.Length)
            {
                g_retExe = args[i + 1];
            }
        }

        if (vk == 0) { vk = (uint)Keys.K; }
        if (g_retExe.Length == 0)
        {
            g_retExe = System.IO.Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                @"RustEndTask\bin\ret.exe");
        }

        bool created = false;
        Mutex mutex = new Mutex(true, "KillForegroundHotkey_SingleInstance", out created);
        if (!created)
        {
            if (selftest) { System.IO.File.WriteAllText(System.IO.Path.Combine(System.IO.Path.GetTempPath(), "killfg_selftest.txt"), "already_running"); }
            return 0;
        }

        Host host = new Host();
        bool ok = RegisterHotKey(host.Handle, HOTKEY_ID, mods, vk);

        if (selftest)
        {
            string path = System.IO.Path.Combine(System.IO.Path.GetTempPath(), "killfg_selftest.txt");
            System.IO.File.WriteAllText(path, ok ? "register_ok" : "register_failed");
            if (ok) { UnregisterHotKey(host.Handle, HOTKEY_ID); }
            host.DestroyHandle();
            return ok ? 0 : 3;
        }

        if (!ok)
        {
            MessageBoxW(IntPtr.Zero, "热键被别的程序占用了，换一个组合再启动（例如 --hotkey Alt+F12）。", "结束前台程序",
                        MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
            return 3;
        }

        Application.Run();
        UnregisterHotKey(host.Handle, HOTKEY_ID);
        return 0;
    }
}