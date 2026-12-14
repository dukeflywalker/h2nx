using System;
using System.IO;
using System.Threading;
using System.Windows.Forms;

namespace H2nxSetup
{
    static class Program
    {
        [STAThread]
        static void Main()
        {
            Application.EnableVisualStyles();
            Application.SetCompatibleTextRenderingDefault(false);
            // anything unexpected: a plain message and the log, not .NET's own dialog
            Application.SetUnhandledExceptionMode(UnhandledExceptionMode.CatchException);
            Application.ThreadException += (s, e) => Unexpected(e.Exception);
            // one at a time: two would build in the same place at once
            bool first = true;
            Mutex one = null;
            try { one = new Mutex(true, "h2nx-setup-running", out first); }
            catch (UnauthorizedAccessException) { first = false; }      // open already, as another user or as administrator
            using (one)
            {
                if (!first)
                {
                    MessageBox.Show("h2nx Setup is already open.", "h2nx Setup", MessageBoxButtons.OK, MessageBoxIcon.Information);
                    return;
                }
                try { Application.Run(new MainForm()); }
                catch (Exception e) { Unexpected(e); }
            }
        }

        static bool told;

        static void Unexpected(Exception e)
        {
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(Installer.LogPath));
                File.AppendAllText(Installer.LogPath, "[unexpected] " + e + Environment.NewLine);
            }
            catch { }
            if (told) return;      // once: the log has the rest
            told = true;
            MessageBox.Show("h2nx Setup hit a problem it didn't expect:\n\n" + e.Message + "\n\nThe details are in " + Installer.LogPath,
                            "h2nx Setup", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
    }
}
