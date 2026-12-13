using System;

namespace H2nxSetup.Core
{
    /// <summary>Windows paths as WSL sees them.</summary>
    public static class PathMap
    {
        /// <summary>C:\A B\h.iso -> /mnt/c/A B/h.iso. Network shares can't be read there.</summary>
        public static string ToWsl(string windowsPath)
        {
            var p = (windowsPath ?? "").Trim().Replace('/', '\\');
            if (p.StartsWith(@"\\"))
                throw new UserFacingException(
                    "The disc image is on a network share. Please copy the disc image to a drive on this PC first.");
            if (p.Length < 3 || !char.IsLetter(p[0]) || p[1] != ':' || p[2] != '\\')
                throw new UserFacingException("Pick the disc image with Browse (a whole path, like C:\\Games\\Halo 2.iso).");
            return "/mnt/" + char.ToLowerInvariant(p[0]) + p.Substring(2).Replace('\\', '/');
        }
    }
}
