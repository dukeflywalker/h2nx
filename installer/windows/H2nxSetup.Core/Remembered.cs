using System;
using System.Collections.Generic;
using System.Text;

namespace H2nxSetup.Core
{
    /// <summary>What the player chose last time, as "name=value" lines
    /// (%LOCALAPPDATA%\h2nx\setup.ini): the disc image and where the Switch is.</summary>
    public static class Remembered
    {
        public static Dictionary<string, string> Parse(string text)
        {
            var d = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            foreach (var raw in (text ?? "").Split('\n'))
            {
                var line = raw.Trim('\r', ' ', '\t');
                int eq = line.IndexOf('=');
                if (eq <= 0) continue;
                d[line.Substring(0, eq).Trim()] = line.Substring(eq + 1).Trim();
            }
            return d;
        }

        public static string Format(IDictionary<string, string> values)
        {
            var sb = new StringBuilder();
            foreach (var kv in values)
                if (!string.IsNullOrEmpty(kv.Value) && kv.Key.IndexOf('=') < 0)
                    sb.Append(kv.Key).Append('=').Append(kv.Value.Replace("\r", "").Replace("\n", " ")).Append("\r\n");
            return sb.ToString();
        }
    }
}
