using System;
using System.Collections.Generic;
using System.Drawing;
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
    readonly Label caption = new Label {
        Visible = false, AutoSize = true, UseMnemonic = false,
        BackColor = Color.Black, ForeColor = Color.White, TextAlign = ContentAlignment.MiddleCenter
    };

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
        var lines = text.TrimStart('\uFEFF').Replace("\r","").Split('\n');
        for (int i=0; i<lines.Length; i++)
        {
            var match = Regex.Match(lines[i],@"^\s*([\d:,.]+)\s*-->\s*([\d:,.]+)");
            if (!match.Success || !Stamp(match.Groups[1].Value,out var a) ||
                !Stamp(match.Groups[2].Value,out var b) || b <= a) continue;
            var content = new StringBuilder();
            while (++i < lines.Length && !string.IsNullOrWhiteSpace(lines[i]))
                content.AppendLine(lines[i]);
            var plain = WebUtility.HtmlDecode(Regex.Replace(content.ToString(),@"<[^<>\n]{1,128}>","")).Trim();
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
