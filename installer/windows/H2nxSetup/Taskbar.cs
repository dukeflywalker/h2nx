using System;
using System.Runtime.InteropServices;

namespace H2nxSetup
{
    /// <summary>The progress shown on the window's taskbar button, and its flash
    /// when the setup is done. Never throws: without it the setup works the same.</summary>
    static class Taskbar
    {
        // ITaskbarList3 (shobjidl.h): the methods up to the two used here, in order
        [ComImport, Guid("ea1afb91-9e28-4b86-90e9-9e9f8a5eefaf"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface ITaskbarList3
        {
            [PreserveSig] int HrInit();
            [PreserveSig] int AddTab(IntPtr hwnd);
            [PreserveSig] int DeleteTab(IntPtr hwnd);
            [PreserveSig] int ActivateTab(IntPtr hwnd);
            [PreserveSig] int SetActiveAlt(IntPtr hwnd);
            [PreserveSig] int MarkFullscreenWindow(IntPtr hwnd, [MarshalAs(UnmanagedType.Bool)] bool fullscreen);
            [PreserveSig] int SetProgressValue(IntPtr hwnd, ulong completed, ulong total);
            [PreserveSig] int SetProgressState(IntPtr hwnd, int state);
        }

        [ComImport, Guid("56fdf344-fd6d-11d0-958a-006097c9a090"), ClassInterface(ClassInterfaceType.None)]
        class TaskbarList { }

        public const int None = 0, Normal = 2, Error = 4;

        static ITaskbarList3 bar;
        static bool failed;

        static ITaskbarList3 Bar()
        {
            if (bar == null && !failed)
            {
                try
                {
                    var b = (ITaskbarList3)new TaskbarList();
                    if (b.HrInit() >= 0) bar = b; else failed = true;
                }
                catch { failed = true; }
            }
            return bar;
        }

        /// <summary>state: None, Normal or Error; fraction: 0 to 1.</summary>
        public static void Set(IntPtr window, int state, double fraction)
        {
            try
            {
                var b = Bar();
                if (b == null || window == IntPtr.Zero) return;
                b.SetProgressState(window, state);
                if (state != None) b.SetProgressValue(window, (ulong)(Math.Max(0, Math.Min(1, fraction)) * 1000), 1000);
            }
            catch { failed = true; bar = null; }
        }

        [StructLayout(LayoutKind.Sequential)]
        struct FlashInfo
        {
            public uint Size;
            public IntPtr Window;
            public uint Flags, Count, Timeout;
        }

        [DllImport("user32.dll")]
        static extern bool FlashWindowEx(ref FlashInfo info);

        /// <summary>Flashes the taskbar button until the window is looked at.</summary>
        public static void Flash(IntPtr window)
        {
            try
            {
                var f = new FlashInfo { Window = window, Flags = 3 | 12, Count = uint.MaxValue };   // all, until in front
                f.Size = (uint)Marshal.SizeOf(typeof(FlashInfo));
                FlashWindowEx(ref f);
            }
            catch { }
        }
    }
}
