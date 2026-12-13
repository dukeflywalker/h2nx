using System.Text;

namespace H2nxSetup.Core
{
    /// <summary>wsl.exe writes UTF-16 (unless WSL_UTF8=1); Linux programs write UTF-8.</summary>
    public static class WslText
    {
        public static string Decode(byte[] bytes)
        {
            if (bytes == null || bytes.Length == 0) return "";
            if (bytes.Length >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE)
                return Encoding.Unicode.GetString(bytes, 2, bytes.Length - 2);
            int zeros = 0, pairs = bytes.Length / 2;
            for (int i = 1; i < bytes.Length; i += 2) if (bytes[i] == 0) zeros++;
            if (pairs > 0 && zeros * 2 > pairs)
                return Encoding.Unicode.GetString(bytes);
            return Encoding.UTF8.GetString(bytes);
        }
    }
}
