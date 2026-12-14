using System;
using System.IO;
using System.Linq;
using System.Text;
using H2nxSetup.Core;
using Xunit;

namespace H2nxSetup.Tests
{
    public class ParserNewLinesTests
    {
        [Fact]
        public void PlanAndDetail()
        {
            var p = new ProgressParser();
            var plan = p.Feed("@@plan tools update disc lift effects switch copy");
            Assert.Equal(ProgressKind.Plan, plan.Kind);
            Assert.Equal("tools update disc lift effects switch copy", plan.Text);
            Assert.Equal("", p.Feed("@@plan ").Text);
            Assert.Equal(ProgressKind.Plan, p.Feed("@@plan").Kind);
            Assert.Equal(ProgressKind.Log, p.Feed("@@planned").Kind);

            var d = p.Feed("@@detail Compiled 1,204 of 2,408 files\r");
            Assert.Equal(ProgressKind.Detail, d.Kind);
            Assert.Equal("Compiled 1,204 of 2,408 files", d.Text);
            Assert.Equal(ProgressKind.Log, p.Feed("@@detail").Kind);
        }
    }

    public class EtaTests
    {
        static readonly string[] All = Eta.Order;

        [Fact]
        public void FirstTimeIsLongerThanAgain()
        {
            var first = new Eta(8, false, true);
            first.Start("tools", 0);
            var again = new Eta(8, false, false);
            again.Start("tools", 0);
            Assert.InRange(first.SecondsLeft(0), 15 * 60, 25 * 60);
            Assert.InRange(again.SecondsLeft(0), 10, 90);
        }

        [Fact]
        public void FewerProcessorsTakeLonger()
        {
            var two = new Eta(2, false, true);
            var eight = new Eta(8, false, true);
            var many = new Eta(32, false, true);
            two.Start("tools", 0); eight.Start("tools", 0); many.Start("tools", 0);
            Assert.True(two.SecondsLeft(0) > eight.SecondsLeft(0) * 1.5);
            Assert.True(many.SecondsLeft(0) < eight.SecondsLeft(0));
        }

        [Fact]
        public void WifiCopyTakesLonger()
        {
            var sd = new Eta(8, false, true);
            var wifi = new Eta(8, true, true);
            sd.Start("tools", 0); wifi.Start("tools", 0);
            Assert.Equal(420, wifi.SecondsLeft(0) - sd.SecondsLeft(0), 0);
        }

        [Fact]
        public void PlanLeavesOutWhatIsDone()
        {
            var e = new Eta(8, false, true);
            e.Start("tools", 0);
            double all = e.SecondsLeft(0);
            e.Plan(new[] { "switch" });
            Assert.True(e.SecondsLeft(0) < all / 3);
            Assert.True(e.IsWorking("switch"));
            Assert.False(e.IsWorking("lift"));
            Assert.True(e.IsWorking("shaders"));     // always runs
        }

        [Fact]
        public void GoesDownAsTimePasses()
        {
            var e = new Eta(8, false, true);
            e.Start("tools", 0);
            double a = e.SecondsLeft(0), b = e.SecondsLeft(60);
            Assert.Equal(60, a - b, 0);
        }

        [Fact]
        public void AStepPastItsTimeStillHasSomeLeft()
        {
            var e = new Eta(8, false, true);
            e.Start("tools", 0);
            e.Plan(new[] { "tools" });
            // tools should take 240 s: after 1000 s it still says a little, not zero
            double left = e.SecondsLeft(1000);
            double after = 3 + 10 + 15 + 10;     // the light steps after it
            Assert.InRange(left - after, 60, 100);
        }

        [Fact]
        public void PercentSetsThePace()
        {
            var e = new Eta(8, false, true);
            e.Plan(new[] { "copy" });
            e.Start("copy", 0);
            e.Percent(50, 100);                  // half in 100 s: 100 s left
            Assert.Equal(100, e.SecondsLeft(100), 0);
            e.Percent(100, 190);
            Assert.Equal(1, e.SecondsLeft(190), 0);
        }

        [Fact]
        public void ANumberThatStandsStillCountsDown()
        {
            // the translation: its number moves only between stages, and stands still inside them
            var e = new Eta(8, false, true);
            e.Plan(new[] { "lift" });
            e.Start("lift", 0);
            e.Percent(0, 0.1);
            e.Percent(1, 0.2);
            e.Percent(48, 112);
            double after = 10 + 15 + 10;                 // the light steps that follow
            double at112 = e.SecondsLeft(112) - after;
            Assert.InRange(at112, 110, 130);             // 52% to go at 48% in 112 s
            Assert.Equal(60, at112 - (e.SecondsLeft(172) - after), 0);      // a minute later: a minute less
            Assert.InRange(e.SecondsLeft(400) - after, 2, 30);              // long past it: a little more, never zero
        }

        [Fact]
        public void ThePaceIsFromTheFirstNumberNotFromZero()
        {
            // the tools with the packages already there: the number starts at 60
            var e = new Eta(8, false, true);
            e.Plan(new[] { "tools" });
            e.Start("tools", 0);
            e.Percent(60, 1);
            e.Percent(90, 91);                           // 30% in 90 s: 10% more is 30 s
            double after = 3 + 10 + 15 + 10;
            Assert.InRange(e.SecondsLeft(91) - after, 28, 60);
        }

        [Fact]
        public void TheCopyDoesNotFollowTheInternet()
        {
            var usual = new Eta(8, true, true);
            var slow = new Eta(8, true, true);
            foreach (var e in new[] { usual, slow }) { e.Plan(All); e.Start("tools", 0); }
            usual.Start("update", 240);
            slow.Start("update", 1200);                  // a slow connection: the tools took five times as long
            // only the next download (15 s) is counted longer, not the copy to the Switch (600 s)
            Assert.InRange(slow.SecondsLeft(1200) - usual.SecondsLeft(240), 30, 80);
        }

        [Fact]
        public void EarlyPercentIsOnlyPartlyTrusted()
        {
            var e = new Eta(8, false, true);
            e.Plan(new[] { "copy" });
            e.Start("copy", 0);
            e.Percent(4, 10);                    // by pace: 240 s left; by the usual time: 170 s
            Assert.InRange(e.SecondsLeft(10), 171, 239);
        }

        [Fact]
        public void ASlowPcStretchesWhatIsLeft()
        {
            var usual = new Eta(8, false, true);
            var slow = new Eta(8, false, true);
            foreach (var e in new[] { usual, slow }) { e.Plan(All); e.Start("tools", 0); e.Start("update", 0); e.Start("disc", 0); e.Start("lift", 0); }
            double liftUsual = 140 + 150;
            usual.Start("effects", liftUsual);
            slow.Start("effects", liftUsual * 2);    // the translation took twice as long
            Assert.True(slow.SecondsLeft(liftUsual * 2) > usual.SecondsLeft(liftUsual) * 1.6);
        }

        [Fact]
        public void FractionNeverGoesBackAndEndsAtOne()
        {
            var e = new Eta(8, true, true);
            e.Start("tools", 0);
            double last = 0;
            double t = 0;
            foreach (var step in All)
            {
                e.Start(step, t);
                for (int i = 0; i < 400; i += 7)
                {
                    t += 7;
                    if (step == "copy") e.Percent(i / 4, t);
                    double f = e.Fraction(t);
                    Assert.True(f >= last, step + " " + i);
                    Assert.True(f <= 0.99);
                    last = f;
                }
                if (step == "tools") e.Plan(All);     // the plan arriving later doesn't move it back
            }
            e.Done(t);
            Assert.Equal(1, e.Fraction(t));
            Assert.Equal(0, e.SecondsLeft(t));
        }

        [Fact]
        public void TheSameStepTwiceIsOneStep()
        {
            var e = new Eta(8, false, true);
            e.Start("tools", 0);
            e.Start("tools", 30);                // bootstrap.sh, then setup-run.sh
            e.Start("update", 50);
            Assert.Equal(50, e.StepSeconds("tools", 99), 0);
            Assert.Equal(-1, e.StepSeconds("lift", 99));
            Assert.Equal(49, e.StepSeconds("update", 99), 0);
        }

        [Fact]
        public void UnknownStepsAreIgnored()
        {
            var e = new Eta(8, false, true);
            e.Percent(50, 0);
            e.Start("nonsense", 0);
            Assert.Equal(0, e.Fraction(5));
            e.Start("tools", 5);
            e.Start("nonsense", 6);
            Assert.True(e.StepSeconds("tools", 10) > 0);
        }
    }

    public class EtaTextTests
    {
        [Theory]
        [InlineData(0, "Less than a minute left")]
        [InlineData(44, "Less than a minute left")]
        [InlineData(45, "About a minute left")]
        [InlineData(89, "About a minute left")]
        [InlineData(95, "About 2 minutes left")]
        [InlineData(14 * 60 + 10, "About 14 minutes left")]
        [InlineData(23 * 60, "About 25 minutes left")]
        [InlineData(27 * 60, "About 25 minutes left")]
        [InlineData(2 * 3600, "More than an hour left")]
        public void Words(double seconds, string text)
        {
            Assert.Equal(text, new EtaText().Next(seconds));
        }

        [Fact]
        public void FollowsDownAtOnceAndUpOnlyForMore()
        {
            var t = new EtaText();
            Assert.Equal("About 10 minutes left", t.Next(600));
            Assert.Equal("About 10 minutes left", t.Next(640));     // a little more: stays
            Assert.Equal("About 9 minutes left", t.Next(550));
            Assert.Equal("About 9 minutes left", t.Next(590));
            Assert.Equal("About 12 minutes left", t.Next(720));     // a lot more: says so
        }

        [Theory]
        [InlineData(0.2, "1 s")]
        [InlineData(8, "8 s")]
        [InlineData(59, "59 s")]
        [InlineData(61, "1 min")]
        [InlineData(150, "3 min")]
        [InlineData(3900, "1 h 5 min")]
        [InlineData(-1, "")]
        public void Took(double seconds, string text)
        {
            Assert.Equal(text, EtaText.Took(seconds));
        }
    }

    public class RememberedTests
    {
        [Fact]
        public void RoundTrip()
        {
            var d = Remembered.Parse("disc=D:\\Games\\Halo 2 = best.iso\r\ntarget=wifi\r\n\r\nnonsense\r\naddress = 192.168.0.123:5000 \n=x\n");
            Assert.Equal("D:\\Games\\Halo 2 = best.iso", d["disc"]);
            Assert.Equal("wifi", d["TARGET"]);
            Assert.Equal("192.168.0.123:5000", d["address"]);
            Assert.Equal(3, d.Count);
            var again = Remembered.Parse(Remembered.Format(d));
            Assert.Equal(d.OrderBy(k => k.Key), again.OrderBy(k => k.Key));
            Assert.Empty(Remembered.Parse(null));
        }
    }

    public class LooksTests
    {
        [Fact]
        public void SwitchCard()
        {
            Assert.True(Looks.LikeSwitchCard(new[] { "DCIM", "nintendo" }));
            Assert.True(Looks.LikeSwitchCard(new[] { "switch" }));
            Assert.True(Looks.LikeSwitchCard(new[] { "Atmosphere", "bootloader" }));
            Assert.False(Looks.LikeSwitchCard(new[] { "DCIM", "Music", "switches" }));
            Assert.False(Looks.LikeSwitchCard(null));
        }

        [Fact]
        public void HowSureOfASwitchCard()
        {
            // one folder named "switch" can be anything; two of a Switch's folders is its card
            Assert.Equal(0, Looks.SwitchCardMarks(new[] { "DCIM", "Music" }));
            Assert.Equal(1, Looks.SwitchCardMarks(new[] { "Switch", "Backups" }));
            Assert.Equal(2, Looks.SwitchCardMarks(new[] { "Nintendo", "switch", "DCIM" }));
            Assert.Equal(4, Looks.SwitchCardMarks(new[] { "NINTENDO", "switch", "atmosphere", "bootloader", "switch" }));
            Assert.Equal(0, Looks.SwitchCardMarks(null));
        }

        static Stream Image(long magicAt, long length)
        {
            var s = new MemoryStream();
            s.SetLength(length);
            if (magicAt >= 0)
            {
                s.Position = magicAt;
                var m = Encoding.ASCII.GetBytes("MICROSOFT*XBOX*MEDIA");
                s.Write(m, 0, m.Length);
            }
            return s;
        }

        [Fact]
        public void XboxDisc()
        {
            Assert.True(Looks.LikeXboxDisc(Image(0x10000, 0x20000)));                       // a plain xiso
            Assert.True(Looks.LikeXboxDisc(Image(0x2080000 + 0x10000, 0x2080000 + 0x20000)));
            Assert.False(Looks.LikeXboxDisc(Image(-1, 0x20000)));                           // some other file
            Assert.False(Looks.LikeXboxDisc(Image(0x10001, 0x20000)));
            Assert.False(Looks.LikeXboxDisc(Image(-1, 100)));                               // too short to look
            Assert.False(Looks.LikeXboxDisc(Image(-1, 0)));
        }
    }
}
