using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace H2nxSetup.Core
{
    /// <summary>Quick looks at what the player picked, before the long work starts.</summary>
    public static class Looks
    {
        /// <summary>A drive whose top folder has these names is a Switch's SD card
        /// (in a card reader, or the Switch itself on a USB cable in Hekate's USB mode).</summary>
        public static bool LikeSwitchCard(IEnumerable<string> topNames)
        {
            return SwitchCardMarks(topNames) > 0;
        }

        /// <summary>How many of a Switch card's folders are among these names. One
        /// (a folder named "switch") can be anything; two is a Switch's card.</summary>
        public static int SwitchCardMarks(IEnumerable<string> topNames)
        {
            var found = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var n in topNames ?? new string[0])
                foreach (var known in new[] { "Nintendo", "switch", "atmosphere", "bootloader" })
                    if (string.Equals(n, known, StringComparison.OrdinalIgnoreCase)) found.Add(known);
            return found.Count;
        }

        // The same test as the build's (halo2-native-tu15/installer/tu15_install.py):
        // "MICROSOFT*XBOX*MEDIA" 32 sectors into the game partition, which starts
        // at one of these places in a disc image.
        static readonly long[] Partitions = { 0, 0xFD90000, 0x18300000, 0x2080000 };
        static readonly byte[] Magic = Encoding.ASCII.GetBytes("MICROSOFT*XBOX*MEDIA");

        /// <summary>True if the file is an Xbox disc image (.iso or .xiso).</summary>
        public static bool LikeXboxDisc(Stream image)
        {
            var buf = new byte[Magic.Length];
            foreach (var at in Partitions)
            {
                long pos = at + 32 * 2048;
                if (pos + buf.Length > image.Length) continue;
                image.Position = pos;
                int got = 0, n;
                while (got < buf.Length && (n = image.Read(buf, got, buf.Length - got)) > 0) got += n;
                if (got != buf.Length) continue;
                bool same = true;
                for (int i = 0; i < buf.Length; i++) same &= buf[i] == Magic[i];
                if (same) return true;
            }
            return false;
        }
    }
}
