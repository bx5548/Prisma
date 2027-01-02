using System;
using System.IO;
using System.Drawing;
using System.Windows.Forms;
using System.Runtime.InteropServices;
using System.Web.Script.Serialization;
using Microsoft.Win32;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.WinForms;
using System.Linq;
sealed partial class Prisma : Form
{
    [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr context);
    [DllImport("user32.dll")] static extern int GetDpiForWindow(IntPtr hwnd);
    [DllImport("kernel32.dll")] static extern uint SetThreadExecutionState(uint flags);
    [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr hwnd, int attribute, ref int value, int size);

    void ApplyTitleBarTheme()
    {
        const int DWMWA_USE_IMMERSIVE_DARK_MODE = 20;
        const string personalize = @"HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize";
        int dark = 0;
        try
        {
            if (!SystemInformation.HighContrast && Registry.GetValue(personalize, "AppsUseLightTheme", 1) is int light && light == 0)
                dark = 1;
        }
        catch (Exception ex) when (ex is UnauthorizedAccessException || ex is System.Security.SecurityException || ex is IOException)
        {
            // Leave Windows in charge of the frame if the preference cannot be read.
            return;
        }
        DwmSetWindowAttribute(Handle, DWMWA_USE_IMMERSIVE_DARK_MODE, ref dark, sizeof(int));
    }

    protected override void OnHandleCreated(EventArgs e)
    {
        base.OnHandleCreated(e);
        ApplyTitleBarTheme();
    }

    protected override void WndProc(ref Message m)
    {
        const int WM_SETTINGCHANGE = 0x001A, WM_THEMECHANGED = 0x031A, WM_DPICHANGED = 0x02E0;
        if (m.Msg == WM_DPICHANGED && uiDpi > 0)
        {
            var rect = m.LParam;
            var suggested = Rectangle.FromLTRB(Marshal.ReadInt32(rect), Marshal.ReadInt32(rect, 4),
                Marshal.ReadInt32(rect, 8), Marshal.ReadInt32(rect, 12));
            ApplyDpi((int)(m.WParam.ToInt64() & 0xffff), Screen.FromRectangle(suggested), suggested);
            m.Result = IntPtr.Zero;
            return;
        }
        base.WndProc(ref m);
        if ((m.Msg == WM_SETTINGCHANGE || m.Msg == WM_THEMECHANGED) && IsHandleCreated)
            ApplyTitleBarTheme();
    }

    int uiDpi;
    int Px(int logical) => (int)Math.Round(logical * uiDpi / 96.0);
    static Rectangle CenterIn(Rectangle area, int width, int height)
    {
        width = Math.Min(width, area.Width);
        height = Math.Min(height, area.Height);
        return new Rectangle(area.X + (area.Width - width) / 2, area.Y + (area.Height - height) / 2, width, height);
    }
    void ApplyDpi(int dpi, Screen monitor, Rectangle? suggested)
    {
        int oldDpi = uiDpi;
        uiDpi = dpi > 0 ? dpi : 96;
        var area = monitor.WorkingArea;
        SuspendLayout();
        try
        {
            MinimumSize = new Size(Math.Min(Px(900), area.Width), Math.Min(Px(480), area.Height));
            if (full)
            {
                Bounds = monitor.Bounds;
            }
            else if (WindowState == FormWindowState.Normal)
            {
                var next = suggested ?? CenterIn(area, Px(1280), Px(800));
                Bounds = next.Width > area.Width || next.Height > area.Height
                    ? CenterIn(area, next.Width, next.Height) : next;
            }
            // WebView2 already tracks the monitor scale. Only native controls need manual scaling.
            if (oldDpi != uiDpi) UpdatePlayerScale();
        }
        finally { ResumeLayout(true); }
        PlaceControls();
    }
    protected override void OnLoad(EventArgs e)
    {
        if (WindowState == FormWindowState.Minimized) WindowState = FormWindowState.Normal;
        ApplyDpi(GetDpiForWindow(Handle), Screen.FromControl(this), null);
        base.OnLoad(e);
    }

    Session engine;
    Session.Frame current = new Session.Frame();
    bool announcedDV, announcedHDR;
    string activeUrl;
    int activeVolume;
    string audioLanguage, audioCodec, savedAudio;
    int audioMode;
    string audioDeviceId = "";
    Panel outputPanel;
    readonly WebView2 web = new WebView2 { Dock = DockStyle.Fill };
    readonly Panel cinema = new Panel { Dock = DockStyle.Fill, Visible = false, BackColor = Color.Black };
    readonly Panel screen = new Panel { Dock = DockStyle.Fill, BackColor = Color.Black };
    readonly Timer timer = new Timer { Interval = 500 };
    readonly JavaScriptSerializer json = new JavaScriptSerializer();
    readonly ContextMenuStrip menu = new ContextMenuStrip();
    bool fav;
    void ShowMenu()
    {
        menu.Items.Clear();
        if (opened)
        {
            if (current.data.duration > 0 && current.chapters.Length > 0)
            {
                var chapters = new ToolStripMenuItem("Capítulos");
                var active = current.chapters.LastOrDefault(c => c.start <= current.data.position);
                foreach (var chapter in current.chapters)
                {
                    var item = new ToolStripMenuItem(TimeText(chapter.start) + "   " + chapter.title.Replace("&", "&&"))
                        { Checked = chapter == active };
                    item.Click += (s, e) => engine?.Send(2, chapter.start);
                    chapters.DropDownItems.Add(item);
                }
                menu.Items.Add(chapters);
            }
            menu.Items.Add("Diagnóstico", null, (s, e) => MessageBox.Show(Diagnostic(), "Prisma · reprodução"));
            menu.Items.Add("Copiar diagnóstico", null, (s, e) => Clipboard.SetText(Diagnostic()));
            var videos = new ToolStripMenuItem("Faixa de vídeo");
            foreach (var track in current.tracks.Where(t => t.type == 1))
            {
                var choice = new ToolStripMenuItem(track.text) { Checked = track.selected };
                choice.Click += (s, e) => engine?.Send(5, track.index);
                videos.DropDownItems.Add(choice);
            }
            if (videos.DropDownItems.Count > 0) menu.Items.Add(videos);
            var outputs = new ToolStripMenuItem("Saída de áudio");
            for (int i = 0; i < current.outputs.Length; i++)
            {
                int index = i;
                var item = new ToolStripMenuItem(current.outputs[i]) { Checked = i == current.chosenOutput };
                string id = current.outputIds[i];
                item.Click += (s, e) => { audioDeviceId = id; engine?.Send(6, index); };
                outputs.DropDownItems.Add(item);
            }
            if (outputs.DropDownItems.Count > 0) menu.Items.Add(outputs);
            var modes = new ToolStripMenuItem("Modo de áudio");
            string[] names = { "Automático (HDMI, espacial ou PCM)", "PCM estéreo (libmpv)", "Preferir passthrough HDMI", "Áudio espacial do Windows", "PCM multicanal (libmpv)", "Fones · Dolby Atmos (Windows)" };
            int selected = current.headphones ? 5 : current.pcmOnly ? 1 : current.preferHDMI ? 2 : current.spatial ? 3 : current.multichannelPCM ? 4 : 0;
            for (int i = 0; i < names.Length; ++i)
            {
                int mode = i;
                var item = new ToolStripMenuItem(names[i]) { Checked = selected == i };
                item.Click += (s, e) => { audioMode = mode; engine?.Send(7, mode); };
                modes.DropDownItems.Add(item);
            }
            menu.Items.Add(modes);
            menu.Items.Add("Restaurar volume zerado do Prisma no mixer (25%)", null, (s, e) => engine?.Send(9));
            menu.Items.Add("Reabrir em modo automático", null, (s, e) => StartSession(current.data.position, true));
            menu.Items.Add("Reabrir com prioridade Dolby Vision", null, (s, e) => StartSession(current.data.position, false));
        }
        menu.Items.Add(fav ? "Remover da biblioteca" : "Adicionar à biblioteca", null, (s, e) =>
        {
            fav = !fav;
            web.CoreWebView2.PostWebMessageAsJson(json.Serialize(new { token, favorite = fav }));
        });
        Popup(options);
    }
    string page, codec = "", title = "";
    [DllImport("Prisma.Engine.dll")] static extern int CaptionHDR(ref IntPtr output, IntPtr hwnd);
    [DllImport("Prisma.Engine.dll")] static extern void FreeCaptionOutput(IntPtr output);
    // Keep the DXGI display probe independent of subtitle visibility and brightness.
    IntPtr displayProbe;
    bool DisplayHdrActive()
    {
        try { return CaptionHDR(ref displayProbe, cinema.Handle) > 0; }
        catch (EntryPointNotFoundException) { return false; }
        catch (DllNotFoundException) { return false; }
    }
    bool full, ended, opened;
    int token;
    Rectangle previous;
    int previousDpi;
    FormWindowState previousState;
    [STAThread]
    static void Main(string[] args)
    {
        if (args.Length != 1 || !args[0].StartsWith("http://127.0.0.1:", StringComparison.Ordinal))
        {
            MessageBox.Show("Abra Prisma.exe."); return;
        }
        SetProcessDpiAwarenessContext(new IntPtr(-4));
        Application.EnableVisualStyles();
        Application.SetCompatibleTextRenderingDefault(false);
        Application.ThreadException += (s, e) => MessageBox.Show(e.Exception.Message, "Prisma");
        try { Application.Run(new Prisma(args[0])); }
        catch (Exception ex) { MessageBox.Show(ex.ToString(), "Prisma"); }
    }

    Prisma(string url)
    {
        page = url;
        Text = "Prisma   /   Cinema";
        Icon = System.Drawing.Icon.ExtractAssociatedIcon(Application.ExecutablePath);
        BackColor = Color.FromArgb(13, 13, 20); ForeColor = Color.White;
        AutoScaleMode = AutoScaleMode.None;
        StartPosition = FormStartPosition.CenterScreen;
        KeyPreview = true;
        Controls.Add(web); Controls.Add(cinema);
        InitControls(); InitPad();
        timer.Tick += (s, e) => UpdateStatus();
        Shown += async (s, e) =>
        {
            if (WindowState == FormWindowState.Minimized) WindowState = FormWindowState.Normal;
            // Raise the window only at launch, then allow normal app switching.
            TopMost = true;
            try { Activate(); }
            finally { TopMost = false; }
            try
            {
                CoreWebView2Environment.SetLoaderDllFolderPath(AppDomain.CurrentDomain.BaseDirectory);
                var env = await CoreWebView2Environment.CreateAsync(null, Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "PrismaCinema", "WebView"));
                await web.EnsureCoreWebView2Async(env);
                var core = web.CoreWebView2;
                core.Settings.AreDefaultContextMenusEnabled = false;
                core.Settings.AreDevToolsEnabled = false;
                core.NavigationStarting += (sender, ev) => ev.Cancel = ev.Uri != page;
                core.NavigationCompleted += (sender, ev) => { if (ev.IsSuccess) SyncFullscreen(); };
                core.NewWindowRequested += (sender, ev) =>
                {
                    ev.Handled = true;
                    if (ev.IsUserInitiated && Uri.TryCreate(ev.Uri, UriKind.Absolute, out Uri uri) && uri.Scheme == "https")
                        System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo(uri.AbsoluteUri) { UseShellExecute = true });
                };
                core.WebMessageReceived += (sender, ev) =>
                {
                    if (ev.Source != page || cinema.Visible) return;
                    try
                    {
                        var request = json.Deserialize<Request>(ev.WebMessageAsJson);
                        if (request.action == "play") Play(request);
                        else if (request.action == "fullscreen") Fullscreen();
                        else if (request.action == "exitFullscreen" && full) Fullscreen();
                    }
                    catch (Exception err) { CloseVideo(err.Message); }
                };
                core.Navigate(page);
            }
            catch (Exception err) { MessageBox.Show("Falha na interface WebView2: " + err.Message, "Prisma"); Close(); }
        };
        FormClosing += (s, e) => CloseVideo(null);
    }
    public class Request
    {
        public string action { get; set; }
        public string url { get; set; }
        public string id { get; set; }
        public string name { get; set; }
        public bool openSubtitles { get; set; }
        public string videoId { get; set; }
        public string audioLanguage { get; set; }
        public string audioCodec { get; set; }
        public string savedAudio { get; set; }
        public CaptionStyle caption { get; set; }
        public bool automatic { get; set; }
        public bool dv { get; set; }
        public bool hdr { get; set; }
        public bool favorite { get; set; }
        public int start { get; set; }
        public int token { get; set; }
    }
    void Play(Request request)
    {
        audioLanguage = request.audioLanguage;
        audioCodec = request.audioCodec;
        savedAudio = request.savedAudio;
        token = request.token; fav = request.favorite;
        subtitleEnabled = request.openSubtitles;
        caption.Text = "";
        caption.Appearance = request.caption ?? new CaptionStyle();
        UpdateCaptionFont();
        videoId = request.videoId ?? "";
        Uri uri;
        if (!string.IsNullOrEmpty(request.url))
        {
            uri = new Uri(request.url);
            if (uri.Scheme != "https" || uri.UserInfo != "") throw new Exception("Use um link HTTPS direto.");
        }
        else
        {
            if (!System.Text.RegularExpressions.Regex.IsMatch(request.id ?? "", "^[0-9a-f]{40}$")) throw new Exception("Arquivo inválido.");
            using (var client = new System.Net.WebClient())
            {
                client.Proxy = null;
                var data = client.UploadData(page + "resolve?id=" + request.id, "POST", new byte[0]);
                uri = new Uri(System.Text.Encoding.UTF8.GetString(data));
                if (!uri.IsFile) throw new Exception("Arquivo indisponível.");
            }
        }
        title = request.name;
        heading.Text = title;
        web.Hide(); cinema.Show(); cinema.BringToFront(); screen.Focus();
        bar.Refresh();
        activeUrl = uri.AbsoluteUri;
        activeVolume = (int)Math.Round(volume.Value * 100);
        announcedDV = request.dv; announcedHDR = request.hdr;
        StartSession(request.start, request.automatic);
    }
    void StartSession(double start, bool automatic)
    {
        loading.AccessibleName = "Carregando vídeo e áudio";
        loading.Show();
        engine?.Stop(); engine = null;
        outputPanel?.Dispose();
        outputPanel = new Panel { Dock = DockStyle.Fill, BackColor = Color.Black };
        outputPanel.DoubleClick += (s, e) => Fullscreen();
        WatchActivity(outputPanel);
        screen.Controls.Add(outputPanel);
        outputPanel.Focus();
        rate = 1; speed.Text = "1×";
        seek.Chapters = Array.Empty<Session.Chapter>();
        tips.SetToolTip(seek, "");
        seek.Value = 0; elapsed.Text = total.Text = "00:00"; finish.Text = "";
        caption.Hide(); Reveal();
        current = new Session.Frame(); opened = false; ticks = 0; seek.Enabled = false;
        info.VideoFormat = "";
        info.Text = "Abrindo · Media Foundation + Direct3D 11";
        engine = new Session(outputPanel.Handle, activeUrl, start, activeVolume / 100.0, automatic, audioMode, audioDeviceId, page, audioLanguage, audioCodec, savedAudio);
        timer.Interval = 200; timer.Start();
    }
    string Diagnostic()
    {
        var d = current.data;
        var b = new System.Text.StringBuilder();
        b.AppendLine("Prisma 0.9.16 · Media Foundation / Direct3D 11 / DirectComposition");
        b.AppendLine("Legendas · " + caption.OutputMode);
        b.AppendLine("Fonte · " + (announcedDV ? (announcedHDR ? "DV + HDR anunciados" : "DV anunciado") : "sem indicação de DV pelo catálogo"));
        b.AppendLine("Vídeo · " + d.width + " × " + d.height + " · Janela " + d.areaW + " × " + d.areaH);
        b.AppendLine("Configuração DV · " + (d.profile > 0 ? "perfil " + d.profile + " · compat. " + d.compat + " · indicador RPU " + (d.rpu != 0 ? "presente" : "ausente") : "não identificada na leitura inicial"));
        if (d.profile != 0) b.AppendLine("Amostra HEVC · " + (d.sample != 0 ? "assinatura RPU encontrada" : "inconclusiva"));
        b.AppendLine("Descritor MF · " + (d.signaled == -10 ? "Base HDR10 solicitada · PQ / BT.2020" : d.signaled > 0 ? "dvhe." + d.signaled.ToString("00") + " · NAL 62 solicitado" : "automático"));
        if (current.conversion != "") b.AppendLine(current.conversion);
        b.AppendLine("Áudio · " + (d.audio == 1 ? "detectado" : "não detectado") + " · volume " + activeVolume + "%");
        b.AppendLine("Preferência · " + (current.headphones ? "Fones · Dolby Atmos (Windows)" : current.pcmOnly ? "PCM estéreo" : current.preferHDMI ? "Passthrough HDMI" : current.spatial ? "Espacial Windows" : current.multichannelPCM ? "PCM multicanal" : "Automático (HDMI, espacial ou PCM)"));
        b.AppendLine("Modo · " + current.sound + (current.route == "" ? "" : " · " + current.route));
        if (current.endpoint != "") b.AppendLine("Saída · " + current.endpoint + (current.chosenOutput == 0 ? " · automática" : " · manual"));
        foreach (var t in current.tracks) b.AppendLine((t.selected ? "▶ " : "  ") + (t.type == 1 ? "Vídeo " : "Áudio ") + t.text);
        if (current.fallback != "") b.AppendLine(current.fallback);
        if (current.warning != "") b.AppendLine(current.warning);
        b.AppendLine("O descritor informa o pedido ao Windows. Verifique a saída no monitor.");
        if (current.sound.StartsWith("Passthrough")) b.AppendLine("Confirme Atmos ou DTS:X no receptor.");
        return b.ToString();
    }
    void Toggle() { if (opened) engine?.Send(1); }
    void Jump(int delta) { if (opened && seek.Enabled) engine?.Send(2, Math.Max(0, Math.Min(current.data.duration, current.data.position + delta))); }
    void Fullscreen()
    {
        if (!full)
        {
            previousState = WindowState;
            var bounds = Screen.FromControl(this).Bounds;
            WindowState = FormWindowState.Normal;
            previous = Bounds;
            previousDpi = uiDpi;
            FormBorderStyle = FormBorderStyle.None; Bounds = bounds;
        }
        else
        {
            var monitor = Screen.FromControl(this);
            if (previousDpi != uiDpi || !monitor.Bounds.IntersectsWith(previous))
            {
                double scale = (double)uiDpi / previousDpi;
                previous = CenterIn(monitor.WorkingArea, (int)Math.Round(previous.Width * scale),
                    (int)Math.Round(previous.Height * scale));
            }
            FormBorderStyle = FormBorderStyle.Sizable; Bounds = previous; WindowState = previousState;
        }
        full = !full;
        SyncFullscreen();
        if (cinema.Visible) Reveal();
    }
    void SyncFullscreen()
    {
        expand.Text = full ? "\uE73F" : "\uE740";
        expand.AccessibleName = full ? "Sair da tela cheia (Esc)" : "Tela cheia (F11)";
        tips.SetToolTip(expand, expand.AccessibleName);
        web.CoreWebView2?.PostWebMessageAsJson(json.Serialize(new { fullscreen = full }));
    }
    protected override bool ProcessCmdKey(ref Message msg, Keys key)
    {
        // Ignore auto-repeat so holding Esc cannot also close the video.
        bool repeat = (msg.LParam.ToInt64() & (1L << 30)) != 0;
        if (!menu.Visible && (key == Keys.F11 || (key == Keys.Escape && full) || (key == Keys.F && cinema.Visible)))
        {
            if (!repeat) Fullscreen();
            return true;
        }
        if (cinema.Visible && !menu.Visible)
        {
            Reveal();
            switch (key)
            {
                case Keys.Escape: if (!repeat) CloseVideo(null); return true;
                case Keys.M: Mute(); return true;
                case Keys.Up: SetVolume(activeVolume+5); return true;
                case Keys.Down: SetVolume(activeVolume-5); return true;
                case Keys.C: SubtitleMenu(); return true;
                case Keys.A: AudioMenu(); return true;
                case Keys.Space: Toggle(); return true;
                case Keys.Left: Jump(-10); return true;
                case Keys.Right: Jump(10); return true;
            }
        }
        return base.ProcessCmdKey(ref msg, key);
    }
    int ticks;
    void UpdateStatus()
    {
        if (engine == null) return;
        current = engine.latest;
        if (current.failure != "") { string message = current.failure; opened = false; CloseVideo(message); return; }
        if (!current.ready)
        {
            if (current.fallback != "") { info.VideoFormat = ""; info.Text = current.fallback; }
            return;
        }
        var d = current.data;
        if (d.ended != 0) { ended = true; CloseVideo(null); return; }
        loading.Visible = d.waiting != 0 || current.audioHoldSeconds != 0;
        if (loading.Visible)
            loading.AccessibleName = current.audioHoldSeconds != 0 ? "Preparando áudio" : "Carregando vídeo";
        bool playing = d.paused == 0;
        string format = d.signaled == -10 ? "HDR10" : d.signaled > 0 ? "Dolby Vision" : current.videoFormat;
        if (!string.IsNullOrEmpty(format) && !DisplayHdrActive()) format = "";
        string resolution = d.width + " × " + d.height;
        codec = resolution + (format == "" ? "" : " · " + format);
        if (!opened) { opened = true; Report(null); }
        SetThreadExecutionState(playing ? 0x80000003u : 0x80000000u);
        pause.Text = playing ? "\uE769" : "\uE768";
        if (seek.Chapters != current.chapters) tips.SetToolTip(seek, "");
        seek.Chapters = current.chapters;
        seek.Duration = d.duration;
        seek.Enabled = d.duration > 0;
        if (!seek.Dragging) {
            seek.Value = seek.Enabled ? d.position / d.duration : 0;
            elapsed.Text = TimeText(d.position);
        }
        total.Text = seek.Enabled ? TimeText(d.duration) : "Ao vivo";
        finish.Text = current.audioHoldSeconds < 0 ? "Carregando áudio…" :
            current.audioHoldSeconds > 0 ? "Retoma em " + current.audioHoldSeconds + " s" :
            !playing ? "Em pausa" : seek.Enabled ?
            "Termina às " + DateTime.Now.AddSeconds(Math.Max(0,d.duration - d.position)/rate).ToString("HH:mm") : "";
        string note = current.warning != "" ? current.warning : current.fallback;
        info.VideoFormat = subtitleStatus != "" || current.audioHoldSeconds != 0 || d.waiting != 0 ? "" : format;
        string playbackAudio = VideoInfo.PlaybackAudio(current.sound);
        info.SetAudio(playbackAudio, current.tracks.FirstOrDefault(t => t.type == 2 && t.selected)?.text ?? "");
        info.Text = subtitleStatus != "" ? subtitleStatus : current.audioHoldSeconds != 0 ? "Preparando faixa de áudio…" :
            d.waiting != 0 ? "Carregando…" :
            resolution + (playbackAudio == "" ? "" : "   ·   " + playbackAudio) + (note == "" ? "" : "   ·   " + note);
        string fullInfo = (info.VideoFormat == "" ? "" : info.VideoFormat + " · ") + info.Text;
        if (tips.GetToolTip(info) != fullInfo) tips.SetToolTip(info, fullInfo);
        var position = TimeSpan.FromSeconds(d.position - subtitleDelay);
        while (nextCue > 0 && captions[nextCue - 1].end > position) nextCue--;
        while (nextCue < captions.Count && captions[nextCue].end <= position) nextCue++;
        if (nextCue < captions.Count && captions[nextCue].start <= position)
        {
            caption.Text = captions[nextCue].text;
            caption.Show();
            if (ticks % 5 == 0) caption.CheckDisplay();
        }
        else caption.Hide();
        if (++ticks % 25 == 0) Report(null);
    }
    void Report(string error, bool done = false)
    {
        if (web.CoreWebView2 == null || IsDisposed || token == 0) return;
        int pos = opened && !ended ? (int)current.data.position : 0;
        double? progress = ended ? 1.0 : current.data.duration > 0
            ? Math.Min(1.0, current.data.position / current.data.duration)
            : (double?)null;
        web.CoreWebView2.PostWebMessageAsJson(json.Serialize(new { token, opened, done, pos, progress, codec, error }));
    }
    void CloseVideo(string error)
    {
        loading.Hide();
        timer.Stop();
        ResetSubtitles(); menu.Close();
        caption.ResetOutput();
        if (displayProbe != IntPtr.Zero) FreeCaptionOutput(displayProbe);
        displayProbe = IntPtr.Zero;
        SetThreadExecutionState(0x80000000);
        try { Report(error, true); } catch { }
        token = 0;
        engine?.Stop(); engine = null;
        activeUrl = null;
        outputPanel?.Dispose(); outputPanel = null;
        current = new Session.Frame();
        opened = false; ended = false; codec = "";
        idleTimer.Stop(); RestorePointer();
        // Clear the layered strip's cached title before the next playback.
        title = heading.Text = "";
        if (bar.Visible) heading.Refresh();
        cinema.Hide(); bar.Show(); web.Show(); web.Focus();
    }
}
