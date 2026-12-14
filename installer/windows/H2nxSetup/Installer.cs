using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Tasks;
using H2nxSetup.Core;

namespace H2nxSetup
{
    /// <summary>Not a failure: the next thing to do is restart Windows.</summary>
    class RestartNeeded : UserFacingException
    {
        public RestartNeeded(string message) : base(message) { }
    }

    /// <summary>The setup's work: WSL, the h2nx distribution, then bootstrap.sh inside it.</summary>
    class Installer
    {
        public const string Distro = "h2nx";

        public static readonly string Home = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "h2nx");
        public static readonly string LogPath = Path.Combine(Home, "setup.log");
        static readonly string BuiltMarker = Path.Combine(Home, "built-once");

        public event Action<ProgressEvent> Progress;      // called on a worker thread
        public event Action<string> Status;               // short status line, same
        public Func<string, bool> Ask;                    // a yes/no question to the player
        Process running;
        volatile bool cancelled;
        readonly Stopwatch clock = Stopwatch.StartNew();

        public bool Cancelled { get { return cancelled; } }

        /// <summary>True if this PC has built h2nx before (the next time is an update: minutes).</summary>
        public static bool BuiltBefore { get { return File.Exists(BuiltMarker); } }

        [StructLayout(LayoutKind.Sequential)]
        class MemoryStatus
        {
            public uint Length = 64, Load;
            public ulong TotalPhys, AvailPhys, TotalPageFile, AvailPageFile, TotalVirtual, AvailVirtual, AvailExtended;
        }

        [DllImport("kernel32.dll")]
        static extern bool GlobalMemoryStatusEx([In, Out] MemoryStatus status);

        /// <summary>How many files the build compiles at once here: one for each
        /// processor, or fewer with little memory (build.sh: a job for each GB that
        /// Linux has free, and WSL gives Linux half of the PC's).</summary>
        public static int Jobs()
        {
            int jobs = Environment.ProcessorCount;
            try
            {
                var m = new MemoryStatus();
                if (GlobalMemoryStatusEx(m) && m.TotalPhys > 0)
                    jobs = Math.Min(jobs, (int)(m.TotalPhys / 2 / (1UL << 30)) - 1);
            }
            catch { }
            return Math.Max(1, jobs);
        }

        static string WslExe
        {
            get
            {
                var sys = Environment.GetFolderPath(Environment.SpecialFolder.Windows);
                var native = Path.Combine(sys, Environment.Is64BitProcess || !Environment.Is64BitOperatingSystem
                    ? "System32" : "Sysnative", "wsl.exe");
                return native;
            }
        }

        /// <summary>A line in the log, with the minutes and seconds since the setup started.</summary>
        void Log(string text)
        {
            var t = clock.Elapsed;
            var at = string.Format("[{0:00}:{1:00}] ", (int)t.TotalMinutes, t.Seconds);
            lock (this) File.AppendAllText(LogPath, at + text + Environment.NewLine, Encoding.UTF8);
        }

        void Say(string text)
        {
            Log("[setup] " + text);
            var s = Status;
            if (s != null) s(text);
        }

        /// <summary>Runs wsl.exe and waits; returns the exit code (-1: no wsl.exe) and its output.</summary>
        int Wsl(string[] args, out string output)
        {
            output = null;
            var psi = new ProcessStartInfo(WslExe, WinArgs.Join(args))
            {
                UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardOutput = true, RedirectStandardError = true,
            };
            psi.EnvironmentVariables["WSL_UTF8"] = "1";
            try
            {
                using (var p = Process.Start(psi))
                using (var ms = new MemoryStream())
                {
                    var err = p.StandardError.BaseStream;
                    var errTask = Task.Run(() => { var e = new MemoryStream(); err.CopyTo(e); return e.ToArray(); });
                    p.StandardOutput.BaseStream.CopyTo(ms);
                    p.WaitForExit();
                    output = WslText.Decode(ms.ToArray()) + WslText.Decode(errTask.Result);
                    Log("[wsl " + string.Join(" ", args) + "] exit " + p.ExitCode + ": " + output.Trim());
                    return p.ExitCode;
                }
            }
            catch (Win32Exception e)
            {
                Log("[wsl] could not start: " + e.Message);
                return -1;
            }
        }

        WslState CheckWsl()
        {
            string o;
            return WslStatus.Parse(Wsl(new[] { "--status" }, out o), o);
        }

        /// <summary>Installs WSL (Windows asks for permission). False if the player said no.</summary>
        bool InstallWsl()
        {
            Say("Installing Windows Subsystem for Linux (Windows will ask for permission)");
            var psi = new ProcessStartInfo(WslExe, WinArgs.Join(WslCommands.Install()))
            {
                UseShellExecute = true, Verb = "runas",
            };
            try
            {
                using (var p = Process.Start(psi)) p.WaitForExit();
                return true;
            }
            catch (Win32Exception e) when (e.NativeErrorCode == 1223)   // the permission prompt was declined
            {
                return false;
            }
        }

        [DllImport("kernel32.dll")]
        static extern uint SetThreadExecutionState(uint flags);
        const uint EsContinuous = 0x80000000, EsSystemRequired = 0x00000001;

        /// <summary>The whole setup. Throws UserFacingException for what the player can fix.</summary>
        public async Task RunAsync(string discPath, SwitchTarget target)
        {
            Directory.CreateDirectory(Home);
            clock.Restart();
            Log("");
            Log("==== h2nx Setup " + typeof(Installer).Assembly.GetName().Version + ", " + DateTime.Now.ToString("u") +
                ", " + Environment.ProcessorCount + " processors, " + Jobs() + " jobs");
            var disc = PathMap.ToWsl(discPath);
            if (!File.Exists(discPath)) throw new UserFacingException("Your disc image wasn't found. Pick it again with Browse.");

            // For trying the window without WSL: H2NX_SETUP_REPLAY names a file of
            // "MILLISECONDS LINE" lines, played as if the build had printed them.
            var replay = Environment.GetEnvironmentVariable("H2NX_SETUP_REPLAY");
            if (!string.IsNullOrEmpty(replay))
            {
                await Task.Run(() => Replay(replay));
                return;
            }

            var drive = new DriveInfo(Path.GetPathRoot(Home));
            var space = SpaceCheck.Problem(drive.AvailableFreeSpace, File.Exists(BuiltMarker));
            if (space != null) throw new UserFacingException(space);

            SetThreadExecutionState(EsContinuous | EsSystemRequired);   // no sleeping during the build
            try
            {
                await Task.Run(() => PrepareWsl());
                if (cancelled) return;
                await PrepareDistro();
                if (cancelled) return;
                var boot = Path.Combine(Home, "bootstrap.sh");
                using (var r = typeof(Installer).Assembly.GetManifestResourceStream("bootstrap.sh"))
                using (var f = File.Create(boot))
                    r.CopyTo(f);
                var args = new[] { "bash", PathMap.ToWsl(boot), "--disc", disc };
                await Task.Run(() => RunSetup(WslCommands.Run(Distro, Concat(args, target.SetupArgs()))));
            }
            finally
            {
                SetThreadExecutionState(EsContinuous);
            }
        }

        static string[] Concat(string[] a, string[] b)
        {
            var r = new string[a.Length + b.Length];
            a.CopyTo(r, 0);
            b.CopyTo(r, a.Length);
            return r;
        }

        int wslVersion = 2;

        void PrepareWsl()
        {
            Say("Checking Windows Subsystem for Linux");
            var state = CheckWsl();
            if (cancelled) return;
            if (state == WslState.Missing)
            {
                if (Ask != null && !Ask("h2nx Setup needs Windows Subsystem for Linux (WSL), a part of Windows. " +
                                        "Install it now?\n\nWindows will ask for permission, and may need to restart."))
                    throw new UserFacingException("h2nx Setup can't build the game without WSL.");
                if (!InstallWsl())
                    throw new UserFacingException("WSL wasn't installed: Windows asked for permission and it wasn't given.");
                state = CheckWsl();
                if (state == WslState.Missing) state = WslState.NeedsRestart;
            }
            if (state == WslState.NeedsRestart)
                throw new RestartNeeded("Windows needs to restart to finish setting up WSL. " +
                                        "Restart your PC, then open h2nx Setup again: it carries on from here.");
            if (state == WslState.NoVirtualization)
                wslVersion = 1;   // WSL 1 works without the CPU's virtualization
        }

        async Task PrepareDistro()
        {
            string list;
            Wsl(new[] { "-l", "-q" }, out list);
            if (WslCommands.Exists(list, Distro) || cancelled) return;
            Say("Downloading Debian for the build (about 30 MB, first time only)");
            var tar = Path.Combine(Home, "debian.tar");
            using (var http = RootfsDownload.NewClient())
            {
                try { await RootfsDownload.DebianTrixie(tar, http); }
                catch (Exception e) when (!(e is UserFacingException))
                {
                    Log("[download] " + e);
                    throw new UserFacingException("Couldn't download Debian from Docker Hub. " +
                                                  "Check your internet connection and try again.");
                }
            }
            if (cancelled)
            {
                try { File.Delete(tar); } catch (IOException) { }
                return;
            }
            Say("Setting up the build's Linux (first time only)");
            var dir = Path.Combine(Home, "wsl");
            Directory.CreateDirectory(dir);
            string o = null;
            var code = await Task.Run(() => Wsl(WslCommands.Import(Distro, dir, tar, wslVersion), out o));
            if (code != 0 && wslVersion == 2)
            {
                wslVersion = 1;   // e.g. virtualization is off in the BIOS
                code = await Task.Run(() => Wsl(WslCommands.Import(Distro, dir, tar, 1), out o));
            }
            File.Delete(tar);
            if (code != 0)
            {
                var s = WslStatus.Parse(code, o);
                if (s == WslState.NoVirtualization)
                    throw new UserFacingException("WSL can't start because virtualization is turned off. " +
                        "Turn on virtualization (Intel VT-x or AMD-V/SVM) in your PC's BIOS settings, then try again.");
                throw new UserFacingException("Windows couldn't set up the build's Linux. Show the log for details.");
            }
        }

        bool finished;      // the build said "@@done" or "@@error"

        /// <summary>One line of the build's output: into the log, and to the window.</summary>
        void Line(ProgressParser parser, string l, bool real)
        {
            if (l == null) return;
            Log(l);
            ProgressEvent ev;
            lock (parser) ev = parser.Feed(l);
            if (ev.Kind == ProgressKind.Done || ev.Kind == ProgressKind.Error) finished = true;
            if (ev.Kind == ProgressKind.Done && real) File.WriteAllText(BuiltMarker, DateTime.Now.ToString("u"));
            var p = Progress;
            if (p != null) p(ev);
        }

        void Replay(string file)
        {
            var parser = new ProgressParser();
            finished = false;
            foreach (var raw in File.ReadAllLines(file))
            {
                if (cancelled) return;
                var sp = raw.IndexOf(' ');
                int ms;
                if (sp <= 0 || !int.TryParse(raw.Substring(0, sp), out ms)) continue;
                for (int waited = 0; waited < ms && !cancelled; waited += 50) System.Threading.Thread.Sleep(Math.Min(50, ms - waited));
                Line(parser, raw.Substring(sp + 1), false);
            }
            if (!finished && !cancelled)
                throw new UserFacingException("The setup stopped unexpectedly. Show the log for details, " +
                                              "or try again: the steps already done aren't repeated.");
        }

        void RunSetup(string[] args)
        {
            var psi = new ProcessStartInfo(WslExe, WinArgs.Join(args))
            {
                UseShellExecute = false, CreateNoWindow = true,
                RedirectStandardOutput = true, RedirectStandardError = true,
                StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
            };
            psi.EnvironmentVariables["WSL_UTF8"] = "1";
            var parser = new ProgressParser();
            finished = false;
            Action<string> line = l => Line(parser, l, true);
            using (var proc = new Process { StartInfo = psi })
            {
                proc.OutputDataReceived += (s, e) => line(e.Data);
                proc.ErrorDataReceived += (s, e) => line(e.Data);
                running = proc;
                proc.Start();
                proc.BeginOutputReadLine();
                proc.BeginErrorReadLine();
                proc.WaitForExit();
                running = null;
            }
            if (!finished && !cancelled)
                throw new UserFacingException("The setup stopped unexpectedly. Show the log for details, " +
                                              "or try again: the steps already done aren't repeated.");
        }

        /// <summary>Stops the setup; running it again carries on.</summary>
        public void Cancel()
        {
            cancelled = true;
            string o;
            try { Wsl(new[] { "--terminate", Distro }, out o); } catch { }
            try { if (running != null && !running.HasExited) running.Kill(); } catch { }
        }
    }
}
