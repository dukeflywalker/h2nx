using System;
using System.Collections.Generic;

namespace H2nxSetup.Core
{
    /// <summary>How far the setup is and how long it has left. It starts from how
    /// long each step takes on an ordinary PC, and corrects itself by how long
    /// the steps really take on this one. Times are seconds on any clock that
    /// only goes forward.</summary>
    public class Eta
    {
        /// <summary>The setup's steps, in order (scripts/setup-run.sh).</summary>
        public static readonly string[] Order =
            { "tools", "update", "disc", "lift", "effects", "switch", "shaders", "copy" };

        // what a step's speed depends on: the internet, this PC's disk, its
        // processors, the way to the Switch. Steps of a kind correct each other.
        enum Kind { Net, Disk, Cpu, Copy }

        class Step
        {
            public Kind Kind;
            public double Heavy, Light;      // seconds, with work to do and with none
            public bool Working = true;
            public double Started = -1, Finished = -1;
            public int Percent = -1, FirstPercent = -1;
            public double PercentAt = -1, FirstAt = -1;      // when the number last moved, and first came
            public double Nominal { get { return Working ? Heavy : Light; } }
        }

        readonly Step[] steps = new Step[Order.Length];
        int current = -1;
        double begun = -1, ended = -1;
        double shown;      // the fraction never goes back

        /// <param name="jobs">files this PC compiles at once (its processors, or
        /// less with little memory)</param>
        /// <param name="wifi">the copy goes over Wi-Fi, not to an SD card</param>
        /// <param name="firstTime">nothing built on this PC yet</param>
        public Eta(int jobs, bool wifi, bool firstTime)
        {
            // work shared between processors, timed on 8: slower with fewer, a little faster with more
            double many = Math.Pow(8.0 / Math.Max(1, Math.Min(jobs, 16)), 0.9);
            steps[0] = new Step { Kind = Kind.Net, Heavy = 240, Light = 8 };
            steps[1] = new Step { Kind = Kind.Net, Heavy = 15, Light = 3 };
            steps[2] = new Step { Kind = Kind.Disk, Heavy = 75, Light = 0 };
            steps[3] = new Step { Kind = Kind.Cpu, Heavy = 140 + 150 * many, Light = 0 };
            steps[4] = new Step { Kind = Kind.Cpu, Heavy = 30 + 60 * many, Light = 0 };
            steps[5] = new Step { Kind = Kind.Cpu, Heavy = 20 + 280 * many, Light = 10 };
            steps[6] = new Step { Kind = Kind.Cpu, Heavy = 15, Light = 15 };
            steps[7] = new Step { Kind = Kind.Copy, Heavy = wifi ? 600 : 180, Light = wifi ? 25 : 10 };
            // until the build says its plan: everything the first time, later only what always runs
            for (int i = 0; i < steps.Length; i++)
                steps[i].Working = firstTime || Order[i] == "shaders";
        }

        static int Index(string step) { return Array.IndexOf(Order, step); }

        /// <summary>"@@plan": the steps with real work this time.</summary>
        public void Plan(IEnumerable<string> working)
        {
            var set = new HashSet<string>(working ?? new string[0]);
            for (int i = 0; i < steps.Length; i++)
                steps[i].Working = set.Contains(Order[i]) || Order[i] == "shaders";
        }

        /// <summary>A step begins (the one before it ends). The same step again changes nothing.</summary>
        public void Start(string step, double now)
        {
            int i = Index(step);
            if (i < 0 || i == current) return;
            if (begun < 0) begun = now;
            if (current >= 0 && steps[current].Finished < 0) steps[current].Finished = now;
            current = i;
            if (steps[i].Started < 0) steps[i].Started = now;
            steps[i].Finished = -1;
        }

        public void Percent(int percent, double now)
        {
            if (current < 0) return;
            var s = steps[current];
            percent = Math.Max(0, Math.Min(100, percent));
            if (s.FirstAt < 0) { s.FirstAt = now; s.FirstPercent = percent; }
            if (percent > s.Percent) { s.Percent = percent; s.PercentAt = now; }
        }

        /// <summary>All of it is done.</summary>
        public void Done(double now)
        {
            if (current >= 0 && steps[current].Finished < 0) steps[current].Finished = now;
            ended = now;
        }

        public bool IsWorking(string step)
        {
            int i = Index(step);
            return i >= 0 && steps[i].Working;
        }

        /// <summary>How long a step took (so far, if it is the one running); -1 if it hasn't run.</summary>
        public double StepSeconds(string step, double now)
        {
            int i = Index(step);
            if (i < 0 || steps[i].Started < 0) return -1;
            return (steps[i].Finished >= 0 ? steps[i].Finished : now) - steps[i].Started;
        }

        /// <summary>This PC against the ordinary one, from the finished steps of a kind: 2 is twice as slow.</summary>
        double Factor(Kind kind)
        {
            double took = 0, nominal = 0;
            foreach (var s in steps)
                if (s.Kind == kind && s.Finished >= 0 && s.Working && s.Heavy >= 20)
                {
                    took += s.Finished - s.Started;
                    nominal += s.Heavy;
                }
            if (nominal <= 0) return 1;
            return Math.Max(0.25, Math.Min(6, took / nominal));
        }

        /// <summary>Seconds left, by the best guess now.</summary>
        public double SecondsLeft(double now)
        {
            if (ended >= 0) return 0;
            double left = 0;
            for (int i = Math.Max(current, 0); i < steps.Length; i++)
            {
                var s = steps[i];
                double whole = s.Nominal * Factor(s.Kind);
                if (i != current || s.Finished >= 0)
                {
                    if (i > current) left += whole;
                    continue;
                }
                double spent = now - s.Started;
                // without a percent: what the step should take, and once past that, a little more
                double rest = Math.Max(whole - spent, Math.Max(0.08 * spent, 2));
                if (s.Percent >= 100) rest = 1;
                else
                {
                    // with one: by its own pace, from its first number to its newest
                    // (some steps start partway), or from the step's start if it has
                    // given only one. Trusted more the further it has come.
                    double pace = -1, trust = 0;
                    if (s.Percent > s.FirstPercent && s.PercentAt - s.FirstAt > 3)
                    {
                        pace = (100 - s.Percent) * (s.PercentAt - s.FirstAt) / (s.Percent - s.FirstPercent);
                        trust = Math.Min(1, (s.Percent - s.FirstPercent) / 40.0);
                    }
                    else if (s.Percent == s.FirstPercent && s.Percent >= 2 && s.PercentAt - s.Started > 3)
                    {
                        pace = (100 - s.Percent) * (s.PercentAt - s.Started) / s.Percent;
                        trust = Math.Min(1, s.Percent / 40.0);
                    }
                    if (pace >= 0)
                    {
                        // the number is as old as its last move: count down from there,
                        // and once past it, a little more
                        double since = now - s.PercentAt;
                        pace = Math.Max(pace - since, Math.Max(0.08 * since, 2));
                        rest = trust * pace + (1 - trust) * rest;
                    }
                }
                left += rest;
            }
            return left;
        }

        /// <summary>0 to 1, by time: what is spent of spent plus left. Never goes back,
        /// and is 1 only when done.</summary>
        public double Fraction(double now)
        {
            if (ended >= 0) return shown = 1;
            if (begun < 0) return 0;
            double spent = now - begun, left = SecondsLeft(now);
            double f = spent + left > 0 ? spent / (spent + left) : 0;
            f = Math.Min(f, 0.99);
            if (f > shown) shown = f;
            return shown;
        }
    }

    /// <summary>The time left in words, steady enough to read: it follows the
    /// estimate down at once, and up only when the estimate grows by more than
    /// a minute.</summary>
    public class EtaText
    {
        int minutes = -1;      // what is shown: 0 is "less than a minute"

        public static string Words(int minutes)
        {
            if (minutes <= 0) return "Less than a minute left";
            if (minutes == 1) return "About a minute left";
            if (minutes >= 60) return "More than an hour left";
            return "About " + minutes + " minutes left";
        }

        /// <summary>Whole minutes for a number of seconds: 0 under 45 s, by fives above 20 minutes.</summary>
        public static int Minutes(double seconds)
        {
            if (seconds < 45) return 0;
            int m = (int)Math.Floor(seconds / 60.0 + 0.5);
            if (m < 1) m = 1;
            if (m > 20) m = (int)Math.Floor(m / 5.0 + 0.5) * 5;
            return m;
        }

        public string Next(double seconds)
        {
            int m = Minutes(seconds);
            if (minutes < 0 || m < minutes || m > minutes + 1) minutes = m;
            return Words(minutes);
        }

        /// <summary>"8 s", "2 min", "1 h 5 min": how long something took.</summary>
        public static string Took(double seconds)
        {
            if (seconds < 0) return "";
            if (seconds < 59.5) return Math.Max(1, (int)Math.Floor(seconds + 0.5)) + " s";
            int m = (int)Math.Floor(seconds / 60.0 + 0.5);
            if (m < 60) return m + " min";
            return m / 60 + " h " + m % 60 + " min";
        }
    }
}
