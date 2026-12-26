using System;
using System.Linq;
using System.Runtime.InteropServices;
using System.Windows.Forms;

sealed partial class Prisma
{
    [StructLayout(LayoutKind.Sequential)]
    struct PadState
    {
        public uint packet;
        public ushort buttons;
        public byte lt, rt;
        public short x, y, rx, ry;
    }
    [DllImport("xinput1_4.dll")]
    static extern uint XInputGetState(uint slot, out PadState state);
    [DllImport("user32.dll")]
    static extern IntPtr GetForegroundWindow();

    readonly Timer padTimer = new Timer { Interval = 32 };
    readonly int[] lastButtons = new int[4], repeatAt = new int[4], probeAt = new int[4];
    void InitPad()
    {
        padTimer.Tick += PollPads;
        FormClosed += (s,e) => padTimer.Dispose();
        padTimer.Start();
    }

    void PollPads(object sender, EventArgs args)
    {
        if (GetForegroundWindow() != Handle || !Enabled || WindowState == FormWindowState.Minimized) return;
        int now = Environment.TickCount;
        for (uint i = 0; i < 4; i++)
        {
            if (probeAt[i] != 0 && unchecked(now - probeAt[i]) < 0) continue;
            PadState state;
            if (XInputGetState(i, out state) != 0)
            {
                lastButtons[i] = 0;
                probeAt[i] = unchecked(now + 1200);
                continue;
            }
            probeAt[i] = 0;
            int held = state.buttons;
            if ((held & 15) == 0)
            {
                int x = state.x, y = state.y;
                if (Math.Max(Math.Abs(x),Math.Abs(y)) > 16000)
                    held |= Math.Abs(x) > Math.Abs(y) ? (x < 0 ? 4 : 8) : (y > 0 ? 1 : 2);
            }
            int press = held & ~lastButtons[i];
            if ((held & 15) != (lastButtons[i] & 15)) repeatAt[i] = unchecked(now + 400);
            else if ((held & 15) != 0 && unchecked(now - repeatAt[i]) >= 0)
            {
                press |= held & 15;
                repeatAt[i] = unchecked(now + 145);
            }
            lastButtons[i] = held;
            string key = (press & 4096) != 0 ? "a" : (press & 8192) != 0 ? "b" :
                (press & 16384) != 0 ? "x" : (press & 32768) != 0 ? "y" :
                (press & 16) != 0 ? "menu" : (press & 32) != 0 ? "view" :
                (press & 256) != 0 ? "lb" : (press & 512) != 0 ? "rb" :
                (press & 1) != 0 ? "up" : (press & 2) != 0 ? "down" :
                (press & 4) != 0 ? "left" : (press & 8) != 0 ? "right" : null;
            if (key != null) { PadCommand(key); return; }
        }
    }

    void PadCommand(string key)
    {
        if (menu.Visible) { NavigateMenu(key); return; }
        if (key == "view") { Fullscreen(); return; }
        if (!cinema.Visible)
        {
            web.CoreWebView2?.PostWebMessageAsJson(json.Serialize(new { pad = key }));
            return;
        }
        Reveal();
        switch (key)
        {
            case "a": Toggle(); break;
            case "b": CloseVideo(null); break;
            case "x": SubtitleMenu(); break;
            case "y": AudioMenu(); break;
            case "menu": ShowMenu(); break;
            case "up": SetVolume(activeVolume+5); break;
            case "down": SetVolume(activeVolume-5); break;
            case "left": Jump(-10); break;
            case "right": Jump(10); break;
            case "lb": Jump(-60); break;
            case "rb": Jump(60); break;
        }
    }

    void NavigateMenu(string key)
    {
        ToolStripDropDown level = menu;
        while (true)
        {
            var open = level.Items.OfType<ToolStripDropDownItem>()
                .FirstOrDefault(item => item.HasDropDownItems && item.DropDown.Visible);
            if (open == null) break;
            level = open.DropDown;
        }
        if (key == "b" || key == "left") { level.Close(); return; }
        var choices = level.Items.Cast<ToolStripItem>()
            .Where(item => item.Enabled && item.Available && item.CanSelect).ToArray();
        if (choices.Length == 0) return;
        int index = Array.FindIndex(choices, item => item.Selected);
        if (key == "up" || key == "down" || index < 0)
        {
            int next = key == "up" ? (index <= 0 ? choices.Length-1 : index-1) : (index+1)%choices.Length;
            choices[next].Select();
            return;
        }
        var branch = choices[index] as ToolStripDropDownItem;
        if (key != "a" && key != "right") return;
        if (branch != null && branch.HasDropDownItems)
        {
            branch.ShowDropDown();
            branch.DropDownItems.Cast<ToolStripItem>().FirstOrDefault(t => t.Enabled && t.CanSelect)?.Select();
        }
        else if (key == "a")
        {
            menu.Close();
            choices[index].PerformClick();
        }
    }
}

