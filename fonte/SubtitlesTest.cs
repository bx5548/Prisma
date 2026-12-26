using System;
using System.Linq;
using System.Threading;
using System.Web.Script.Serialization;

class SubtitlesTest
{
    static void Check(bool valid, string name)
    {
        if (!valid) throw new Exception(name);
    }
    static void Main(string[] args)
    {
        Check(Prisma.LookupUrl("tt0133093").EndsWith("movie/tt0133093.json"), "movie");
        Check(Prisma.LookupUrl("tt0944947:1:2").EndsWith("series/tt0944947:1:2.json"), "series");
        Check(Prisma.LookupUrl("file://a") == null && Prisma.LookupUrl("tt1234567/") == null, "id");
        Check(!Prisma.IsSubtitleUrl("http://subs5.strem.io/") && !Prisma.IsSubtitleUrl("https://subs5.strem.io.invalid/"), "origin");
        var cues = Prisma.ParseCaptions("WEBVTT\n\n01:03.000 --> 01:05.000 align:start\nVTT\n\n1\r\n00:00:01,250 --> 00:00:03,000\r\n<i>Ação</i> &amp; som\r\n\r\n00:00:02,000 --> 00:00:01,000\nignorar");
        Check(cues.Count == 2 && cues[0].text == "Ação & som" && cues[0].start.TotalSeconds == 1.25 && cues[1].end.TotalSeconds == 65, "SRT/VTT");
        Console.WriteLine("OK - IDs, origens, SRT e WebVTT");
        if (!args.Contains("--online")) return;
        var data = Prisma.FetchText(Prisma.LookupUrl("tt0133093"), CancellationToken.None).GetAwaiter().GetResult();
        var list = new JavaScriptSerializer().Deserialize<Prisma.Results>(data);
        var pt = list.subtitles.First(x=>x.lang == "pob" && Prisma.IsSubtitleUrl(x.url));
        var text = Prisma.FetchText(pt.url, CancellationToken.None).GetAwaiter().GetResult();
        var count = Prisma.ParseCaptions(text).Count;
        Check(count>0,"OpenSubtitles");
        Console.WriteLine("OK - OpenSubtitles PT-BR, " + count + " trechos reconhecidos");
    }
}
