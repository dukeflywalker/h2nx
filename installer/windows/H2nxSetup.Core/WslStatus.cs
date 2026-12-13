using System;

namespace H2nxSetup.Core
{
    public enum WslState { Missing, NeedsRestart, NoVirtualization, Ready }

    /// <summary>What `wsl --status` says, in any language: error codes first, then English words.</summary>
    public static class WslStatus
    {
        /// <param name="exitCode">wsl.exe's exit code; -1 when it could not be started (no WSL at all).</param>
        public static WslState Parse(int exitCode, string output)
        {
            var o = (output ?? "").ToLowerInvariant();
            if (exitCode == 3010 || o.Contains("0x80070bc2") || o.Contains("reboot") || o.Contains("restart"))
                return WslState.NeedsRestart;
            if (o.Contains("0x80370102") || o.Contains("enablevirtualization") || o.Contains("virtualization is enabled"))
                return WslState.NoVirtualization;
            if (exitCode == 0)
                return WslState.Ready;
            return WslState.Missing;   // not installed, not enabled, or too old: `wsl --install` fixes all three
        }
    }
}
