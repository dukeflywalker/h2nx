using System;
using System.Linq;

namespace H2nxSetup.Core
{
    /// <summary>The wsl.exe argument lists the setup uses (join them with WinArgs.Join).</summary>
    public static class WslCommands
    {
        public static string[] Install()
        {
            return new[] { "--install", "--no-distribution" };
        }

        public static string[] Import(string distro, string dir, string tar, int version)
        {
            return new[] { "--import", distro, dir, tar, "--version", version.ToString() };
        }

        /// <summary>Runs a program in the distribution as root, without a shell: each
        /// argument arrives as it is (spaces, accents), so paths need no quoting for bash.</summary>
        public static string[] Run(string distro, params string[] argv)
        {
            return new[] { "-d", distro, "-u", "root", "-e" }.Concat(argv).ToArray();
        }

        /// <summary>Whether `wsl -l -q` (decoded with WslText) lists the distribution.</summary>
        public static bool Exists(string listOutput, string distro)
        {
            return (listOutput ?? "").Split(new[] { '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries)
                .Any(l => string.Equals(l.Trim().Trim('\0'), distro, StringComparison.OrdinalIgnoreCase));
        }
    }

    /// <summary>A Windows command line from arguments (the rules CommandLineToArgvW reads back).</summary>
    public static class WinArgs
    {
        public static string Join(params string[] args)
        {
            return string.Join(" ", args.Select(Quote));
        }

        public static string Quote(string a)
        {
            if (a.Length > 0 && a.IndexOfAny(new[] { ' ', '\t', '\n', '\v', '"' }) < 0) return a;
            var sb = new System.Text.StringBuilder("\"");
            int slashes = 0;
            foreach (var c in a)
            {
                if (c == '\\') { slashes++; continue; }
                if (c == '"') { sb.Append('\\', slashes * 2 + 1); sb.Append('"'); }
                else { sb.Append('\\', slashes); sb.Append(c); }
                slashes = 0;
            }
            sb.Append('\\', slashes * 2);
            return sb.Append('"').ToString();
        }
    }
}
