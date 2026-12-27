using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Windows.Forms;
using System.Linq;
using System.Runtime.InteropServices;

// Composite the entire control strip over the DirectComposition video HWND.
// WinForms' transparent BackColor would only copy the black parent panel.
sealed class PlayerStrip : Panel
{
    const int WS_EX_LAYERED = 0x80000;
    const uint LWA_ALPHA = 2;
    [DllImport("user32.dll")]
    static extern bool SetLayeredWindowAttributes(IntPtr window, uint key, byte alpha, uint flags);
    protected override CreateParams CreateParams
    {
        get {
            var p = base.CreateParams;
            p.ExStyle |= WS_EX_LAYERED;
            return p;
        }
    }
    protected override void OnHandleCreated(EventArgs e)
    {
        base.OnHandleCreated(e);
        SetLayeredWindowAttributes(Handle, 0, 210, LWA_ALPHA);
    }
}

sealed class PlayerButton : Button
{
    internal bool primary, active;
    public PlayerButton()
    {
        FlatStyle = FlatStyle.Flat;
        FlatAppearance.BorderSize = 0;
        Cursor = Cursors.Hand;
        DoubleBuffered = true;
    }
    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        g.Clear(Parent.BackColor);
        bool hover = ClientRectangle.Contains(PointToClient(Cursor.Position)) || (Focused && ShowFocusCues);
        var mint = Color.FromArgb(155,242,208);
        if (hover || primary || active)
        {
            using (var fill = new SolidBrush(primary ? (hover ? Color.White : mint) :
                hover ? Color.FromArgb(54,56,73) : Color.FromArgb(31,57,55)))
                g.FillEllipse(fill, 1,1,Width-2,Height-2);
        }
        TextRenderer.DrawText(g, Text, Font, ClientRectangle,
            !Enabled ? Color.Gray : primary ? Parent.BackColor : active ? mint : Color.White,
            TextFormatFlags.HorizontalCenter | TextFormatFlags.VerticalCenter | TextFormatFlags.NoPadding);
    }
}

sealed class PlayerSlider : Control
{
    internal int Radius { get; set; } = 7;
    double value;
    internal bool Dragging { get; private set; }
    internal event Action<double> Changed;
    internal double Value {
        get { return value; }
        set { this.value = Math.Max(0,Math.Min(1,value)); Invalidate(); }
    }
    internal PlayerSlider(string name)
    {
        AccessibleName = name; AccessibleRole = AccessibleRole.Slider;
        Cursor = Cursors.Hand; DoubleBuffered = true;
    }
    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics;
        g.SmoothingMode = SmoothingMode.AntiAlias;
        int y = Height / 2, x = Radius + (int)((Width-2*Radius)*Value);
        bool hover = Dragging || ClientRectangle.Contains(PointToClient(Cursor.Position));
        using (var pen = new Pen(Color.FromArgb(64,66,83),Radius * (hover ? 6f : 4f) / 7f))
        {
            pen.StartCap = pen.EndCap = LineCap.Round;
            g.DrawLine(pen,Radius,y,Width-Radius,y);
            if (!Enabled) return;
            pen.Color = Color.FromArgb(155,242,208);
            if (x > Radius) g.DrawLine(pen,Radius,y,x,y);
            int r = hover ? Radius : Radius * 5 / 7;
            g.FillEllipse(Brushes.White,x-r,y-r,r*2,r*2);
        }
    }
    protected override void OnMouseDown(MouseEventArgs e)
    {
        if (e.Button != MouseButtons.Left) return;
        Capture = Dragging = true;
        OnMouseMove(e);
    }
    protected override void OnMouseMove(MouseEventArgs e)
    {
        if (Dragging) Value = (e.X - (double)Radius) / Math.Max(1, Width - 2*Radius);
        base.OnMouseMove(e);
        Invalidate();
    }
    protected override void OnMouseUp(MouseEventArgs e)
    {
        if (!Dragging || e.Button != MouseButtons.Left) return;
        Dragging = Capture = false;
        Changed?.Invoke(value);
    }
    protected override void OnMouseCaptureChanged(EventArgs e)
    {
        if (!Capture) Dragging = false;
        base.OnMouseCaptureChanged(e);
    }
    protected override void OnMouseLeave(EventArgs e) { Invalidate(); base.OnMouseLeave(e); }
}

sealed class CinemaColors : ProfessionalColorTable
{
    static readonly Color panel = Color.FromArgb(27,28,39), hover = Color.FromArgb(51,55,70);
    public override Color ToolStripDropDownBackground => panel;
    public override Color ImageMarginGradientBegin => panel;
    public override Color ImageMarginGradientMiddle => panel;
    public override Color ImageMarginGradientEnd => panel;
    public override Color MenuBorder => hover;
    public override Color MenuItemSelected => hover;
    public override Color MenuItemBorder => hover;
    public override Color CheckBackground => hover;
    public override Color CheckSelectedBackground => hover;
}
sealed class CinemaMenu : ToolStripProfessionalRenderer
{
    public CinemaMenu() : base(new CinemaColors()) { RoundedEdges = false; }
    protected override void OnRenderItemText(ToolStripItemTextRenderEventArgs e)
    {
        e.TextColor = !e.Item.Enabled ? Color.Silver :
            (e.Item as ToolStripMenuItem)?.Checked == true ? Color.Aquamarine : Color.White;
        base.OnRenderItemText(e);
    }
    protected override void OnRenderArrow(ToolStripArrowRenderEventArgs e)
    {
        e.ArrowColor = Color.White; base.OnRenderArrow(e);
    }
}

sealed partial class Prisma
{
    readonly PlayerStrip bar = new PlayerStrip { BackColor = Color.FromArgb(10,11,18) };
    readonly Label info = new Label { AutoEllipsis = true, ForeColor = Color.FromArgb(181,184,205) };
    readonly Label heading = new Label { AutoEllipsis = true, UseMnemonic = false };
    readonly Label finish = new Label { TextAlign = ContentAlignment.MiddleRight, ForeColor = Color.FromArgb(155,242,208) };
    readonly Label elapsed = new Label { TextAlign = ContentAlignment.MiddleLeft };
    readonly Label total = new Label { TextAlign = ContentAlignment.MiddleRight };
    readonly PlayerSlider seek = new PlayerSlider("Posição"), volume = new PlayerSlider("Volume") { Value = 1 };
    readonly ToolTip tips = new ToolTip { InitialDelay = 350 };
    PlayerButton back, pause, rewind, forward, speaker, audio, subs, speed, options, expand;
    int audible = 100;
    double rate = 1;
    PlayerButton ButtonFor(string icon, string label, Action click, bool primary = false)
    {
        var button = new PlayerButton { Text = icon, AccessibleName = label, primary = primary };
        tips.SetToolTip(button,label);
        button.Click += (s,e) => click();
        bar.Controls.Add(button);
        return button;
    }
    void InitControls()
    {
        cinema.Controls.AddRange(new Control[]{ bar, caption, screen });
        bar.Controls.AddRange(new Control[]{ heading, info, finish, seek, volume, elapsed, total });
        menu.Renderer = new CinemaMenu();
        menu.Closed += (s,e) => Reveal();
        back = ButtonFor("\uE72B", "Voltar às fontes", () => CloseVideo(null));
        pause = ButtonFor("\uE769", "Pausar ou retomar (Espaço)", Toggle, true);
        rewind = ButtonFor("\uE72A", "Voltar 10 segundos (←)", () => Jump(-10));
        forward = ButtonFor("\uE72B", "Avançar 10 segundos (→)", () => Jump(10));
        rewind.Text = "−10"; forward.Text = "+10";
        speaker = ButtonFor("\uE767", "Ativar ou silenciar (M)", Mute);
        audio = ButtonFor("\uE8D6", "Faixas de áudio (A)", AudioMenu);
        subs = ButtonFor("\uE7F0", "Legendas (C)", SubtitleMenu);
        speed = ButtonFor("1×", "Velocidade", SpeedMenu);
        options = ButtonFor("\uE712", "Mais", ShowMenu);
        expand = ButtonFor("\uE740", "Tela cheia (F11)", Fullscreen);
        seek.Changed += v => { if (opened) engine?.Send(2,current.data.duration * v); };
        seek.MouseMove += (s,e) => {
            if (seek.Dragging) elapsed.Text = TimeText(seek.Value * current.data.duration);
        };
        volume.Changed += v => SetVolume((int)Math.Round(v*100));
        cinema.Resize += (s,e) => PlaceControls();
        caption.SizeChanged += (s,e) => PlaceCaption();
        bar.VisibleChanged += (s,e) => PlaceCaption();
        WatchActivity(cinema);
        idleTimer.Tick += (s,e) => HideIfIdle();
        Activated += (s,e) => { if (cinema.Visible) Reveal(); };
        Disposed += (s,e) => {
            idleTimer.Dispose();
            captionFont?.Dispose();
            foreach (var font in playerFonts) font.Dispose();
            if (blankPointer != null) {
                var handle = blankPointer.Handle;
                blankPointer.Dispose();
                DestroyCursor(handle);
            }
        };
    }
    Font[] playerFonts = new Font[0];
    int playerFontDpi;
    Font captionFont;
    void UpdateCaptionFont()
    {
        var style = caption.Appearance.bold ? FontStyle.Bold : FontStyle.Regular;
        float pixels = Math.Max(14, Math.Min(28, caption.Appearance.size)) * uiDpi / 72f;
        // WinForms can keep the original Font when assigned an equal instance.
        if (captionFont != null && captionFont.Size == pixels && captionFont.Style == style) return;
        var old = captionFont;
        captionFont = new Font("Segoe UI", pixels, style, GraphicsUnit.Pixel);
        caption.Font = captionFont;
        old?.Dispose();
    }
    void UpdatePlayerScale()
    {
        // Changing window bounds can trigger a nested DPI notification.
        // Reassigning equal fonts would leave controls holding disposed objects.
        if (playerFontDpi == uiDpi) return;
        playerFontDpi = uiDpi;
        // Rebuild from point sizes, never from the rounded size of the previous screen.
        Font MakeFont(int points, FontStyle style = FontStyle.Regular, string family = "Segoe UI")
            => new Font(family, points * uiDpi / 72f, style, GraphicsUnit.Pixel);
        var old = playerFonts;
        var icons = MakeFont(14, FontStyle.Regular, "Segoe MDL2 Assets");
        Font = menu.Font = MakeFont(10);
        heading.Font = MakeFont(13, FontStyle.Bold);
        UpdateCaptionFont();
        pause.Font = MakeFont(16, FontStyle.Regular, "Segoe MDL2 Assets");
        speed.Font = MakeFont(9, FontStyle.Bold);
        rewind.Font = forward.Font = MakeFont(11, FontStyle.Bold);
        foreach (var button in new[]{back,speaker,audio,subs,options,expand}) button.Font = icons;
        playerFonts = new[]{Font,heading.Font,pause.Font,speed.Font,rewind.Font,icons};
        foreach (var font in old) font.Dispose();
        seek.Radius = volume.Radius = Px(7);
        caption.Padding = new Padding(Px(9),Px(3),Px(9),Px(4));
    }
    void PlaceControls()
    {
        int w = cinema.ClientSize.Width, h = cinema.ClientSize.Height;
        if (uiDpi == 0 || w < Px(300) || h < Px(160)) return;
        int width = (int)Math.Round(w * 96.0 / uiDpi);
        bool narrow = width < 630;
        int height = Px(narrow ? 196 : 148);
        bar.SetBounds(0,h-height,w,height);
        void Place(Control c, int x, int y, int cw, int ch)
            => c.SetBounds(Px(x),Px(y),Px(cw),Px(ch));
        Place(back,16,8,42,42);
        Place(heading,68,7,width-298,25);
        Place(info,69,32,width-298,22);
        Place(finish,width-225,12,199,32);
        Place(elapsed,24,54,65,28);
        Place(total,width-89,54,65,28);
        Place(seek,90,54,width-180,28);
        Place(speaker,14,90,42,42);
        int center = narrow ? Math.Max(width/2, width-110) : Math.Min(width/2, width-354);
        Place(volume,58,98,Math.Min(120,center-146),26);
        Place(pause,center-26,85,52,52);
        Place(rewind,center-84,89,44,44);
        Place(forward,center+40,89,44,44);
        var right = new[]{expand,options,subs,audio,speed};
        for (int i=0;i<right.Length;i++)
            Place(right[i],narrow ? width/2+76-i*50 : width-62-i*50,narrow ? 141 : 87,48,48);
        caption.Limit = new Size((int)(w*.90),Math.Max(Px(60),h/3));
        PlaceCaption();
    }
    void PlaceCaption()
    {
        caption.Location = new Point((cinema.ClientSize.Width-caption.Width)/2,
            cinema.ClientSize.Height - (bar.Visible ? bar.Height : 0) - caption.Height - Px(22));
    }
    readonly Timer idleTimer = new Timer { Interval = 3000 };
    Point lastPointer;
    // An invisible cursor inherited only by the video controls. Moving to the
    // title bar, another window or the catalog always gives the normal cursor.
    [DllImport("user32.dll")]
    static extern IntPtr CreateCursor(IntPtr instance, int x, int y, int width, int height, byte[] andMask, byte[] xorMask);
    [DllImport("user32.dll")]
    static extern bool DestroyCursor(IntPtr handle);
    Cursor blankPointer;
    void WatchActivity(Control control)
    {
        control.MouseMove += (s,e) => {
            // Hiding a child window can generate a move at the same screen coordinates.
            if (Cursor.Position != lastPointer) Reveal();
        };
        control.MouseDown += (s,e) => Reveal();
        control.MouseUp += (s,e) => Reveal();
        control.MouseWheel += (s,e) => Reveal();
        foreach (Control child in control.Controls) WatchActivity(child);
    }
    void RestorePointer()
    {
        cinema.Cursor = null;
    }
    void HideIfIdle()
    {
        if (menu.Visible || seek.Dragging || volume.Dragging || Control.MouseButtons != MouseButtons.None) return;
        idleTimer.Stop();
        if (!cinema.Visible) return;
        bar.Hide();
        if (blankPointer == null) {
            var handle = CreateCursor(IntPtr.Zero, 0, 0, 32, 32,
                Enumerable.Repeat((byte)255,128).ToArray(), new byte[128]);
            if (handle != IntPtr.Zero) blankPointer = new Cursor(handle);
        }
        cinema.Cursor = blankPointer;
    }
    void Reveal()
    {
        RestorePointer();
        lastPointer = Cursor.Position;
        idleTimer.Stop();
        bar.Show();
        if (cinema.Visible) idleTimer.Start();
    }
    void Mute() { SetVolume(activeVolume > 0 ? 0 : audible); }
    void SetVolume(int percent)
    {
        activeVolume = Math.Max(0,Math.Min(100,percent));
        if (activeVolume > 0) audible = activeVolume;
        speaker.Text = activeVolume == 0 ? "\uE74F" : "\uE767";
        volume.Value = activeVolume / 100.0;
        engine?.Send(3,volume.Value);
        Reveal();
    }
    static string TimeText(double t) => TimeSpan.FromSeconds(t).ToString(t >= 3600 ? @"hh\:mm\:ss" : @"mm\:ss");
    void AudioMenu()
    {
        menu.Items.Clear();
        if (current.sound != "") {
            menu.Items.Add(current.sound).Enabled = false;
            if (current.endpoint != "") menu.Items.Add(current.endpoint).Enabled = false;
            if (current.pcmReason != "") menu.Items.Add(current.pcmReason).Enabled = false;
            if (current.route.Contains("faixa alternativa") || current.sound == "Faixa selecionada indisponível")
                menu.Items.Add(current.route).Enabled = false;
            if (current.fallback.Contains("modo compartilhado")) menu.Items.Add(current.fallback).Enabled = false;
            menu.Items.Add(new ToolStripSeparator());
        }
        foreach (var t in current.tracks.Where(t => t.type == 2))
        {
            var item = new ToolStripMenuItem(t.text) { Checked = t.selected };
            item.Click += (s,e) => engine?.Send(5,t.index);
            menu.Items.Add(item);
        }
        if (!current.tracks.Any(t => t.type == 2)) menu.Items.Add("Sem faixas de áudio").Enabled = false;
        Popup(audio);
    }
    void SpeedMenu()
    {
        menu.Items.Clear();
        foreach (double r in new double[]{.5,.75,1,1.25,1.5,2})
        {
            var item = new ToolStripMenuItem(r+"×") { Checked = r == rate };
            item.Click += (s,e) => { if (opened) { rate = r; speed.Text = r+"×"; engine?.Send(4,r); } };
            menu.Items.Add(item);
        }
        Popup(speed);
    }
    void Popup(Control button)
    {
        Reveal();
        menu.Show(button, new Point(button.Width,0), ToolStripDropDownDirection.AboveLeft);
    }
}
