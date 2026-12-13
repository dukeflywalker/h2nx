using System;
using System.Diagnostics;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Windows.Forms;
using H2nxSetup.Core;

namespace H2nxSetup
{
    /// <summary>The one window: disc image, where the Switch is, Install, progress.</summary>
    class MainForm : Form
    {
        static readonly string[][] Steps =
        {
            new[] { "tools", "Setting up (first time only)" },
            new[] { "update", "Getting update 1.5 from halo2-recomp" },
            new[] { "disc", "Copying your game" },
            new[] { "lift", "Translating the game's code" },
            new[] { "effects", "Getting the sound effects" },
            new[] { "switch", "Building for the Switch" },
            new[] { "shaders", "Preparing graphics" },
            new[] { "copy", "Copying to your Switch" },
        };

        readonly TextBox discBox = new TextBox { Dock = DockStyle.Fill };
        readonly Button browse = new Button { Text = "Browse…", AutoSize = true };
        readonly RadioButton sdRadio = new RadioButton { Text = "SD card in this PC", AutoSize = true, Checked = true };
        readonly ComboBox drives = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Width = 260 };
        readonly RadioButton wifiRadio = new RadioButton { Text = "Over Wi-Fi", AutoSize = true };
        readonly TextBox address = new TextBox { Width = 260 };
        readonly Button install = new Button { Text = "Install", AutoSize = true, Padding = new Padding(12, 2, 12, 2) };
        readonly Label[] stepLabels = new Label[Steps.Length];
        readonly ProgressBar bar = new ProgressBar { Dock = DockStyle.Fill, Height = 18, Visible = false };
        readonly Label status = new Label { AutoSize = true, MaximumSize = new Size(520, 0) };
        string step = "";     // the step running now
        string note;          // said again at the end (@@note)
        readonly LinkLabel showLog = new LinkLabel { Text = "Show the log", AutoSize = true, Visible = false };
        readonly Panel stepsPanel = new FlowLayoutPanel
        {
            FlowDirection = FlowDirection.TopDown, AutoSize = true, Visible = false, WrapContents = false,
        };

        Installer installer;
        bool busy;
        SwitchTarget target;

        public MainForm()
        {
            Text = "h2nx Setup";
            Font = SystemFonts.MessageBoxFont;
            AutoScaleMode = AutoScaleMode.Font;
            FormBorderStyle = FormBorderStyle.FixedSingle;
            MaximizeBox = false;
            StartPosition = FormStartPosition.CenterScreen;
            AutoSize = true;
            AutoSizeMode = AutoSizeMode.GrowAndShrink;
            Padding = new Padding(14);

            var grid = new TableLayoutPanel { ColumnCount = 1, AutoSize = true, Dock = DockStyle.Fill };
            Controls.Add(grid);
            Func<string, Label> heading = t => new Label
            {
                Text = t, AutoSize = true, Font = new Font(Font, FontStyle.Bold), Margin = new Padding(0, 10, 0, 3),
            };
            grid.Controls.Add(new Label
            {
                Text = "Builds h2nx from your own Halo 2 disc and puts it on your Switch.", AutoSize = true,
            });

            grid.Controls.Add(heading("Your Halo 2 disc image"));
            var discRow = new TableLayoutPanel { ColumnCount = 2, AutoSize = true, Width = 520 };
            discRow.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
            discRow.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
            discBox.MinimumSize = new Size(400, 0);
            discRow.Controls.Add(discBox, 0, 0);
            discRow.Controls.Add(browse, 1, 0);
            grid.Controls.Add(discRow);

            grid.Controls.Add(heading("Where's your Switch?"));
            var sdRow = new FlowLayoutPanel { AutoSize = true, WrapContents = false };
            sdRow.Controls.Add(sdRadio);
            sdRow.Controls.Add(drives);
            grid.Controls.Add(sdRow);
            var wifiRow = new FlowLayoutPanel { AutoSize = true, WrapContents = false };
            wifiRow.Controls.Add(wifiRadio);
            wifiRow.Controls.Add(address);
            grid.Controls.Add(wifiRow);
            grid.Controls.Add(new Label
            {
                Text = "For Wi-Fi, open Sphaira's or ftpd's FTP screen on your Switch and type the address it shows, " +
                       "like 192.168.0.123:5000.",
                AutoSize = true, MaximumSize = new Size(520, 0), ForeColor = SystemColors.GrayText,
                Margin = new Padding(20, 0, 0, 0),
            });

            var installRow = new FlowLayoutPanel { AutoSize = true, Dock = DockStyle.Right, Margin = new Padding(0, 12, 0, 6) };
            installRow.Controls.Add(install);
            grid.Controls.Add(installRow);

            for (int i = 0; i < Steps.Length; i++)
            {
                stepLabels[i] = new Label { AutoSize = true, Text = "○  " + Steps[i][1], ForeColor = SystemColors.GrayText };
                stepsPanel.Controls.Add(stepLabels[i]);
            }
            grid.Controls.Add(stepsPanel);
            grid.Controls.Add(bar);
            grid.Controls.Add(status);
            grid.Controls.Add(showLog);

            browse.Click += (s, e) => PickDisc();
            drives.DropDown += (s, e) => FillDrives();
            drives.SelectedIndexChanged += (s, e) => sdRadio.Checked = true;
            address.TextChanged += (s, e) => { if (address.Focused) wifiRadio.Checked = true; };
            install.Click += async (s, e) => await Install();
            showLog.LinkClicked += (s, e) =>
            {
                if (File.Exists(Installer.LogPath)) Process.Start("notepad.exe", "\"" + Installer.LogPath + "\"");
            };
            FormClosing += OnClosing;
            FillDrives();
        }

        void PickDisc()
        {
            using (var d = new OpenFileDialog
            {
                Title = "Your Halo 2 disc image",
                Filter = "Disc images (*.iso, *.xiso)|*.iso;*.xiso|All files|*.*",
            })
                if (d.ShowDialog(this) == DialogResult.OK) discBox.Text = d.FileName;
        }

        class DriveItem
        {
            public char Letter;
            public string Label;
            public override string ToString() { return Label; }
        }

        void FillDrives()
        {
            var keep = drives.SelectedItem as DriveItem;
            drives.Items.Clear();
            foreach (var d in DriveInfo.GetDrives().Where(d => d.DriveType == DriveType.Removable))
            {
                string label = d.Name.TrimEnd('\\');
                try
                {
                    if (!d.IsReady) continue;
                    label += "  " + (d.VolumeLabel.Length > 0 ? d.VolumeLabel + ", " : "") +
                             (d.TotalSize / 1000000000) + " GB";
                }
                catch (IOException) { continue; }
                drives.Items.Add(new DriveItem { Letter = d.Name[0], Label = label });
            }
            if (drives.Items.Count == 0) drives.Items.Add("(no SD card found: put it in the card reader)");
            var again = keep == null ? null : drives.Items.OfType<DriveItem>().FirstOrDefault(i => i.Letter == keep.Letter);
            drives.SelectedItem = again ?? drives.Items[0];
        }

        void SetStep(string id)
        {
            int at = Array.FindIndex(Steps, s => s[0] == id);
            if (at < 0) return;
            for (int i = 0; i < Steps.Length; i++)
            {
                var l = stepLabels[i];
                if (i < at) { l.Text = "✓  " + Steps[i][1]; l.ForeColor = SystemColors.ControlText; l.Font = Font; }
                else if (i == at) { l.Text = "►  " + Steps[i][1]; l.ForeColor = SystemColors.ControlText; l.Font = new Font(Font, FontStyle.Bold); }
                else { l.Text = "○  " + Steps[i][1]; l.ForeColor = SystemColors.GrayText; l.Font = Font; }
            }
            step = id;
            bar.Style = id == "copy" || id == "shaders" ? ProgressBarStyle.Continuous : ProgressBarStyle.Marquee;
            bar.Value = 0;
            status.ForeColor = SystemColors.ControlText;
            status.Text = id == "lift" || id == "switch" ? "This part takes a while. You can leave it running."
                        : id == "copy" || id == "shaders" ? "" : status.Text;
        }

        void OnProgress(ProgressEvent ev)
        {
            switch (ev.Kind)
            {
                case ProgressKind.Step: SetStep(ev.Id); break;
                case ProgressKind.Percent:
                    bar.Style = ProgressBarStyle.Continuous;
                    bar.Value = ev.Value;
                    status.Text = (step == "shaders" ? "Preparing graphics: " : "Copying to your Switch: ") + ev.Value + "%";
                    break;
                case ProgressKind.Note: note = ev.Text; break;
                case ProgressKind.Error: ShowError(ev.Text); break;
                case ProgressKind.Done:
                    foreach (var l in stepLabels) if (l.Text.StartsWith("►")) { l.Text = "✓" + l.Text.Substring(1); l.Font = Font; }
                    bar.Style = ProgressBarStyle.Continuous;
                    bar.Value = 100;
                    status.ForeColor = Color.DarkGreen;
                    status.Text = target.Kind == SwitchTargetKind.SdCard
                        ? "Done. Put the SD card back in your Switch and start h2nx from the Homebrew Menu."
                        : "Done. Start h2nx from the Homebrew Menu.";
                    if (note != null) status.Text += "\n\n" + note;
                    break;
            }
        }

        void ShowError(string text)
        {
            status.ForeColor = Color.Firebrick;
            status.Text = text;
            bar.Style = ProgressBarStyle.Continuous;
            bar.Value = 0;
            showLog.Visible = true;
        }

        async System.Threading.Tasks.Task Install()
        {
            try
            {
                if (discBox.Text.Trim().Length == 0) throw new UserFacingException("Pick your Halo 2 disc image first (Browse).");
                if (sdRadio.Checked)
                {
                    var d = drives.SelectedItem as DriveItem;
                    if (d == null) throw new UserFacingException("Put your Switch's SD card in this PC's card reader, then pick it.");
                    target = SwitchTarget.Parse(d.Letter + ":");
                }
                else target = SwitchTarget.Parse(address.Text);
            }
            catch (UserFacingException e)
            {
                ShowError(e.Message);
                return;
            }

            busy = true;
            foreach (Control c in new Control[] { discBox, browse, sdRadio, drives, wifiRadio, address, install }) c.Enabled = false;
            stepsPanel.Visible = bar.Visible = showLog.Visible = true;
            bar.Style = ProgressBarStyle.Marquee;
            status.ForeColor = SystemColors.ControlText;
            status.Text = "Starting…";
            installer = new Installer();
            installer.Progress += ev => BeginInvoke((Action)(() => OnProgress(ev)));
            installer.Status += t => BeginInvoke((Action)(() => { status.ForeColor = SystemColors.ControlText; status.Text = t; }));
            installer.Ask = q => (bool)Invoke((Func<bool>)(() =>
                MessageBox.Show(this, q, "h2nx Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Question) == DialogResult.Yes));
            try
            {
                await installer.RunAsync(discBox.Text.Trim(), target);
            }
            catch (UserFacingException e) { ShowError(e.Message); }
            catch (Exception e)
            {
                try { File.AppendAllText(Installer.LogPath, e + Environment.NewLine); } catch { }
                ShowError("Something went wrong: " + e.Message + " Show the log for details.");
            }
            finally
            {
                busy = false;
                foreach (Control c in new Control[] { discBox, browse, sdRadio, drives, wifiRadio, address, install }) c.Enabled = true;
                install.Text = "Install again";
            }
        }

        void OnClosing(object sender, FormClosingEventArgs e)
        {
            if (!busy) return;
            if (MessageBox.Show(this, "Stop the setup? You can run it again later: it carries on where it stopped.",
                    "h2nx Setup", MessageBoxButtons.YesNo, MessageBoxIcon.Warning) != DialogResult.Yes)
            {
                e.Cancel = true;
                return;
            }
            installer.Cancel();
        }
    }
}
