using System.Runtime.InteropServices;
using System.Text;

// Load GsyncSwitchNVAPI.dll only from the folder the tool is in.
[assembly: DefaultDllImportSearchPaths(DllImportSearchPath.AssemblyDirectory)]

namespace GsyncSwitchCli
{
    enum VsyncState { Off = 0, On = 1, AppControlled = 2, Other = 3, Restore = 4 }

    enum HdrState { Off = 0, On = 1, Mixed = 2 }

    /// <summary>A call into the NVIDIA driver failed.</summary>
    class DriverException(int status, string message) : Exception(message)
    {
        public int Status { get; } = status;
    }

    /// <summary>
    /// Reads and changes the global NVIDIA settings through GsyncSwitchNVAPI.dll.
    /// Every method throws <see cref="DriverException"/> if the driver reports an error.
    /// </summary>
    static class GsyncSwitchAPI
    {
        /// <summary>The highest limit the driver accepts (FRL_FPS_MAX in NVAPI).</summary>
        public const int MaxFrameLimit = 1023;

        /// <summary>The status of an HDR call when no active display supports HDR.</summary>
        public const int NoHdrDisplay = 1;

        /// <summary>0 is off, 1 is full screen only, 2 is full screen and windowed.</summary>
        public static int GetGsync() { Check(NVAPIWrapperGetGsync(out int mode)); return mode; }
        public static void SetGsync(bool on) => Check(NVAPIWrapperSetGsync(on ? 1 : 0));

        public static VsyncState GetVsync() { Check(NVAPIWrapperGetVsync(out int state)); return (VsyncState)state; }
        public static void SetVsync(VsyncState state) => Check(NVAPIWrapperSetVsync((int)state));

        /// <summary>The limit in frames per second, or 0 when the limiter is off.</summary>
        public static int GetFrameLimiter() { Check(NVAPIWrapperGetFrameLimiter(out int fps)); return fps; }
        public static void SetFrameLimiter(int fps) => Check(NVAPIWrapperSetFrameLimiter(fps));

        public static HdrState GetHdr() { Check(NVAPIWrapperGetHDR(out int state)); return (HdrState)state; }
        public static void SetHdr(bool on) => Check(NVAPIWrapperSetHDR(on ? 1 : 0));

        static void Check(int status)
        {
            if (status == 0)
                return;
            byte[] buffer = new byte[256];
            NVAPIWrapperGetErrorMessage(status, buffer, buffer.Length);
            string text = Encoding.ASCII.GetString(buffer).Split('\0')[0];
            throw new DriverException(status, text.Length > 0 ? text : $"NVIDIA driver error {status}");
        }

        const string Dll = "GsyncSwitchNVAPI.dll";

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern void NVAPIWrapperGetErrorMessage(int status, [Out] byte[] message, int size);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int NVAPIWrapperGetGsync(out int mode);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int NVAPIWrapperSetGsync(int on);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int NVAPIWrapperGetVsync(out int state);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int NVAPIWrapperSetVsync(int state);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int NVAPIWrapperGetFrameLimiter(out int fps);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int NVAPIWrapperSetFrameLimiter(int fps);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int NVAPIWrapperGetHDR(out int state);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl)]
        static extern int NVAPIWrapperSetHDR(int on);
    }
}
