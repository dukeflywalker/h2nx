using System.Text.RegularExpressions;

namespace H2nxSetup.Core
{
    public enum ProgressKind { Step, Percent, Error, Note, Done, Log }

    public class ProgressEvent
    {
        public ProgressKind Kind;
        public string Id;     // step name, or error code
        public int Value;     // percent
        public string Text;   // error or note sentence, or the log line
    }

    /// <summary>Reads scripts/setup-run.sh's output: "@@step NAME", "@@percent N",
    /// "@@error CODE TEXT", "@@note TEXT", "@@done"; anything else is log text
    /// (colours removed).</summary>
    public class ProgressParser
    {
        static readonly Regex Ansi = new Regex(@"\x1b\[[0-9;]*[A-Za-z]");

        public ProgressEvent Feed(string line)
        {
            line = (line ?? "").TrimEnd('\r', '\n');
            if (line.StartsWith("@@step ") && line.Length > 7)
                return new ProgressEvent { Kind = ProgressKind.Step, Id = line.Substring(7).Trim() };
            int pct;
            if (line.StartsWith("@@percent ") && int.TryParse(line.Substring(10).Trim(), out pct))
                return new ProgressEvent { Kind = ProgressKind.Percent, Value = pct < 0 ? 0 : pct > 100 ? 100 : pct };
            if (line.StartsWith("@@error "))
            {
                var rest = line.Substring(8);
                var sp = rest.IndexOf(' ');
                return new ProgressEvent
                {
                    Kind = ProgressKind.Error,
                    Id = sp < 0 ? rest : rest.Substring(0, sp),
                    Text = sp < 0 ? "" : rest.Substring(sp + 1)
                };
            }
            if (line.StartsWith("@@note ") && line.Length > 7)
                return new ProgressEvent { Kind = ProgressKind.Note, Text = line.Substring(7).Trim() };
            if (line == "@@done")
                return new ProgressEvent { Kind = ProgressKind.Done };
            return new ProgressEvent { Kind = ProgressKind.Log, Text = Ansi.Replace(line, "") };
        }
    }
}
