using System;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Runtime.InteropServices;
using System.Collections.Concurrent;
using System.Collections.Generic;

// A single MTA owns each native engine, including shutdown. A blocked
// network read never stalls WinForms or dispatches a command to a new title.
internal sealed class Session
{
    const string dll = "Prisma.Engine.dll";
    [StructLayout(LayoutKind.Sequential)]
    internal struct Snapshot
    {
        internal double position, duration;
        internal int width, height, areaW, areaH, paused, ended, waiting, profile, compat, rpu, signaled, tracks, devices, audio, sample;
    }
    [DllImport(dll, ExactSpelling = true, CharSet = CharSet.Unicode)]
    static extern int PR_Open(out IntPtr p, IntPtr hwnd, string url, double seconds, double volume, int automatic);
    [DllImport(dll, ExactSpelling = true)] static extern int PR_Poll(IntPtr p, out Snapshot snapshot);
    [DllImport(dll, ExactSpelling = true)] static extern int PR_AudioHoldSeconds(IntPtr p);
    [DllImport(dll, ExactSpelling = true)] static extern int PR_Sequential(IntPtr p);
    [DllImport(dll, ExactSpelling = true, CharSet = CharSet.Unicode)]
    static extern int PR_TrackPreferences(IntPtr p, string language, string codec, string saved);
    [DllImport(dll, ExactSpelling = true, CharSet = CharSet.Unicode)]
    static extern int PR_AudioPreferences(IntPtr p, int mode, string endpoint);
    [DllImport(dll, ExactSpelling = true)] static extern int PR_Command(IntPtr p, int op, double value);
    [DllImport(dll, ExactSpelling = true)] static extern void PR_Close(IntPtr p);
    [DllImport(dll, ExactSpelling = true, CharSet = CharSet.Unicode)] static extern int PR_Label(IntPtr p, int index, int device, StringBuilder text, int length);

    [DllImport(dll, ExactSpelling = true, CharSet = CharSet.Unicode)]
    static extern int PR_Chapter(IntPtr p, int index, out double start, StringBuilder title, int size);

    internal sealed class Chapter
    {
        public double start;
        public string title;
    }
    static Chapter[] ReadChapters(IntPtr p, double duration)
    {
        var list = new SortedDictionary<double, Chapter>();
        var title = new StringBuilder(256);
        for (int i = 0; i < 1024 && PR_Chapter(p, i, out double start, title, title.Capacity) != 0; i++)
            if (start >= 0 && start < duration)
                list[start] = new Chapter { start = start, title = title.ToString().Trim() };
        var result = new List<Chapter>(list.Values);
        for (int i = 0; i < result.Count; i++)
            if (result[i].title == "") result[i].title = "Capítulo " + (i + 1);
        return result.ToArray();
    }

    internal sealed class Entry
    {
        public int index, type; public string text; public bool selected;
    }
    internal sealed class Frame
    {
        public Snapshot data;
        public string failure = "", fallback = "", warning = "";
        public bool ready;
        public int audioHoldSeconds;
        public Chapter[] chapters = Array.Empty<Chapter>();
        public Entry[] tracks = new Entry[0];
        public string[] outputs = new string[0], outputIds = new string[0];
        public int chosenOutput;
        public bool pcmOnly, preferHDMI, spatial, multichannelPCM, headphones;
        public string conversion = "", videoFormat = "", sound = "", route = "", endpoint = "", pcmReason = "";
    }
    internal volatile Frame latest = new Frame();
    readonly ConcurrentQueue<Tuple<int, double>> commands = new ConcurrentQueue<Tuple<int, double>>();
    volatile bool closed;
    string cached;
    void CloseMedia()
    {
        string endpoint = Interlocked.Exchange(ref cached, null);
        if (endpoint != null) MediaRequest(endpoint, "");
    }
    internal void Stop()
    {
        closed = true;
        if (Volatile.Read(ref cached) != null) ThreadPool.QueueUserWorkItem(_ => CloseMedia());
    }
    internal void Send(int op, double value = 0) { if (!closed) commands.Enqueue(Tuple.Create(op, value)); }
    internal Session(IntPtr hwnd, string url, double start, double volume, bool automatic,
                     int mode = 0, string deviceId = "", string page = null,
                     string language = null, string codecPreference = null, string saved = null)
    {
        var thread = new Thread(() => Run(hwnd, url, start, volume, automatic, mode, deviceId, page, language, codecPreference, saved)) { IsBackground = true, Name = "Prisma Media Foundation" };
        thread.SetApartmentState(ApartmentState.MTA); thread.Start();
    }
    static string MediaRequest(string endpoint, string body)
    {
        using (var client = new System.Net.WebClient { Proxy = null })
        {
            try { return Encoding.UTF8.GetString(client.UploadData(endpoint, "POST", Encoding.UTF8.GetBytes(body))); }
            catch (System.Net.WebException) { return ""; }
        }
    }
    static string OpenMedia(string page, string url)
    {
        var id = MediaRequest(page + "media/open", url);
        return System.Text.RegularExpressions.Regex.IsMatch(id, @"\A[a-f0-9]{40}/[1-9][0-9]*\.(?:mkv|mp4)\z")
            ? page + "media/" + id : null;
    }
    async Task<string> RetryRanges(string page, string url)
    {
        // Leave the playback thread free to service audio and controls.
        for (int attempt = 0; attempt < 3; attempt++)
        {
            if (attempt != 0) await Task.Delay(2000).ConfigureAwait(false);
            if (closed) return null;
            var media = await Task.Run(() => OpenMedia(page, url)).ConfigureAwait(false);
            if (media != null) return media;
        }
        return null;
    }
    void Run(IntPtr hwnd, string url, double start, double volume, bool automatic, int mode, string deviceId, string page,
             string language, string codecPreference, string saved)
    {
        string fallback = automatic ? "Modo automático selecionado" : "";
        bool pcmOnly = false, preferHDMI = false, sharedOnly = false, spatial = false, multichannelPCM = false, headphones = false;
        int selectedTrack = -1, selectedAudio = 0;
        Task<string> rangeRetry = null;
        double seekTarget = 0, rate = 1;
        bool restorePause = false;
        string source = null;
        try
        {
            // Preserve spaces and non-ASCII characters for both media engines.
            if (Uri.TryCreate(url, UriKind.Absolute, out var uri) && uri.IsFile) url = uri.LocalPath;
            else if (uri != null && uri.Scheme == "https" && page != null && page.StartsWith("http://127.0.0.1:", StringComparison.Ordinal))
            {
                source = url;
                var media = OpenMedia(page, source);
                if (media != null)
                {
                    url = media;
                    Volatile.Write(ref cached, url);
                }
            }
            bool useMpv = false;
            for (int pass = automatic ? 1 : 0; pass < 2 && !closed; pass++)
            {
                IntPtr p = IntPtr.Zero; int hr = 0;
                string warning = "";
                bool reopen = false;
                try
                {
                    int options = pass | (pcmOnly ? 2 : 0) | (sharedOnly ? 4 : 0) | ((selectedTrack + 1) << 8);
                    if (useMpv) options = 8 | (sharedOnly ? 4 : 0) | (selectedAudio << 8);
                    double requestedStart = start;
                    hr = PR_Open(out p, hwnd, url, start, volume, options);
                    if (hr >= 0) hr = PR_TrackPreferences(p, language, codecPreference, saved);
                    if (hr >= 0) hr = PR_AudioPreferences(p, mode, deviceId);
                    int cycle = 0;
                    Chapter[] chapters = null;

                    var tracks = new Entry[0]; var outputs = new string[0]; var outputIds = new string[0];
                    int chosen = 0;
                    string conversion = "", videoFormat = "", sound = "", route = "", endpoint = "", pcmReason = "";
                    while (hr >= 0 && !closed)
                    {
                        Snapshot s;
                        hr = PR_Poll(p, out s);
                        if (hr < 0) break;
                        if (hr == 0)
                        {

                            if (s.position < 0 || double.IsNaN(s.position) || s.position > 3000000) s.position = 0;
                            if (s.duration < 0 || double.IsNaN(s.duration) || s.duration > 3000000) s.duration = 0;
                            if (s.position > 0) start = s.position;
                            if (cycle == 0)
                            {
                                if (requestedStart > 0 && requestedStart < s.duration - 1 && source != null &&
                                    cached == null && PR_Sequential(p) != 0 && rangeRetry == null)
                                {
                                    seekTarget = requestedStart;
                                    rangeRetry = RetryRanges(page, source);
                                    warning = "Verificando se a fonte permite retomar a reprodução…";
                                }
                                if (rate != 1) PR_Command(p, 4, rate);
                                if (restorePause) PR_Command(p, 8, 0);
                                restorePause = false;
                            }
                            if (cycle++ % 5 == 0 || s.tracks != tracks.Length || s.devices != outputs.Length)
                            {
                                var label = new StringBuilder(256);
                                tracks = new Entry[s.tracks];
                                for (int i = 0; i < tracks.Length; i++)
                                {
                                    int flags = PR_Label(p, i, 0, label, 256);
                                    tracks[i] = new Entry { index = i, type = flags & 15, selected = (flags & 16) != 0, text = label.ToString() };
                                }
                                outputs = new string[s.devices];
                                outputIds = new string[s.devices];
                                chosen = 0;
                                endpoint = "";
                                for (int i = 0; i < outputs.Length; i++)
                                {
                                    int state = PR_Label(p, i, 1, label, 256);
                                    outputs[i] = label.ToString();
                                    PR_Label(p, i, 3, label, 256);
                                    outputIds[i] = label.ToString();
                                    if ((state & 16) != 0) chosen = i;
                                    if (i > 0 && (state & 32) != 0) endpoint = outputs[i];
                                    pcmOnly = (state & 64) != 0;
                                    preferHDMI = (state & 128) != 0;
                                    spatial = (state & 256) != 0;
                                    multichannelPCM = (state & 512) != 0;
                                    headphones = (state & 1024) != 0;
                                }
                                PR_Label(p, 0, 2, label, 256); sound = label.ToString();
                                PR_Label(p, 1, 2, label, 256); route = label.ToString();
                                PR_Label(p, 2, 2, label, 256); pcmReason = label.ToString();
                                PR_Label(p, 3, 2, label, 256); videoFormat = label.ToString();
                                PR_Label(p, 4, 2, label, 256); conversion = label.ToString();
                            }
                            if (chapters == null && s.duration > 0) chapters = ReadChapters(p, s.duration);
                            latest = new Frame { data = s, chapters = chapters ?? Array.Empty<Chapter>(), ready = true, audioHoldSeconds = PR_AudioHoldSeconds(p),
                                tracks = tracks, outputs = outputs, outputIds = outputIds, fallback = fallback,
                                multichannelPCM = multichannelPCM, headphones = headphones,
                                warning = warning, chosenOutput = chosen, pcmOnly = pcmOnly, preferHDMI = preferHDMI, spatial = spatial,
                                conversion = conversion, videoFormat = videoFormat, sound = sound, route = route, endpoint = endpoint, pcmReason = pcmReason };
                            // Apply only the last audio choice queued during this poll.
                            int pendingAudio = -1;
                            while (commands.TryDequeue(out var cmd))
                            {
                                if (cmd.Item1 == 5 && cmd.Item2 >= 0 && cmd.Item2 < tracks.Length &&
                                    tracks[(int)cmd.Item2].type == 2)
                                {
                                    pendingAudio = (int)cmd.Item2;
                                    continue;
                                }
                                if (cmd.Item1 == 3) volume = cmd.Item2;
                                if (cmd.Item1 == 4) rate = cmd.Item2;
                                if (cmd.Item1 == 7) mode = (int)cmd.Item2;
                                if (cmd.Item1 == 6 && cmd.Item2 >= 0 && cmd.Item2 < outputIds.Length)
                                    deviceId = outputIds[(int)cmd.Item2];
                                int result = PR_Command(p, cmd.Item1, cmd.Item2);
                                if (unchecked((uint)result) == 0x8004A701) { hr = result; break; }
                                if (cmd.Item1 == 2 && unchecked((uint)result) == 0xC00D36EE &&
                                    source != null && cached == null)
                                {
                                    // A CDN may start with a linear response and enable
                                    // ranges later. Keep playing until the probe succeeds.
                                    seekTarget = cmd.Item2;
                                    if (rangeRetry == null)
                                        rangeRetry = RetryRanges(page, source);
                                    warning = "Verificando se a fonte permite avançar ou voltar…";
                                    continue;
                                }
                                warning = result < 0 ? "Comando indisponível · " + result.ToString("X8") : "";
                                cycle = 0;
                            }
                            if (hr < 0) break;
                            if (pendingAudio >= 0)
                            {
                                // A device error may force a reopen during the switch.
                                // Restore the user's newest choice, never the previous one.
                                selectedTrack = pendingAudio;
                                selectedAudio = 0;
                                for (int i = 0; i <= pendingAudio; ++i)
                                    if (tracks[i].type == 2) ++selectedAudio;
                                int result = PR_Command(p, 5, pendingAudio);
                                if (unchecked((uint)result) == 0x8004A701) { hr = result; break; }
                                warning = result < 0 ? "Faixa de áudio indisponível · " + result.ToString("X8") : "";
                                cycle = 0;
                            }
                            if (rangeRetry != null && rangeRetry.IsCompleted)
                            {
                                string media = rangeRetry.Result;
                                rangeRetry = null;
                                if (media == null)
                                    warning = "A fonte ainda não permite navegar até esse ponto. Tente novamente em instantes.";
                                else
                                {
                                    Volatile.Write(ref cached, media);
                                    url = media;
                                    start = seekTarget;
                                    restorePause = s.paused != 0 && PR_AudioHoldSeconds(p) == 0;
                                    latest = new Frame { fallback = "Abrindo na posição selecionada…" };
                                    reopen = true;
                                    break;
                                }
                            }
                        }
                        Thread.Sleep(80);
                    }
                }
                finally { if (p != IntPtr.Zero) PR_Close(p); }
                if (closed) return;
                if (reopen) { pass--; continue; }
                uint code = unchecked((uint)hr);
                if (code == 0x8004A701)
                {
                    latest = new Frame { failure = "TrueHD HDMI interrompido · confira a saída exclusiva e a conexão da soundbar. PCM desativado nesta reprodução." };
                    return;
                }
                bool busy = code == 0xC00D4E85 || code == 0x8889000A;
                if (useMpv && !busy)
                {
                    latest = new Frame { failure = "libmpv · " + hr.ToString("X8") + " · Media Foundation C00D36E6" };
                    return;
                }
                if (code == 0xC00D36E6)
                {
                    useMpv = true;
                    fallback = "Abrindo com libmpv…";
                    latest = new Frame { fallback = fallback };
                    fallback = "";
                    pass--;
                    continue;
                }
                if (busy || code == 0xC00D4E86 || code == 0x88890004 || code == 0xC00D4E84)
                {
                    string reason = (busy ? "Saída de áudio ocupada" : "Saída de áudio indisponível") + " · " + code.ToString("X8");
                    if (sharedOnly)
                    {
                        latest = new Frame { failure = reason + (busy ? " · Libere a saída exclusiva em outros aplicativos." : " · Confira a saída padrão do Windows.") };
                        return;
                    }
                    // Release both renderers before retrying the same video mode once.
                    sharedOnly = true;
                    fallback = reason + " · modo compartilhado";
                    latest = new Frame { fallback = fallback };
                    pass--;
                    continue;
                }
                if (pass == 0)
                {
                    while (commands.TryDequeue(out _)) { }
                    fallback = "Nova tentativa automática · " + hr.ToString("X8");
                    latest = new Frame { fallback = fallback };
                }
                else latest = new Frame { failure = "Media Foundation · " + hr.ToString("X8") + " " + fallback };
            }
        }
        catch (Exception ex) { latest = new Frame { failure = "Motor do Prisma · " + ex.Message }; }
        finally
        {
            CloseMedia();
            if (rangeRetry != null) rangeRetry.ContinueWith(t => {
                if (t.Status == TaskStatus.RanToCompletion && t.Result != null) MediaRequest(t.Result, "");
            });
        }
    }
}
