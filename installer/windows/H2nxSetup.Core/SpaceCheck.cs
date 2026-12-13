namespace H2nxSetup.Core
{
    /// <summary>Free space on the drive that holds the setup's WSL disk
    /// (%LOCALAPPDATA%). Inside WSL 2 Linux only sees its virtual disk's size.</summary>
    public static class SpaceCheck
    {
        const long GB = 1L << 30;

        /// <returns>null if there is room, else what to tell the player.</returns>
        public static string Problem(long freeBytes, bool builtBefore)
        {
            long need = builtBefore ? 3 : 20;
            if (freeBytes >= need * GB) return null;
            return string.Format("The build needs about {0} GB free on this PC's drive; there are {1} GB. " +
                                 "Free some space and try again.", need, freeBytes / GB);
        }
    }
}
