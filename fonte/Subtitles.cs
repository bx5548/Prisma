using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using System.Windows.Forms;

sealed partial class Prisma
{
    const int maxBytes = 8 * 1024 * 1024;
    static readonly HttpClient subtitleClient = new HttpClient(new HttpClientHandler {
        AllowAutoRedirect = false, UseCookies = false,
        AutomaticDecompression = DecompressionMethods.GZip | DecompressionMethods.Deflate
    }) { Timeout = TimeSpan.FromSeconds(18), MaxResponseContentBufferSize = maxBytes };
    static readonly Regex imdbPattern = new Regex(@"^tt\d{5,12}(:\d{1,4}:\d{1,5})?\z");
    public class Subtitle
    {
        public string lang { get; set; }
        public string url { get; set; }
        public string subtitleFileName { get; set; }
        public string movieReleaseName { get; set; }
    }
    public class Results { public Subtitle[] subtitles { get; set; } }
    internal struct Cue { public TimeSpan start, end; public string text; }
    List<Cue> captions = new List<Cue>();
    int nextCue;
    double subtitleDelay;
    bool subtitleEnabled;
    string videoId, subtitleStatus = "", selectedSub = "";
    Subtitle[] online;
    CancellationTokenSource transfer;
    public sealed class CaptionStyle
    {
        public int size { get; set; } = 17;
        public int hdrNits { get; set; } = 400;
        public bool bold { get; set; } = true;
        public bool background { get; set; } = true;
        public bool outline { get; set; }
        public bool shadow { get; set; }
        public string color { get; set; } = "#ffffff";
    }

    // A transparent WinForms background would paint the parent over the video.
    // Clip the window itself to the glyphs and their effects instead.
    internal sealed class CaptionView : Control
    {
        public CaptionStyle Appearance = new CaptionStyle();
        Size limit;
        GraphicsPath letters, shadow;
        float stroke;
        public Size Limit {
            set { if (limit != value) { limit = value; Rebuild(); } }
        }
        public CaptionView() {
            Visible = false;
            DoubleBuffered = true;
            BackColor = Color.Black;
            SetStyle(ControlStyles.Selectable, false);
        }
        protected override void OnTextChanged(EventArgs e) { base.OnTextChanged(e); Rebuild(); }
        protected override void OnFontChanged(EventArgs e) { base.OnFontChanged(e); Rebuild(); }
        protected override void OnPaddingChanged(EventArgs e) { base.OnPaddingChanged(e); Rebuild(); }
        void Rebuild()
        {
            if (limit.IsEmpty || String.IsNullOrWhiteSpace(Text)) return;
            letters?.Dispose();
            shadow?.Dispose();
            shadow = null;
            letters = new GraphicsPath();
            float em = Font.Size;
            int margin = (int)Math.Ceiling(em * .17f);
            int x = Math.Max(Padding.Left, margin), y = Math.Max(Padding.Top, margin);
            // Lay out once. Measuring in a wide box and drawing in a narrower
            // one can wrap the last word onto a line outside the measured box.
            int width = Math.Max(1, limit.Width - 2*x), height = Math.Max(1, limit.Height - 2*y);
            using (var format = new StringFormat { Alignment = StringAlignment.Center,
                    FormatFlags = StringFormatFlags.NoClip, Trimming = StringTrimming.None }) {
                letters.AddString(Text.Replace("\r\n","\n"), Font.FontFamily, (int)Font.Style, em,
                    new RectangleF(0,0,width,0), format);
            }
            var bounds = letters.GetBounds();
            float scale = Math.Min(1f, Math.Min(width / Math.Max(1f,bounds.Width), height / Math.Max(1f,bounds.Height)));
            using (var fit = new Matrix(scale,0,0,scale,x-bounds.Left*scale,y-bounds.Top*scale))
                letters.Transform(fit);
            Size = new Size((int)Math.Ceiling(bounds.Width*scale)+2*x,
                            (int)Math.Ceiling(bounds.Height*scale)+2*y);
            em *= scale;
            stroke = em * .12f;
            if (Appearance.shadow) {
                shadow = (GraphicsPath)letters.Clone();
                using (var move = new Matrix()) {
                    move.Translate(em*.1f, em*.1f);
                    shadow.Transform(move);
                }
            }
            ForeColor = Regex.IsMatch(Appearance.color ?? "", "^#[0-9a-fA-F]{6}$")
                ? ColorTranslator.FromHtml(Appearance.color) : Color.White;
            Region clip = null;
            if (!Appearance.background && letters.PointCount > 0) {
                clip = new Region(letters);
                if (shadow != null) clip.Union(shadow);
                if (Appearance.outline) {
                    using (var edge = (GraphicsPath)letters.Clone())
                    using (var pen = new Pen(Color.Black, stroke) { LineJoin = LineJoin.Round }) {
                        edge.Widen(pen);
                        clip.Union(edge);
                    }
                }
            }
            Region = clip;
            Invalidate();
        }
        [DllImport("Prisma.Engine.dll")] static extern int CaptionHDR(ref IntPtr output, IntPtr hwnd);
        [DllImport("Prisma.Engine.dll")] static extern int DrawCaptionHDR(IntPtr output, IntPtr hwnd,
            IntPtr pixels, int stride, int width, int height, int nits);
        [DllImport("Prisma.Engine.dll")] static extern void FreeCaptionOutput(IntPtr output);
        IntPtr output;
        bool hdr, failed;
        public string OutputMode { get; private set; } = "aguardando legenda";
        void ReleaseOutput()
        {
            if (output != IntPtr.Zero) FreeCaptionOutput(output);
            output = IntPtr.Zero;
            hdr = false;
        }
        public void ResetOutput()
        {
            ReleaseOutput();
            failed = false;
            OutputMode = "aguardando legenda";
        }
        protected override void OnHandleDestroyed(EventArgs e)
        {
            ResetOutput();
            base.OnHandleDestroyed(e);
        }
        public void CheckDisplay()
        {
            if (!IsHandleCreated || failed || Appearance.hdrNits <= 0) return;
            try {
                int state = CaptionHDR(ref output, Handle);
                if (state == 2 || (state != 0) != hdr) { hdr = state != 0; Invalidate(); }
            }
            catch (EntryPointNotFoundException) { failed = true; }
            catch (DllNotFoundException) { failed = true; }
        }
        void PaintText(Graphics g)
        {
            g.SmoothingMode = SmoothingMode.AntiAlias;
            if (shadow != null) g.FillPath(Brushes.Black, shadow);
            if (Appearance.outline)
                using (var pen = new Pen(Color.Black, stroke) { LineJoin = LineJoin.Round })
                    g.DrawPath(pen, letters);
            using (var brush = new SolidBrush(ForeColor)) g.FillPath(brush, letters);
        }
        protected override void OnPaint(PaintEventArgs e)
        {
            if (letters == null) return;
            CheckDisplay();
            if (hdr) {
                using (var image = new Bitmap(Width,Height,PixelFormat.Format32bppRgb)) {
                    using (var g = Graphics.FromImage(image)) { g.Clear(Color.Black); PaintText(g); }
                    var bits = image.LockBits(ClientRectangle,ImageLockMode.ReadOnly,image.PixelFormat);
                    try {
                        int nits = DrawCaptionHDR(output,Handle,bits.Scan0,bits.Stride,Width,Height,Appearance.hdrNits);
                        if (nits > 0) {
                            OutputMode = "HDR scRGB · alvo de " + nits + " nits";
                            return;
                        }
                    } finally { image.UnlockBits(bits); }
                }
                ReleaseOutput();
                failed = true;
            }
            OutputMode = failed ? "SDR · camada HDR indisponível" : "SDR";
            PaintText(e.Graphics);
        }
        protected override void Dispose(bool disposing)
        {
            if (disposing) { letters?.Dispose(); shadow?.Dispose(); }
            base.Dispose(disposing);
        }
    }
    readonly CaptionView caption = new CaptionView();

    internal static string LookupUrl(string id)
    {
        if (!imdbPattern.IsMatch(id ?? "")) return null;
        return "https://opensubtitles-v3.strem.io/subtitles/" +
            (id.Contains(":") ? "series/" : "movie/") + id + ".json";
    }
    internal static bool IsSubtitleUrl(string raw)
    {
        return Uri.TryCreate(raw,UriKind.Absolute,out var uri) && uri.Scheme == "https" &&
            uri.IsDefaultPort && uri.UserInfo == "" && Regex.IsMatch(uri.Host,@"^subs\d*\.strem\.io$");
    }
    internal static async Task<string> FetchText(string url, CancellationToken token)
    {
        using (var response = await subtitleClient.GetAsync(url,token).ConfigureAwait(false))
        {
            response.EnsureSuccessStatusCode();
            var bytes = await response.Content.ReadAsByteArrayAsync().ConfigureAwait(false);
            return Encoding.UTF8.GetString(bytes).TrimStart('\uFEFF');
        }
    }
    void CancelTransfer()
    {
        transfer?.Cancel(); transfer?.Dispose(); transfer = null;
        subtitleStatus = "";
    }
    void DisableSubtitles()
    {
        CancelTransfer();
        nextCue = 0; captions.Clear(); caption.Hide(); selectedSub = ""; subtitleDelay = 0;
        subs.active = false; subs.Invalidate();
    }
    void ResetSubtitles()
    {
        DisableSubtitles(); online = null; videoId = "";
    }
    void ApplySubtitles(List<Cue> parsed, string source)
    {
        if (parsed.Count == 0) throw new InvalidDataException("Nenhuma legenda SRT ou WebVTT reconhecida.");
        DisableSubtitles();
        captions = parsed; selectedSub = source;
        subs.active = true; subs.Invalidate(); Reveal();
    }
    void ReadCaptions()
    {
        int session = token;
        using (var dlg = new OpenFileDialog { Filter = "Legendas UTF-8|*.srt;*.vtt" })
        {
            if (dlg.ShowDialog(this) != DialogResult.OK || session != token) return;
            try {
                if (new FileInfo(dlg.FileName).Length > maxBytes) throw new InvalidDataException("Legenda maior que 8 MB.");
                ApplySubtitles(ParseCaptions(File.ReadAllText(dlg.FileName)),dlg.FileName);
            } catch (Exception ex) { MessageBox.Show(this,ex.Message,"Legendas"); }
        }
    }
    internal static List<Cue> ParseCaptions(string text)
    {
        var result = new List<Cue>();
        var lines = text.TrimStart('\uFEFF').Replace("\r\n","\n").Replace('\r','\n').Split('\n');
        for (int i=0; i<lines.Length; i++)
        {
            var match = Regex.Match(lines[i],@"^\s*([\d:,.]+)\s*-->\s*([\d:,.]+)");
            if (!match.Success || !Stamp(match.Groups[1].Value,out var a) ||
                !Stamp(match.Groups[2].Value,out var b) || b <= a) continue;
            var content = new StringBuilder();
            while (++i < lines.Length && !string.IsNullOrWhiteSpace(lines[i]))
                content.AppendLine(lines[i]);
            var body = Regex.Replace(content.ToString(), @"(?i)<br\s*/?>|\\N", "\n");
            var plain = WebUtility.HtmlDecode(Regex.Replace(body,@"<[^<>\n]{1,128}>","")).Trim()
                .Replace("\r\n","\n").Replace('\r','\n');
            if (plain.Length > 0) result.Add(new Cue { start=a, end=b, text=plain });
        }
        result.Sort((a,b) => a.start.CompareTo(b.start));
        return result;
    }
    static bool Stamp(string raw, out TimeSpan time)
    {
        raw = raw.Replace(',', '.');
        if (raw.IndexOf(':') == raw.LastIndexOf(':')) raw = "00:" + raw;
        return TimeSpan.TryParse(raw,System.Globalization.CultureInfo.InvariantCulture,out time);
    }

    async void SearchSubtitles()
    {
        string url = LookupUrl(videoId);
        if (!subtitleEnabled || url == null || transfer != null) return;
        transfer = new CancellationTokenSource();
        var cancel = transfer.Token;
        subtitleStatus = "Buscando no OpenSubtitles…";
        var loading = menu.Items.Add(subtitleStatus);
        loading.Enabled = false;
        try
        {
            string data = await FetchText(url,cancel);
            if (cancel.IsCancellationRequested) return;
            var response = new JavaScriptSerializer { MaxJsonLength = maxBytes }.Deserialize<Results>(data);
            online = (response.subtitles ?? new Subtitle[0])
                .Where(s => s != null && !string.IsNullOrWhiteSpace(s.lang) && IsSubtitleUrl(s.url))
                .GroupBy(s => s.url).Select(g => g.First()).ToArray();
        }
        catch (Exception)
        {
            if (cancel.IsCancellationRequested) return;
            online = null;
        }
        if (cancel.IsCancellationRequested) return;
        CancelTransfer();
        if (menu.Visible && menu.Items.Contains(loading)) {
            menu.Close(); SubtitleMenu(false);
        }
    }
    // Some converted tracks repeat entire lines and lose the spaces at old
    // line endings. Never guess word boundaries from capitalization alone.
    internal static bool SuspectSpacing(List<Cue> cues)
    {
        return cues.Count(c => {
            var lines = c.text.Split('\n');
            return lines.Length == 2 && lines[0].Length >= 8 && lines[0] == lines[1];
        }) >= 4;
    }
    internal static int RepairSpacing(List<Cue> cues, List<Cue> reference)
    {
        if (SuspectSpacing(reference)) return 0;
        var fixes = new Dictionary<int,string>();
        int j = 0;
        for (int i=0; i<cues.Count; i++) {
            var cue = cues[i];
            while (j < reference.Count && (cue.start-reference[j].start).TotalMilliseconds > 100) j++;
            if (j == reference.Count) break;
            var other = reference[j];
            if (Math.Abs((cue.start-other.start).TotalMilliseconds) > 100 ||
                Math.Abs((cue.end-other.end).TotalMilliseconds) > 100 || cue.text == other.text) continue;
            string a = Regex.Replace(cue.text,@"\s+",""), b = Regex.Replace(other.text,@"\s+","");
            if (a == b || a == b+b) fixes[i] = other.text;
        }
        if (fixes.Count < 4) return 0;
        foreach (var fix in fixes) {
            var cue = cues[fix.Key];
            cue.text = fix.Value;
            cues[fix.Key] = cue;
        }
        return fixes.Count;
    }
    async Task CheckSpacing(Subtitle selected, List<Cue> cues, CancellationToken token)
    {
        if (selected.lang != "pob" || !SuspectSpacing(cues)) return;
        using (var timeout = CancellationTokenSource.CreateLinkedTokenSource(token)) {
            timeout.CancelAfter(4000);
            foreach (var other in online.Where(t=>t.lang=="pob" && t.url!=selected.url).Take(3)) {
                try {
                    var data = await FetchText(other.url,timeout.Token);
                    if (await Task.Run(()=>RepairSpacing(cues,ParseCaptions(data)),timeout.Token) > 0) break;
                }
                catch (OperationCanceledException) { break; }
                catch (HttpRequestException) { continue; }
            }
        }
    }
    async void DownloadSubtitle(Subtitle s)
    {
        CancelTransfer();
        transfer = new CancellationTokenSource();
        var cancel = transfer.Token;
        subtitleStatus = "Baixando legenda…";
        try
        {
            string data = await FetchText(s.url,cancel);
            var parsed = await Task.Run(() => ParseCaptions(data),cancel);
            if (!cancel.IsCancellationRequested) await CheckSpacing(s,parsed,cancel);
            if (!cancel.IsCancellationRequested) ApplySubtitles(parsed,s.url);
        }
        catch (Exception)
        {
            if (cancel.IsCancellationRequested) return;
            CancelTransfer();
            MessageBox.Show(this,"Não foi possível carregar essa legenda. Tente outra versão ou um arquivo local.","OpenSubtitles");
        }
    }
    static string Language(string code)
    {
        switch(code) {
            case "pob": return "Português (Brasil)";
            case "por": return "Português (Portugal)";
            case "eng": return "Inglês";
            case "spa": return "Espanhol";
            case "fra": return "Francês";
            case "ita": return "Italiano";
            case "deu": return "Alemão";
            default: return code.ToUpperInvariant();
        }
    }
    void SubtitleMenu() { SubtitleMenu(true); }
    void SubtitleMenu(bool lookup)
    {
        menu.Items.Clear();
        var off = new ToolStripMenuItem("Desativar legendas") { Checked = captions.Count == 0 };
        off.Click += (s,e) => DisableSubtitles();
        menu.Items.Add(off);
        menu.Items.Add("Abrir arquivo SRT ou VTT…",null,(s,e) => ReadCaptions());
        if (captions.Count != 0) {
            var delay = new ToolStripMenuItem("Sincronizar  ·  " + subtitleDelay.ToString("+0.0;-0.0;0.0") + " s");
            delay.DropDownItems.Add("Adiantar 0,5 s",null,(s,e) => subtitleDelay -= .5);
            delay.DropDownItems.Add("Atrasar 0,5 s",null,(s,e) => subtitleDelay += .5);
            delay.DropDownItems.Add("Restaurar tempo original",null,(s,e) => subtitleDelay = 0);
            menu.Items.Add(delay);
        }
        menu.Items.Add(new ToolStripSeparator());
        menu.Items.Add("OpenSubtitles v3").Enabled = false;
        if (!subtitleEnabled) menu.Items.Add("Ative em Complementos").Enabled = false;
        else if (LookupUrl(videoId) == null) {
            menu.Items.Add("Informe o ID IMDb do filme ou episódio").Enabled = false;
            var id = new ToolStripTextBox { AutoSize=false, Width=Px(260), Font=menu.Font, ToolTipText="tt0133093 ou tt0944947:1:1" };
            menu.Items.Add(id);
            Action lookupId = () => {
                string value = id.Text.Trim();
                if (LookupUrl(value) == null) {
                    MessageBox.Show(this,"Use o formato tt0133093 para filmes ou tt0944947:1:1 para episódios.","ID IMDb");
                    return;
                }
                videoId = value; menu.Close(); SubtitleMenu();
            };
            id.KeyDown += (s,e) => { if (e.KeyCode == Keys.Enter) { e.SuppressKeyPress = true; lookupId(); } };
            menu.Items.Add("Buscar por ID",null,(s,e) => BeginInvoke(lookupId));
        }
        else if (transfer != null) menu.Items.Add(subtitleStatus).Enabled = false;
        else if (online == null && lookup) SearchSubtitles();
        else if (online == null || online.Length == 0) {
            menu.Items.Add(online == null ? "Serviço indisponível" : "Nenhuma legenda encontrada").Enabled = false;
            menu.Items.Add("Tentar novamente",null,(s,e) => { online = null; BeginInvoke(new Action(SubtitleMenu)); });
        }
        else {
            var order = new[]{"pob","por","eng","spa"};
            var others = new ToolStripMenuItem("Outros idiomas");
            foreach (var group in online.GroupBy(x=>x.lang)
                .OrderBy(g=>Array.IndexOf(order,g.Key) < 0 ? 10 : Array.IndexOf(order,g.Key)).ThenBy(g=>g.Key)) {
                var lang = new ToolStripMenuItem(Language(group.Key)+"  ·  "+group.Count()) { Checked=group.Any(x=>x.url == selectedSub) };
                int i=0;
                foreach (var sub in group) {
                    string name = sub.subtitleFileName ?? sub.movieReleaseName ?? "Legenda";
                    var item = new ToolStripMenuItem((++i)+"   "+(name.Length>68 ? name.Substring(0,65)+"…" : name).Replace("&","&&")) {
                        Checked=sub.url == selectedSub, ToolTipText=name
                    };
                    item.Click += (s,e) => DownloadSubtitle(sub);
                    lang.DropDownItems.Add(item);
                }
                if (order.Contains(group.Key)) menu.Items.Add(lang);
                else others.DropDownItems.Add(lang);
            }
            if (others.DropDownItems.Count > 0) menu.Items.Add(others);
        }
        Popup(subs);
    }
}
