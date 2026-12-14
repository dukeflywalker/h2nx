using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.IO;
using System.Linq;
using System.Net.Sockets;
using System.Threading.Tasks;
using System.Windows.Forms;
using H2nxSetup.Core;

namespace H2nxSetup
{
    /// <summary>The one window: the disc image, where the Switch is, and the
    /// steps with how far they are and how long is left.</summary>
    class MainForm : Form
    {
        static readonly string[][] Steps =
        {
            new[] { "tools", "Setting up the build tools" },
            new[] { "update", "Getting update 1.5" },
            new[] { "disc", "Copying the game from your disc" },
            new[] { "lift", "Translating the game's code" },
            new[] { "effects", "Getting the sound effects" },
            new[] { "switch", "Building for the Switch" },
            new[] { "shaders", "Preparing graphics" },
            new[] { "copy", "Copying to your Switch" },
        };

        enum Mark { Waiting, Running, Done, Before, Failed }
        enum Outcome { None, Done, Failed }

        /// <summary>A step's mark, drawn here so it looks the same whatever fonts the PC has.</summary>
        class StepIcon : Control
        {
            Mark mark;
            public Mark Mark { get { return mark; } set { mark = value; Invalidate(); } }

            public StepIcon()
            {
                SetStyle(ControlStyles.UserPaint | ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer |
                         ControlStyles.ResizeRedraw | ControlStyles.SupportsTransparentBackColor, true);
                SetStyle(ControlStyles.Selectable, false);
                BackColor = Color.Transparent;
            }

            protected override void OnPaint(PaintEventArgs e)
            {
                var g = e.Graphics;
                g.SmoothingMode = SmoothingMode.AntiAlias;
                g.PixelOffsetMode = PixelOffsetMode.HighQuality;
                float d = Math.Min(Width, Height) - 2f, x = 1f, y = (Height - d) / 2f, w = Math.Max(1.4f, d / 9f);
                var box = new RectangleF(x, y, d, d);
                Func<float, float, PointF> at = (px, py) => new PointF(x + d * px, y + d * py);
                if (mark == Mark.Waiting)
                {
                    using (var pen = new Pen(Color.FromArgb(190, 190, 190), w)) g.DrawEllipse(pen, RectangleF.Inflate(box, -w / 2, -w / 2));
                    return;
                }
                if (mark == Mark.Before)
                {
                    using (var pen = new Pen(Color.FromArgb(150, 150, 150), w) { StartCap = LineCap.Round, EndCap = LineCap.Round, LineJoin = LineJoin.Round })
                        g.DrawLines(pen, new[] { at(0.26f, 0.53f), at(0.43f, 0.70f), at(0.75f, 0.33f) });
                    return;
                }
                var fill = mark == Mark.Done ? Good : mark == Mark.Failed ? Bad : Color.FromArgb(0, 103, 192);
                using (var b = new SolidBrush(fill)) g.FillEllipse(b, box);
                using (var pen = new Pen(Color.White, w) { StartCap = LineCap.Round, EndCap = LineCap.Round, LineJoin = LineJoin.Round })
                using (var white = new SolidBrush(Color.White))
                {
                    if (mark == Mark.Done) g.DrawLines(pen, new[] { at(0.27f, 0.53f), at(0.43f, 0.69f), at(0.74f, 0.34f) });
                    else if (mark == Mark.Failed)
                    {
                        g.DrawLine(pen, at(0.33f, 0.33f), at(0.67f, 0.67f));
                        g.DrawLine(pen, at(0.67f, 0.33f), at(0.33f, 0.67f));
                    }
                    else g.FillPolygon(white, new[] { at(0.38f, 0.28f), at(0.74f, 0.5f), at(0.38f, 0.72f) });
                }
            }
        }

        static readonly Color Good = Color.FromArgb(16, 124, 16), Bad = Color.FromArgb(196, 43, 28);
        static readonly Color Soft = SystemColors.GrayText, Ink = SystemColors.ControlText;

        readonly float scale;
        readonly Font bold, big;

        readonly TextBox discBox = new TextBox();
        readonly Button browse = new Button { Text = "Browse…" };
        readonly RadioButton sdRadio = new RadioButton { Text = "SD card or USB cable", Checked = true };
        readonly ComboBox drives = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList };
        readonly RadioButton wifiRadio = new RadioButton { Text = "Wi-Fi" };
        readonly TextBox address = new TextBox();
        readonly Label hint = new Label();
        readonly StepIcon[] stepIcons = new StepIcon[Steps.Length];
        readonly Label[] stepLabels = new Label[Steps.Length], stepTimes = new Label[Steps.Length];
        readonly Mark[] marks = new Mark[Steps.Length];
        readonly ProgressBar bar = new ProgressBar { Minimum = 0, Maximum = 1000, Style = ProgressBarStyle.Continuous };
        readonly Label headline = new Label();
        readonly Label percentLabel = new Label();
        readonly Label detail = new Label();
        readonly LinkLabel showLog = new LinkLabel { Text = "Show the log" };
        readonly Button action = new Button { Text = "Install" };
        readonly Timer timer = new Timer { Interval = 500 };
        readonly Stopwatch clock = new Stopwatch();

        TableLayoutPanel grid;      // everything in the window, top to bottom
        Installer installer;
        SwitchTarget target;
        Eta eta;
        EtaText etaText;
        bool busy;
        Outcome outcome;
        int current = -1;
        string note;          // said at the end ("@@note")

        int S(int px) { return (int)Math.Round(px * scale); }
        double Now { get { return clock.Elapsed.TotalSeconds; } }
        static string SettingsPath { get { return Path.Combine(Installer.Home, "setup.ini"); } }

        static TableLayoutPanel Row(params ColumnStyle[] columns)
        {
            var row = new TableLayoutPanel
            {
                ColumnCount = columns.Length, AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink,
                Anchor = AnchorStyles.Left | AnchorStyles.Right, Margin = Padding.Empty,
            };
            foreach (var c in columns) row.ColumnStyles.Add(c);
            return row;
        }

        static ColumnStyle Rest() { return new ColumnStyle(SizeType.Percent, 100); }
        static ColumnStyle Fit() { return new ColumnStyle(SizeType.AutoSize); }

        public MainForm()
        {
            Text = "h2nx Setup";
            Font = SystemFonts.MessageBoxFont;
            using (var g = Graphics.FromHwnd(IntPtr.Zero)) scale = g.DpiX / 96f;
            bold = new Font(Font, FontStyle.Bold);
            big = new Font(Font.FontFamily, Font.SizeInPoints * 1.35f);
            AutoScaleMode = AutoScaleMode.None;
            FormBorderStyle = FormBorderStyle.FixedSingle;
            MaximizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            BackColor = SystemColors.Window;
            AutoSize = true;
            AutoSizeMode = AutoSizeMode.GrowAndShrink;
            Padding = new Padding(S(22), S(12), S(22), S(12));
            try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }

            int width = S(540), line = Font.Height;
            grid = new TableLayoutPanel
            {
                ColumnCount = 1, AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, Dock = DockStyle.Fill,
            };
            grid.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, width));
            Controls.Add(grid);
            Func<string, Label> heading = t => new Label
            {
                Text = t, AutoSize = true, Font = bold, Margin = new Padding(0, S(9), 0, S(3)),
            };

            grid.Controls.Add(new Label { Text = "Halo 2 for your Switch", AutoSize = true, Font = big, Margin = Padding.Empty });
            grid.Controls.Add(new Label
            {
                Text = "Builds h2nx from your own Halo 2 disc and puts it on your Switch.",
                AutoSize = true, ForeColor = Soft, Margin = new Padding(S(2), S(2), 0, 0),
            });

            grid.Controls.Add(heading("Your Halo 2 disc image"));
            var discRow = Row(Rest(), Fit());
            discBox.Anchor = AnchorStyles.Left | AnchorStyles.Right;
            discBox.Margin = new Padding(0, 0, S(8), 0);
            browse.AutoSize = true;
            browse.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            browse.Padding = new Padding(S(10), S(1), S(10), S(1));
            browse.Margin = Padding.Empty;
            discRow.Controls.Add(discBox, 0, 0);
            discRow.Controls.Add(browse, 1, 0);
            grid.Controls.Add(discRow);

            grid.Controls.Add(heading("Your Switch"));
            foreach (var pair in new[] { new Control[] { sdRadio, drives }, new Control[] { wifiRadio, address } })
            {
                var row = Row(new ColumnStyle(SizeType.Absolute, S(190)), Rest());
                pair[0].AutoSize = true;
                pair[0].Anchor = AnchorStyles.Left;
                pair[0].Margin = Padding.Empty;
                pair[1].Anchor = AnchorStyles.Left | AnchorStyles.Right;
                pair[1].Margin = new Padding(0, S(3), 0, S(3));
                row.Controls.Add(pair[0], 0, 0);
                row.Controls.Add(pair[1], 1, 0);
                grid.Controls.Add(row);
            }
            hint.AutoSize = true;
            hint.MaximumSize = new Size(width, 0);
            hint.MinimumSize = new Size(0, line * 2 + 2);
            hint.ForeColor = Soft;
            hint.Margin = new Padding(0, S(4), 0, 0);
            grid.Controls.Add(hint);

            grid.Controls.Add(new Panel
            {
                Height = 1, Width = width, Anchor = AnchorStyles.Left | AnchorStyles.Right,
                BackColor = Color.FromArgb(218, 218, 218), Margin = new Padding(0, S(8), 0, S(6)),
            });

            var stepsTable = Row(new ColumnStyle(SizeType.Absolute, S(24)), Rest(), Fit());
            for (int i = 0; i < Steps.Length; i++)
            {
                var pad = new Padding(0, S(1), 0, S(1));
                stepIcons[i] = new StepIcon { Size = new Size(S(16), S(16)), Anchor = AnchorStyles.Left, Margin = pad };
                stepLabels[i] = new Label { AutoSize = true, Anchor = AnchorStyles.Left, Margin = pad };
                stepTimes[i] = new Label { AutoSize = true, Anchor = AnchorStyles.Right, Margin = pad, ForeColor = Soft };
                stepsTable.Controls.Add(stepIcons[i], 0, i);
                stepsTable.Controls.Add(stepLabels[i], 1, i);
                stepsTable.Controls.Add(stepTimes[i], 2, i);
                Show(i, Mark.Waiting, null);
            }
            grid.Controls.Add(stepsTable);

            bar.Height = S(14);
            bar.Width = width;
            bar.Anchor = AnchorStyles.Left | AnchorStyles.Right;
            bar.Margin = new Padding(0, S(8), 0, S(6));
            grid.Controls.Add(bar);

            var status = new TableLayoutPanel
            {
                ColumnCount = 1, AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, Margin = Padding.Empty,
                Anchor = AnchorStyles.Left | AnchorStyles.Right, MinimumSize = new Size(width, line * 3 + S(5)),
            };
            status.ColumnStyles.Add(Rest());
            var statusRow = Row(Rest(), Fit());
            headline.AutoSize = true;
            headline.Anchor = AnchorStyles.Left;
            headline.MaximumSize = new Size(width - S(60), 0);
            headline.MinimumSize = new Size(0, line);
            headline.Margin = Padding.Empty;
            percentLabel.AutoSize = true;
            percentLabel.Anchor = AnchorStyles.Top | AnchorStyles.Right;
            percentLabel.ForeColor = Soft;
            percentLabel.Margin = Padding.Empty;
            statusRow.Controls.Add(headline, 0, 0);
            statusRow.Controls.Add(percentLabel, 1, 0);
            status.Controls.Add(statusRow);

            detail.AutoSize = true;
            detail.MaximumSize = new Size(width, 0);
            detail.MinimumSize = new Size(0, line);
            detail.ForeColor = Soft;
            detail.Margin = new Padding(0, S(3), 0, 0);
            status.Controls.Add(detail);
            grid.Controls.Add(status);

            var bottom = Row(Rest(), Fit());
            bottom.Margin = new Padding(0, S(4), 0, 0);
            showLog.AutoSize = true;
            showLog.Anchor = AnchorStyles.Left;
            showLog.Margin = Padding.Empty;
            showLog.Visible = File.Exists(Installer.LogPath);
            action.AutoSize = true;
            action.AutoSizeMode = AutoSizeMode.GrowAndShrink;
            action.Padding = new Padding(S(22), S(3), S(22), S(3));
            action.Margin = Padding.Empty;
            action.Anchor = AnchorStyles.Right;
            bottom.Controls.Add(showLog, 0, 0);
            bottom.Controls.Add(action, 1, 0);
            grid.Controls.Add(bottom);
            AcceptButton = action;

            browse.Click += (s, e) => PickDisc();
            drives.DropDown += (s, e) => FillDrives();
            // Each option sits in its own row, and Windows only links option buttons
            // that share a parent: so choosing one clears the other here.
            sdRadio.CheckedChanged += (s, e) => { if (sdRadio.Checked) wifiRadio.Checked = false; ShowHint(); if (idle) Idle(); };
            wifiRadio.CheckedChanged += (s, e) => { if (wifiRadio.Checked) sdRadio.Checked = false; ShowHint(); if (idle) Idle(); };
            drives.SelectionChangeCommitted += (s, e) =>
            {
                sdRadio.Checked = true;
                var item = drives.SelectedItem as DriveItem;
                if (item != null) wanted = item.Letter;
            };
            address.TextChanged += (s, e) => { if (address.Focused) wifiRadio.Checked = true; };
            address.Enter += (s, e) => wifiRadio.Checked = true;
            action.Click += async (s, e) => await ActionPressed();
            showLog.LinkClicked += (s, e) =>
            {
                try { if (File.Exists(Installer.LogPath)) Process.Start("notepad.exe", "\"" + Installer.LogPath + "\""); } catch { }
            };
            timer.Tick += (s, e) => Tick();
            FormClosing += OnClosing;

            FillDrives();
            Recall();
            ShowHint();
            Idle();
            ActiveControl = action;
        }

        // ---- what was chosen -------------------------------------------------

        void PickDisc()
        {
            using (var d = new OpenFileDialog
            {
                Title = "Your Halo 2 disc image",
                Filter = "Disc images (*.iso, *.xiso)|*.iso;*.xiso|All files|*.*",
            })
            {
                try
                {
                    var now = discBox.Text.Trim().Trim('"');
                    if (now.Length > 0 && Directory.Exists(Path.GetDirectoryName(now))) d.InitialDirectory = Path.GetDirectoryName(now);
                }
                catch (ArgumentException) { }
                if (d.ShowDialog(this) == DialogResult.OK) discBox.Text = d.FileName;
            }
        }

        class DriveItem
        {
            public char Letter;
            public string Label;
            public bool SwitchCard, Removable;
            public override string ToString() { return Label; }
        }

        char wanted;      // the drive the player picked: when it comes back, it is picked again

        /// <summary>The drives a Switch's SD card can be: removable ones (a card
        /// reader, or the Switch on a USB cable in Hekate's USB mode), and a
        /// drive built into the PC only when it plainly is a Switch's card
        /// (some card readers show their cards that way). Cards come first.</summary>
        void FillDrives()
        {
            var system = Path.GetPathRoot(Environment.GetFolderPath(Environment.SpecialFolder.Windows));
            var found = new List<DriveItem>();
            foreach (var d in DriveInfo.GetDrives())
            {
                try
                {
                    if (d.DriveType != DriveType.Removable && d.DriveType != DriveType.Fixed) continue;
                    if (!d.IsReady || string.Equals(d.Name, system, StringComparison.OrdinalIgnoreCase)) continue;
                    int marks = 0;
                    try { marks = Looks.SwitchCardMarks(Directory.GetDirectories(d.Name).Select(Path.GetFileName)); }
                    catch (IOException) { }
                    catch (UnauthorizedAccessException) { }
                    bool removable = d.DriveType == DriveType.Removable, card = marks > 0;
                    if (!removable && marks < 2) continue;
                    string label = d.Name.TrimEnd('\\') + "  " + (d.VolumeLabel.Length > 0 ? d.VolumeLabel + ", " : "") +
                                   Math.Max(1, d.TotalSize / 1000000000) + " GB" + (card ? "  (Switch SD card)" : "");
                    found.Add(new DriveItem { Letter = char.ToUpperInvariant(d.Name[0]), Label = label, SwitchCard = card, Removable = removable });
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            found = found.OrderBy(i => i.Removable ? (i.SwitchCard ? 0 : 1) : 2).ThenBy(i => i.Letter).ToList();
            drives.Items.Clear();
            foreach (var f in found) drives.Items.Add(f);
            if (found.Count == 0)
            {
                drives.Items.Add("Not found yet");
                drives.SelectedIndex = 0;
                return;
            }
            drives.SelectedItem = found.FirstOrDefault(i => i.Letter == wanted) ?? found[0];
        }

        const int WmDeviceChange = 0x0219;

        protected override void WndProc(ref Message m)
        {
            base.WndProc(ref m);
            // a card or cable put in or taken out: the list follows
            if (m.Msg == WmDeviceChange && !busy && IsHandleCreated)
                try { BeginInvoke((Action)FillDrives); } catch (InvalidOperationException) { }
        }

        void ShowHint()
        {
            hint.Text = wifiRadio.Checked
                ? "Open the FTP screen of Sphaira or ftpd on your Switch and type its address, like " +
                  "192.168.0.123:5000. The first copy takes about 10 minutes this way."
                : "Put the Switch's SD card in this PC's card reader. Or use a USB cable: start the Switch in Hekate " +
                  "and pick Tools, USB Tools, SD Card.";
        }

        void Recall()
        {
            try
            {
                if (!File.Exists(SettingsPath)) return;
                var d = Remembered.Parse(File.ReadAllText(SettingsPath));
                string v;
                if (d.TryGetValue("disc", out v) && File.Exists(v)) discBox.Text = v;
                if (d.TryGetValue("address", out v)) address.Text = v;
                if (d.TryGetValue("drive", out v) && v.Length > 0)
                {
                    wanted = char.ToUpperInvariant(v[0]);
                    var item = drives.Items.OfType<DriveItem>().FirstOrDefault(i => i.Letter == wanted);
                    if (item != null) drives.SelectedItem = item;
                }
                if (d.TryGetValue("target", out v) && v == "wifi") wifiRadio.Checked = true;
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }

        void Remember(string disc)
        {
            try
            {
                Directory.CreateDirectory(Installer.Home);
                var item = drives.SelectedItem as DriveItem;
                File.WriteAllText(SettingsPath, Remembered.Format(new Dictionary<string, string>
                {
                    { "disc", disc },
                    { "target", wifiRadio.Checked ? "wifi" : "sd" },
                    { "drive", item == null ? "" : item.Letter.ToString() },
                    { "address", address.Text.Trim() },
                }));
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }

        /// <summary>Where the game goes, looked at before the long work starts.</summary>
        SwitchTarget ReadTarget()
        {
            if (wifiRadio.Checked)
            {
                if (address.Text.Trim().Length == 0)
                    throw new UserFacingException("Type the address your Switch's FTP screen shows, like 192.168.0.123:5000.");
                return SwitchTarget.Parse(address.Text);
            }
            var item = drives.SelectedItem as DriveItem;
            if (item == null)
                throw new UserFacingException("Put your Switch's SD card in this PC's card reader (or connect the Switch by USB), then pick it.");
            const long GB = 1L << 30;
            long free;
            bool hasGame;
            try
            {
                var d = new DriveInfo(item.Letter + ":");
                if (!d.IsReady) throw new IOException();
                free = d.AvailableFreeSpace;
                hasGame = Directory.Exists(item.Letter + @":\switch\h2nx\game");
            }
            catch (IOException)
            {
                throw new UserFacingException("Drive " + item.Letter + ": isn't there any more. Put the card back in and pick it again.");
            }
            // the same rule as the build's own check (scripts/setup-run.sh)
            long need = hasGame ? 1 : 5;
            if (free / GB < need)
                throw new UserFacingException("The SD card needs " + need + " GB free for the game; it has " + free / GB + " GB.");
            return SwitchTarget.Parse(item.Letter + ":");
        }

        static async Task<bool> Reachable(string host, int port)
        {
            try
            {
                using (var c = new TcpClient())
                {
                    var connect = c.ConnectAsync(host, port);
                    if (await Task.WhenAny(connect, Task.Delay(5000)) != connect)
                    {
                        var seen = connect.ContinueWith(t => t.Exception);
                        return false;
                    }
                    await connect;
                    return c.Connected;
                }
            }
            catch (Exception) { return false; }
        }

        // ---- the steps ----------------------------------------------------------

        void Show(int i, Mark m, string time)
        {
            marks[i] = m;
            stepIcons[i].Mark = m;
            stepLabels[i].Text = Steps[i][1];
            stepLabels[i].Font = m == Mark.Running ? bold : Font;
            stepLabels[i].ForeColor = m == Mark.Waiting || m == Mark.Before ? Soft : m == Mark.Failed ? Bad : Ink;
            stepTimes[i].Text = time ?? "";
        }

        void StartStep(string id)
        {
            int at = Array.FindIndex(Steps, s => s[0] == id);
            if (at < 0 || at == current) return;
            eta.Start(id, Now);
            for (int i = 0; i < at; i++)
            {
                if (marks[i] == Mark.Running) Show(i, Mark.Done, EtaText.Took(eta.StepSeconds(Steps[i][0], Now)));
                else if (marks[i] == Mark.Waiting) Show(i, Mark.Before, "done before");
            }
            Show(at, Mark.Running, "");
            current = at;
            detail.Text = "";
        }

        void OnProgress(ProgressEvent ev)
        {
            if (!busy || outcome != Outcome.None) return;
            switch (ev.Kind)
            {
                case ProgressKind.Step: StartStep(ev.Id); break;
                case ProgressKind.Percent: eta.Percent(ev.Value, Now); break;
                case ProgressKind.Detail: detail.Text = ev.Text; break;
                case ProgressKind.Note: note = ev.Text; break;
                case ProgressKind.Plan:
                    eta.Plan(ev.Text.Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries));
                    // the steps the build leaves out when their work is done already
                    foreach (var id in new[] { "disc", "lift", "effects" })
                    {
                        int i = Array.FindIndex(Steps, s => s[0] == id);
                        if (marks[i] == Mark.Waiting && !eta.IsWorking(id)) Show(i, Mark.Before, "done before");
                    }
                    break;
                case ProgressKind.Error: Fail(ev.Text); break;
                case ProgressKind.Done: Finish(); break;
            }
        }

        void Tick()
        {
            if (eta == null || outcome != Outcome.None) return;
            double f = eta.Fraction(Now);
            int pct = (int)(f * 100);
            bar.Value = (int)(f * 1000);
            percentLabel.Text = pct + "%";
            headline.Text = etaText.Next(eta.SecondsLeft(Now));
            Text = pct + "% - h2nx Setup";
            if (current >= 0) stepTimes[current].Text = EtaText.Took(eta.StepSeconds(Steps[current][0], Now));
            Taskbar.Set(Handle, Taskbar.Normal, f);
        }

        // ---- start, stop, the end -------------------------------------------------

        bool idle;        // the line under the bar is the "Ready" one

        void Idle()
        {
            idle = true;
            headline.ForeColor = Ink;
            if (Installer.BuiltBefore)
            {
                headline.Text = "Ready. An update takes a few minutes.";
                detail.Text = "";
            }
            else
            {
                // the same estimate the install starts with, for this PC
                var guess = new Eta(Installer.Jobs(), wifiRadio.Checked, true);
                guess.Start("tools", 0);
                int minutes = Math.Max(10, (int)Math.Round(guess.SecondsLeft(0) / 300.0) * 5);
                headline.Text = "Ready. The first install takes about " + minutes + " minutes on this PC.";
                detail.Text = "You can leave it running: it tells you when it's done.";
            }
            percentLabel.Text = "";
        }

        void Problem(string text)
        {
            idle = false;
            headline.ForeColor = Bad;
            headline.Text = text;
            percentLabel.Text = "";
            detail.Text = "";
        }

        void SetBusy(bool on)
        {
            busy = on;
            foreach (Control c in new Control[] { discBox, browse, sdRadio, drives, wifiRadio, address }) c.Enabled = !on;
            action.Text = on ? "Stop" : outcome == Outcome.Done ? "Close" : outcome == Outcome.Failed ? "Try again" : "Install";
        }

        async Task ActionPressed()
        {
            if (busy)
            {
                if (clock.ElapsedMilliseconds < 800) return;      // the second click of a double click on Install
                await StopPressed();
                return;
            }
            if (outcome == Outcome.Done) { Close(); return; }

            string disc = discBox.Text.Trim().Trim('"');
            try
            {
                if (disc.Length == 0) throw new UserFacingException("Pick your Halo 2 disc image first (Browse).");
                if (!File.Exists(disc)) throw new UserFacingException("That disc image isn't there. Pick it again with Browse.");
                PathMap.ToWsl(disc);
                // the build's Linux sees this PC's own drives, not USB sticks, cards or network drives
                var root = Path.GetPathRoot(Path.GetFullPath(disc));
                var kind = new DriveInfo(root).DriveType;
                if (kind == DriveType.Removable || kind == DriveType.Network || kind == DriveType.CDRom)
                    throw new UserFacingException("Your disc image is on a USB stick, a card or a network drive (" + root.TrimEnd('\\') +
                                                  "). Copy it to this PC first, for example to Downloads, then pick it again.");
                target = ReadTarget();
            }
            catch (UserFacingException e)
            {
                Problem(e.Message);
                return;
            }
            catch (Exception e) when (e is IOException || e is UnauthorizedAccessException || e is ArgumentException)
            {
                Problem("Couldn't look at that file or drive: " + e.Message);
                return;
            }
            bool xbox = true;
            try { using (var f = File.OpenRead(disc)) xbox = Looks.LikeXboxDisc(f); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
            if (!xbox && MessageBox.Show(this, Path.GetFileName(disc) + " doesn't look like an Xbox disc image (.iso or .xiso).\n\nUse it anyway?",
                    "h2nx Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes)
                return;

            outcome = Outcome.None;
            idle = false;
            SetBusy(true);
            action.Enabled = false;
            headline.ForeColor = Ink;
            if (target.Kind == SwitchTargetKind.Ftp)
            {
                headline.Text = "Looking for your Switch…";
                percentLabel.Text = detail.Text = "";
                if (!await Reachable(target.Host, target.Port))
                {
                    SetBusy(false);
                    action.Enabled = true;
                    Problem("Can't reach your Switch at " + target.Host + ":" + target.Port + ". Open the FTP screen of Sphaira " +
                            "or ftpd on the Switch, check the address, and try again.");
                    return;
                }
            }
            Remember(disc);

            note = null;
            current = -1;
            for (int i = 0; i < Steps.Length; i++) Show(i, Mark.Waiting, null);
            eta = new Eta(Installer.Jobs(), target.Kind == SwitchTargetKind.Ftp, !Installer.BuiltBefore);
            etaText = new EtaText();
            clock.Restart();
            bar.Value = 0;
            StartStep("tools");
            detail.Text = "Starting";
            showLog.Visible = true;
            action.Enabled = true;
            Tick();
            timer.Start();

            installer = new Installer();
            var run = installer;
            installer.Progress += ev => Post(() => { if (run == installer) OnProgress(ev); });
            installer.Status += t => Post(() => { if (run == installer && busy && outcome == Outcome.None) detail.Text = t; });
            installer.Ask = q => (bool)Invoke((Func<bool>)(() =>
                MessageBox.Show(this, q, "h2nx Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Question) == DialogResult.Yes));
            try
            {
                await installer.RunAsync(disc, target);
                if (outcome == Outcome.None)
                {
                    if (installer.Cancelled) Stopped();
                    else Fail("The setup stopped unexpectedly. Show the log for details, or try again: the steps already done aren't repeated.");
                }
            }
            catch (RestartNeeded e)
            {
                if (IsDisposed) return;
                timer.Stop();
                headline.Text = e.Message;
                percentLabel.Text = detail.Text = "";
                Taskbar.Set(Handle, Taskbar.None, 0);
                Text = "h2nx Setup";
                outcome = Outcome.Done;      // the button closes the window
            }
            catch (UserFacingException e) { Fail(e.Message); }
            catch (Exception e)
            {
                try { File.AppendAllText(Installer.LogPath, e + Environment.NewLine); } catch { }
                Fail("Something went wrong: " + e.Message + " Show the log for details.");
            }
            finally
            {
                if (!IsDisposed)      // not when the window was closed meanwhile
                {
                    timer.Stop();
                    SetBusy(false);
                    action.Enabled = true;
                }
            }
        }

        void Post(Action a)
        {
            try { if (IsHandleCreated && !IsDisposed) BeginInvoke(a); }
            catch (InvalidOperationException) { }
        }

        void Finish()
        {
            if (IsDisposed) return;
            timer.Stop();
            eta.Done(Now);
            for (int i = 0; i < Steps.Length; i++)
            {
                if (marks[i] == Mark.Running) Show(i, Mark.Done, EtaText.Took(eta.StepSeconds(Steps[i][0], Now)));
                else if (marks[i] == Mark.Waiting) Show(i, Mark.Before, "done before");
            }
            current = -1;
            outcome = Outcome.Done;
            bar.Value = bar.Maximum;
            percentLabel.Text = "100%";
            headline.ForeColor = Good;
            headline.Text = "Done. Start h2nx from the Homebrew Menu on your Switch.";
            // two lines at most, so the window keeps its height
            detail.Text = ((note == null ? "It took " + EtaText.Took(Now) + "." : "") +
                           (target.Kind == SwitchTargetKind.SdCard ? " Eject the card in Windows before you take it out." : "") +
                           (note != null ? " " + note : "")).Trim();
            Text = "h2nx Setup";
            action.Text = "Close";
            Taskbar.Set(Handle, Taskbar.None, 0);
            if (ActiveForm != this) Taskbar.Flash(Handle);
            try { System.Media.SystemSounds.Asterisk.Play(); } catch { }
        }

        void Fail(string text)
        {
            if (outcome != Outcome.None || IsDisposed) return;
            timer.Stop();
            outcome = Outcome.Failed;
            if (current >= 0) Show(current, Mark.Failed, EtaText.Took(eta.StepSeconds(Steps[current][0], Now)));
            Problem(text);
            Text = "h2nx Setup";
            action.Text = "Try again";
            Taskbar.Set(Handle, Taskbar.Error, Math.Max(0.02, bar.Value / 1000.0));
        }

        void Stopped()
        {
            if (IsDisposed) return;
            timer.Stop();
            if (current >= 0) Show(current, Mark.Waiting, null);
            current = -1;
            headline.ForeColor = Ink;
            headline.Text = "Stopped.";
            percentLabel.Text = "";
            detail.Text = "Press Install to go on: the steps already done aren't repeated.";
            Text = "h2nx Setup";
            Taskbar.Set(Handle, Taskbar.None, 0);
        }

        bool ConfirmStop()
        {
            return MessageBox.Show(this, "Stop the setup? You can start it again later: the steps already done aren't repeated.",
                    "h2nx Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) == DialogResult.Yes;
        }

        async Task StopPressed()
        {
            if (!ConfirmStop() || !busy || installer == null) return;      // it may have ended while the question was up
            action.Enabled = false;
            detail.Text = "Stopping";
            var run = installer;
            await Task.Run(() => run.Cancel());      // stopping the build's Linux can take a few seconds
        }

        void OnClosing(object sender, FormClosingEventArgs e)
        {
            if (!busy || installer == null) return;
            if (!ConfirmStop()) { e.Cancel = true; return; }
            if (!busy || installer == null) return;
            Hide();
            installer.Cancel();      // before the window goes: the build must not be left running
        }

        // On a screen too short for the whole window, it gets a scroll bar
        // instead of a button that can't be reached.
        protected override void OnLoad(EventArgs e)
        {
            base.OnLoad(e);
            var area = Screen.FromControl(this).WorkingArea;
            if (Height <= area.Height) return;
            int width = Width;
            AutoSize = false;
            grid.Dock = DockStyle.None;
            grid.Location = new Point(Padding.Left, Padding.Top);
            AutoScrollMargin = new Size(0, Padding.Bottom);
            AutoScroll = true;
            Size = new Size(width + SystemInformation.VerticalScrollBarWidth, area.Height);
            Location = new Point(Math.Max(area.Left, area.Left + (area.Width - Width) / 2), area.Top);
        }
    }
}
