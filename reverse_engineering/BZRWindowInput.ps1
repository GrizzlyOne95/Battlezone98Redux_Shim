# Per-window capture and input for same-PC multiplayer clients.
#
# Targets one client window by process id, so it works while that window is
# unfocused and never touches the desktop's real cursor or keyboard. Used by
# BZRCoopSession.ps1; dot-source it to get the functions.

if (-not ('BZRWin.Native' -as [type])) {
    # Windows PowerShell 5.1 finds everything in System.Drawing; PowerShell 7
    # (.NET Core) splits it across these reference assemblies.
    $bzrWinRefs = if ($PSVersionTable.PSEdition -eq 'Core') {
        Add-Type -AssemblyName System.Drawing.Common
        $drawing = [System.Drawing.Bitmap].Assembly
        @($drawing.Location) + @($drawing.GetReferencedAssemblies() | ForEach-Object { [Reflection.Assembly]::Load($_).Location }) +
            @('System.Threading.Thread', 'System.Runtime.InteropServices', 'System.Collections')
    } else { @('System.Drawing') }
    Add-Type -ReferencedAssemblies $bzrWinRefs -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Text;
namespace BZRWin {
public static class Native {
    [DllImport("user32.dll")] static extern bool SetProcessDPIAware();
    // Window sizes and message coordinates must be physical pixels; the game
    // window is DPI-aware, so this process has to be too.
    static Native() { SetProcessDPIAware(); }
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc cb, IntPtr lp);
    delegate bool EnumProc(IntPtr h, IntPtr lp);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr h, IntPtr hdc, uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }

    public static IntPtr MainWindow(uint pid) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((h, lp) => {
            uint p; GetWindowThreadProcessId(h, out p);
            if (p == pid && IsWindowVisible(h)) {
                var sb = new StringBuilder(256); GetWindowText(h, sb, 256);
                if (sb.Length > 0) { found = h; return false; }
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static string Title(IntPtr h) { var sb = new StringBuilder(256); GetWindowText(h, sb, 256); return sb.ToString(); }

    // PW_RENDERFULLCONTENT (2) captures DirectX swap chains on Windows 8.1+.
    // Returns black or stale frames while the session is disconnected or the
    // window is in the background; for evidence use OPENSHIM_FRAME_CAPTURE
    // (AGENT_TOOLING.md), which reads back the Ogre render window.
    public static void Capture(IntPtr h, string path) {
        RECT r; GetClientRect(h, out r);
        using (var bmp = new Bitmap(Math.Max(1, r.R - r.L), Math.Max(1, r.B - r.T), PixelFormat.Format32bppArgb))
        using (var g = Graphics.FromImage(bmp)) {
            IntPtr hdc = g.GetHdc();
            PrintWindow(h, hdc, 1 | 2);
            g.ReleaseHdc(hdc);
            bmp.Save(path, ImageFormat.Png);
        }
    }

    static IntPtr XY(int x, int y) { return (IntPtr)((y << 16) | (x & 0xFFFF)); }
    // The shell queues a screen change on click but only builds the new screen
    // while the app believes it is active; a background client keeps its old
    // screen until it next gets activation. Tell it so without taking focus.
    public static void Activate(IntPtr h) {
        PostMessage(h, 0x001C, (IntPtr)1, IntPtr.Zero);         // WM_ACTIVATEAPP
        PostMessage(h, 0x0006, (IntPtr)1, IntPtr.Zero);         // WM_ACTIVATE (WA_ACTIVE)
        PostMessage(h, 0x0007, IntPtr.Zero, IntPtr.Zero);       // WM_SETFOCUS
    }
    public static void Click(IntPtr h, int x, int y) {
        Activate(h);
        // The shell's corner buttons only take a press after a hover frame.
        // A background client can run at 8-10 fps (2026-12-06, two-PC runs), so
        // hover and hold each span several frames or the press is never seen.
        // On a PC busy with other games the shell drops to 3 fps (2026-12-24):
        // BZR_CLICK_SLOWDOWN=3 (1 to 10) multiplies both waits.
        int slow;
        if (!int.TryParse(Environment.GetEnvironmentVariable("BZR_CLICK_SLOWDOWN"), out slow)) slow = 1;
        slow = Math.Max(1, Math.Min(10, slow));
        PostMessage(h, 0x0200, IntPtr.Zero, XY(x, y));          // WM_MOUSEMOVE
        System.Threading.Thread.Sleep(400 * slow);
        PostMessage(h, 0x0200, IntPtr.Zero, XY(x, y));
        PostMessage(h, 0x0201, (IntPtr)1, XY(x, y));            // WM_LBUTTONDOWN
        System.Threading.Thread.Sleep(300 * slow);
        PostMessage(h, 0x0202, IntPtr.Zero, XY(x, y));          // WM_LBUTTONUP
    }
    public static void Key(IntPtr h, int vk) {
        KeyHeld(h, vk, 40);
    }
    public static void KeyHeld(IntPtr h, int vk, int holdMs) {
        Activate(h);
        PostMessage(h, 0x0100, (IntPtr)vk, (IntPtr)1);          // WM_KEYDOWN
        System.Threading.Thread.Sleep(holdMs);
        PostMessage(h, 0x0101, (IntPtr)vk, unchecked((IntPtr)(int)0xC0000001)); // WM_KEYUP
    }

    // A mission key without focus. The game takes keys from WM_KEYDOWN, also for
    // Shift, Ctrl and Alt bound in the key map, but other readers ask GetKeyState,
    // which posted messages never change. So modifiers go both ways. Attaching to the game's input queue lets SetKeyboardState set them there,
    // so this works on a locked desktop and never touches the real keyboard.
    // Code that polls GetAsyncKeyState still needs FocusedKey.
    [DllImport("user32.dll", SetLastError = true)] static extern bool GetKeyboardState(byte[] state);
    [DllImport("user32.dll", SetLastError = true)] static extern bool SetKeyboardState(byte[] state);
    static IntPtr KeyParam(int vk, bool up, bool alt) {
        uint p = 1u | (MapVirtualKey((uint)vk, 0) << 16);
        if ((vk >= 0x21 && vk <= 0x28) || vk == 0x2D || vk == 0x2E) p |= 1u << 24;
        if (alt) p |= 1u << 29;
        if (up) p |= 3u << 30;
        return unchecked((IntPtr)(int)p);
    }
    public static string PostedKey(IntPtr h, int vk, int holdMs, bool shift, bool ctrl, bool alt) {
        uint pid, self = GetCurrentThreadId(), target = GetWindowThreadProcessId(h, out pid);
        bool mods = shift || ctrl || alt;
        Activate(h);
        System.Threading.Thread.Sleep(60);
        if (mods && !AttachThreadInput(self, target, true)) return "attach failed err=" + Marshal.GetLastWin32Error();
        var saved = new byte[256];
        try {
            if (mods) {
                if (!GetKeyboardState(saved)) return "GetKeyboardState failed err=" + Marshal.GetLastWin32Error();
                var held = (byte[])saved.Clone();
                if (shift) held[0x10] = held[0xA0] = 0x80;
                if (ctrl) held[0x11] = held[0xA2] = 0x80;
                if (alt) held[0x12] = held[0xA4] = 0x80;
                if (!SetKeyboardState(held)) return "SetKeyboardState failed err=" + Marshal.GetLastWin32Error();
                if (shift) PostMessage(h, 0x0100, (IntPtr)0x10, KeyParam(0x10, false, false));
                if (ctrl) PostMessage(h, 0x0100, (IntPtr)0x11, KeyParam(0x11, false, false));
                if (alt) PostMessage(h, 0x0104, (IntPtr)0x12, KeyParam(0x12, false, true));
                System.Threading.Thread.Sleep(250);                  // let a frame see the modifier first
            }
            PostMessage(h, alt ? 0x0104u : 0x0100u, (IntPtr)vk, KeyParam(vk, false, alt));
            System.Threading.Thread.Sleep(holdMs);
            PostMessage(h, alt ? 0x0105u : 0x0101u, (IntPtr)vk, KeyParam(vk, true, alt));
            if (alt) PostMessage(h, 0x0101, (IntPtr)0x12, KeyParam(0x12, true, false));
            if (ctrl) PostMessage(h, 0x0101, (IntPtr)0x11, KeyParam(0x11, true, false));
            if (shift) PostMessage(h, 0x0101, (IntPtr)0x10, KeyParam(0x10, true, false));
            System.Threading.Thread.Sleep(60);
        } finally {
            if (mods) { SetKeyboardState(saved); AttachThreadInput(self, target, false); }
        }
        return "ok";
    }
    public static void Char(IntPtr h, char c) { PostMessage(h, 0x0102, (IntPtr)c, (IntPtr)1); }

    // Real keyboard input for keys the game polls (GetAsyncKeyState, OIS /
    // DirectInput) rather than reads from window messages. SendInput has no
    // target window, so the client is brought to the foreground first and
    // nothing is sent unless that worked. The key is sent as a scan code
    // (DirectInput ignores VK-only injection) and held across several frames.
    // The previous foreground window gets focus back afterwards.
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] static extern bool BringWindowToTop(IntPtr h);
    [DllImport("user32.dll")] static extern bool AttachThreadInput(uint a, uint b, bool attach);
    [DllImport("kernel32.dll")] static extern uint GetCurrentThreadId();
    [DllImport("user32.dll")] static extern uint MapVirtualKey(uint code, uint mapType);
    [DllImport("user32.dll", SetLastError = true)] static extern uint SendInput(uint n, INPUT[] p, int cb);
    [StructLayout(LayoutKind.Sequential)] struct INPUT { public uint type; public InputUnion U; }
    // MOUSEINPUT is the largest member; SendInput rejects a short cbSize.
    [StructLayout(LayoutKind.Explicit)] struct InputUnion {
        [FieldOffset(0)] public MOUSEINPUT mi;
        [FieldOffset(0)] public KEYBDINPUT ki;
    }
    [StructLayout(LayoutKind.Sequential)] struct MOUSEINPUT { public int dx, dy; public uint mouseData, dwFlags, time; public IntPtr extra; }
    [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr extra; }

    static bool Foreground(IntPtr h) {
        if (GetForegroundWindow() == h) return true;
        uint pid;
        uint fg = GetWindowThreadProcessId(GetForegroundWindow(), out pid), me = GetCurrentThreadId();
        bool attached = fg != 0 && fg != me && AttachThreadInput(me, fg, true);
        BringWindowToTop(h);
        SetForegroundWindow(h);
        if (attached) AttachThreadInput(me, fg, false);
        return GetForegroundWindow() == h;
    }
    // withVk: also fill wVk and drop KEYEVENTF_SCANCODE, so Windows posts the
    // virtual key as given instead of deriving it from the scan code.
    static bool SendScan(int vk, bool up, bool withVk) {
        var i = new INPUT[1];
        i[0].type = 1;
        i[0].U.ki.wScan = (ushort)MapVirtualKey((uint)vk, 0);
        if (withVk) i[0].U.ki.wVk = (ushort)vk;
        uint flags = withVk ? 0u : 0x0008u;                      // KEYEVENTF_SCANCODE
        if ((vk >= 0x21 && vk <= 0x28) || vk == 0x2D || vk == 0x2E) flags |= 0x0001; // arrows/nav: EXTENDEDKEY
        if (up) flags |= 0x0002;                                 // KEYEVENTF_KEYUP
        i[0].U.ki.dwFlags = flags;
        return SendInput(1, i, Marshal.SizeOf(typeof(INPUT))) == 1;
    }
    public static string FocusedKey(IntPtr h, int vk, int holdMs, bool withVk) {
        return FocusedKeyMods(h, vk, holdMs, withVk, false, false, false);
    }
    // Modifiers go through SendInput too, so code that polls GetAsyncKeyState
    // (quick save Ctrl+Home, quick load Ctrl+End) sees them held (#1672).
    public static string FocusedKeyMods(IntPtr h, int vk, int holdMs, bool withVk, bool shift, bool ctrl, bool alt) {
        IntPtr before = GetForegroundWindow();
        bool ok = false;
        for (int attempt = 0; attempt < 5 && !ok; attempt++) {
            ok = Foreground(h);
            if (!ok) System.Threading.Thread.Sleep(100);
        }
        if (!ok) return "not foreground";
        System.Threading.Thread.Sleep(60);                       // let the game see the activation
        bool modsOk = true;
        if (shift) modsOk &= SendScan(0x10, false, true);
        if (ctrl) modsOk &= SendScan(0x11, false, true);
        if (alt) modsOk &= SendScan(0x12, false, true);
        if (shift || ctrl || alt) System.Threading.Thread.Sleep(60);
        bool down = SendScan(vk, false, withVk);
        System.Threading.Thread.Sleep(holdMs);
        bool upOk = SendScan(vk, true, withVk);
        if (alt) modsOk &= SendScan(0x12, true, true);
        if (ctrl) modsOk &= SendScan(0x11, true, true);
        if (shift) modsOk &= SendScan(0x10, true, true);
        System.Threading.Thread.Sleep(60);
        if (before != IntPtr.Zero && before != h) Foreground(before);
        return down && upOk && modsOk ? "ok" : "SendInput failed err=" + Marshal.GetLastWin32Error();
    }
}
}
'@
}

function Get-BZRClientWindow([int]$ProcessId) {
    $h = [BZRWin.Native]::MainWindow([uint32]$ProcessId)
    if ($h -eq [IntPtr]::Zero) { throw "No visible window for pid $ProcessId" }
    $h
}
function Save-BZRClientCapture([int]$ProcessId, [string]$Path) {
    [BZRWin.Native]::Capture((Get-BZRClientWindow $ProcessId), $Path)
}
function Send-BZRClientClick([int]$ProcessId, [int]$X, [int]$Y) {
    [BZRWin.Native]::Click((Get-BZRClientWindow $ProcessId), $X, $Y)
}
function Send-BZRClientKey([int]$ProcessId, [int]$VirtualKey, [int]$HoldMs = 40) {
    [BZRWin.Native]::KeyHeld((Get-BZRClientWindow $ProcessId), $VirtualKey, $HoldMs)
}
function Send-BZRMissionKey([int]$ProcessId, [int]$VirtualKey, [int]$HoldMs = 150, [switch]$Shift, [switch]$Ctrl, [switch]$Alt, [switch]$Focused) {
    # In-mission key press with no focus change; see PostedKey. Posted
    # modifiers reach GetKeyState only, so a chord the game polls with
    # GetAsyncKeyState (Ctrl+Home quick save, Ctrl+End quick load) needs
    # -Focused, which takes the foreground and uses SendInput with the VK
    # filled in (scan-only Home was not seen as the chord key in a live test).
    # Posted Ctrl+Home also worked live on 2026-12-20, so -Focused is a best-effort fallback
    # (it lost focus to another game window 1 time in 2).
    if ($Focused) {
        $r = [BZRWin.Native]::FocusedKeyMods((Get-BZRClientWindow $ProcessId), $VirtualKey, $HoldMs, $true, [bool]$Shift, [bool]$Ctrl, [bool]$Alt)
        if ($r -ne 'ok') { throw "focused mission key 0x$('{0:X2}' -f $VirtualKey) to pid ${ProcessId}: $r" }
        return
    }
    $r = [BZRWin.Native]::PostedKey((Get-BZRClientWindow $ProcessId), $VirtualKey, $HoldMs, [bool]$Shift, [bool]$Ctrl, [bool]$Alt)
    if ($r -ne 'ok') { throw "mission key 0x$('{0:X2}' -f $VirtualKey) to pid ${ProcessId}: $r" }
}
function Send-BZRClientKeyFocused([int]$ProcessId, [int]$VirtualKey, [int]$HoldMs = 150, [switch]$WithVk) {
    # Takes the desktop foreground for the press; see FocusedKey.
    $r = [BZRWin.Native]::FocusedKey((Get-BZRClientWindow $ProcessId), $VirtualKey, $HoldMs, [bool]$WithVk)
    if ($r -ne 'ok') { throw "focused key 0x$('{0:X2}' -f $VirtualKey) to pid ${ProcessId}: $r" }
}
function Send-BZRClientText([int]$ProcessId, [string]$Text) {
    # No Activate here: WM_SETFOCUS clears the focused text field the
    # preceding click selected.
    $h = Get-BZRClientWindow $ProcessId
    foreach ($c in $Text.ToCharArray()) { [BZRWin.Native]::Char($h, $c) }
}
