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
        using (var view = new Prisma.CaptionView())
        using (var font = new System.Drawing.Font("Segoe UI", 24, System.Drawing.GraphicsUnit.Pixel))
        using (var bitmap = new System.Drawing.Bitmap(640, 240)) {
            view.Font = font;
            view.Limit = bitmap.Size;
            view.Text = "Legenda padrão";
            Check(view.Region == null && view.ForeColor.ToArgb() == System.Drawing.Color.White.ToArgb(), "default style");
            view.Appearance = new Prisma.CaptionStyle { background=false, outline=true, shadow=true, color="#ffdf00" };
            view.Text = "Ação e emoção\nSegunda linha";
            view.DrawToBitmap(bitmap, view.Bounds);
            Check(view.Region != null && !view.Region.IsVisible(0,0) && view.ForeColor.G == 223, "custom style");
            view.Limit = new System.Drawing.Size(170,60);
            view.Text = "A última palavra precisa aparecer inteira";
            Check(view.Height <= 60 && view.Width <= 170 && view.Height > 40, "wrap and fit");
        }
        var breaks = Prisma.ParseCaptions("1\r00:00:01,000 --> 00:00:02,000\rUma<br />linha\\Noutra\rúltima");
        Check(breaks.Single().text == "Uma\nlinha\noutra\núltima","HTML, ASS and CR breaks");
        var original = Enumerable.Range(1,5).Select(i=>new Prisma.Cue { start=TimeSpan.FromSeconds(i),
            end=TimeSpan.FromSeconds(i+1), text="Duaslinhas\nDuaslinhas" }).ToList();
        var reference = original.Select(c=>new Prisma.Cue {start=c.start, end=c.end, text="Duas\nlinhas"}).ToList();
        reference[4] = new Prisma.Cue {start=original[4].start,end=original[4].end,text="Outra fala"};
        Check(Prisma.SuspectSpacing(original) && Prisma.RepairSpacing(original,reference)==4 &&
            original[0].text=="Duas\nlinhas" && original[4].text=="Duaslinhas\nDuaslinhas","PT-BR spacing");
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
