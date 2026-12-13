using System;

namespace H2nxSetup.Core
{
    public enum SwitchTargetKind { SdCard, Ftp }

    /// <summary>Where the game goes: the SD card in this PC, or the Switch's FTP server.</summary>
    public class SwitchTarget
    {
        public SwitchTargetKind Kind { get; private set; }
        public char Drive { get; private set; }
        public string Host { get; private set; }
        public int Port { get; private set; }

        public const int DefaultFtpPort = 5000;   // Sphaira's; ftpd's too

        /// <summary>"E:", "E:\", "e" (a drive), or "192.168.0.123:5000", "ftp://192.168.0.123" (an address).</summary>
        public static SwitchTarget Parse(string text)
        {
            var t = (text ?? "").Trim();
            if (t.Length == 1 && char.IsLetter(t[0]) ||
                t.Length >= 2 && t.Length <= 3 && char.IsLetter(t[0]) && t[1] == ':' && (t.Length == 2 || t[2] == '\\'))
                return new SwitchTarget { Kind = SwitchTargetKind.SdCard, Drive = char.ToUpperInvariant(t[0]) };
            if (t.StartsWith("ftp://", StringComparison.OrdinalIgnoreCase)) t = t.Substring(6);
            t = t.Trim('/');
            var host = t;
            var port = DefaultFtpPort;
            var colon = t.LastIndexOf(':');
            if (colon >= 0)
            {
                host = t.Substring(0, colon);
                if (!int.TryParse(t.Substring(colon + 1), out port) || port < 1 || port > 65535)
                    throw new UserFacingException("\"" + text.Trim() + "\" isn't a Switch address. It looks like 192.168.0.123:5000.");
            }
            if (host.Length == 0 || host.IndexOfAny(new[] { ' ', '/', '\\' }) >= 0 || host.IndexOf('.') < 0)
                throw new UserFacingException("\"" + (text ?? "").Trim() + "\" isn't a Switch address. It looks like 192.168.0.123:5000.");
            return new SwitchTarget { Kind = SwitchTargetKind.Ftp, Host = host, Port = port };
        }

        /// <summary>The options for scripts/setup-run.sh.</summary>
        public string[] SetupArgs()
        {
            return Kind == SwitchTargetKind.SdCard
                ? new[] { "--sd", Drive.ToString() }
                : new[] { "--to", Host + ":" + Port };
        }
    }
}
