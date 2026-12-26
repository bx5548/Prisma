using System;
using System.Text;
using System.Threading;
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
    [DllImport(dll, ExactSpelling = true, CharSet = CharSet.Unicode)]
    static extern int PR_AudioPreferences(IntPtr p, int mode, string endpoint);
    [DllImport(dll, ExactSpelling = true)] static extern int PR_Command(IntPtr p, int op, double value);
    [DllImport(dll, ExactSpelling = true)] static extern void PR_Close(IntPtr p);
    [DllImport(dll, ExactSpelling = true, CharSet = CharSet.Unicode)] static extern int PR_Label(IntPtr p, int index, int device, StringBuilder text, int length);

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
        public Entry[] tracks = new Entry[0];
        public string[] outputs = new string[0], outputIds = new string[0];
        public int chosenOutput;
        public bool pcmOnly, preferHDMI, spatial, multichannelPCM;
        public string sound = "", route = "", endpoint = "", pcmReason = "";
    }
    internal volatile Frame latest = new Frame();
    readonly ConcurrentQueue<Tuple<int, double>> commands = new ConcurrentQueue<Tuple<int, double>>();
    volatile bool closed;
    internal void Stop() { closed = true; }
    internal void Send(int op, double value = 0) { if (!closed) commands.Enqueue(Tuple.Create(op, value)); }
    internal Session(IntPtr hwnd, string url, double start, double volume, bool automatic,
                     int mode = 0, string deviceId = "")
    {
        var thread = new Thread(() => Run(hwnd, url, start, volume, automatic, mode, deviceId)) { IsBackground = true, Name = "Prisma Media Foundation" };
        thread.SetApartmentState(ApartmentState.MTA); thread.Start();
    }
    void Run(IntPtr hwnd, string url, double start, double volume, bool automatic, int mode, string deviceId)
    {
        string fallback = automatic ? "Modo automático selecionado" : "";
        bool pcmOnly = false, preferHDMI = false, sharedOnly = false, spatial = false, multichannelPCM = false;
        int selectedTrack = -1;
        try
        {
            // Preserve spaces and non-ASCII characters for both media engines.
            if (Uri.TryCreate(url, UriKind.Absolute, out var uri) && uri.IsFile) url = uri.LocalPath;
            bool useMpv = false;
            for (int pass = automatic ? 1 : 0; pass < 2 && !closed; pass++)
            {
                IntPtr p = IntPtr.Zero; int hr = 0;
                string warning = "";
                try
                {
                    int options = pass | (pcmOnly ? 2 : 0) | (sharedOnly ? 4 : 0) | ((selectedTrack + 1) << 8);
                    hr = PR_Open(out p, hwnd, url, start, volume, useMpv ? 8 : options);
                    if (hr >= 0) hr = PR_AudioPreferences(p, mode, deviceId);
                    int cycle = 0;

                    var tracks = new Entry[0]; var outputs = new string[0]; var outputIds = new string[0];
                    int chosen = 0;
                    string sound = "", route = "", endpoint = "", pcmReason = "";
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
                                }
                                PR_Label(p, 0, 2, label, 256); sound = label.ToString();
                                PR_Label(p, 1, 2, label, 256); route = label.ToString();
                                PR_Label(p, 2, 2, label, 256); pcmReason = label.ToString();
                            }
                            latest = new Frame { data = s, ready = true, audioHoldSeconds = PR_AudioHoldSeconds(p),
                                tracks = tracks, outputs = outputs, outputIds = outputIds, fallback = fallback,
                                multichannelPCM = multichannelPCM,
                                warning = warning, chosenOutput = chosen, pcmOnly = pcmOnly, preferHDMI = preferHDMI, spatial = spatial,
                                sound = sound, route = route, endpoint = endpoint, pcmReason = pcmReason };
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
                                if (cmd.Item1 == 7) mode = (int)cmd.Item2;
                                if (cmd.Item1 == 6 && cmd.Item2 >= 0 && cmd.Item2 < outputIds.Length)
                                    deviceId = outputIds[(int)cmd.Item2];
                                int result = PR_Command(p, cmd.Item1, cmd.Item2);
                                warning = result < 0 ? "Comando indisponível · " + result.ToString("X8") : "";
                                cycle = 0;
                            }
                            if (pendingAudio >= 0)
                            {
                                // A device error may force a reopen during the switch.
                                // Restore the user's newest choice, never the previous one.
                                selectedTrack = pendingAudio;
                                int result = PR_Command(p, 5, pendingAudio);
                                warning = result < 0 ? "Faixa de áudio indisponível · " + result.ToString("X8") : "";
                                cycle = 0;
                            }
                        }
                        Thread.Sleep(80);
                    }
                }
                finally { if (p != IntPtr.Zero) PR_Close(p); }
                if (closed) return;
                uint code = unchecked((uint)hr);
                if (useMpv)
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
                bool busy = code == 0xC00D4E85 || code == 0x8889000A;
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
    }
}
