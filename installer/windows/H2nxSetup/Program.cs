using System;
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
            // one at a time: two would build in the same place at once
            bool first;
            using (new Mutex(true, "h2nx-setup-running", out first))
            {
                if (!first)
                {
                    MessageBox.Show("h2nx Setup is already open.", "h2nx Setup", MessageBoxButtons.OK, MessageBoxIcon.Information);
                    return;
                }
                Application.Run(new MainForm());
            }
        }
    }
}
