using System;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Tasks;
using Microsoft.Win32.SafeHandles;

namespace RedPrism.Tests
{
    // Runner-only access to the direct child handle. Neither diagnostics nor termination reopen a PID.
    public static class OwnedProcess
    {
        private const uint TestTimeoutExit = 0xE0525057;
        private const uint MiniDumpNormal = 0;
        private static readonly object DbgHelpGate = new object();

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern uint GetProcessId(SafeProcessHandle process);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool GetProcessTimes(SafeProcessHandle process, out long created, out long exited, out long kernel, out long user);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool QueryFullProcessImageName(SafeProcessHandle process, uint flags, StringBuilder path, ref uint capacity);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool TerminateProcess(SafeProcessHandle process, uint exitCode);

        [DllImport("dbghelp.dll", SetLastError = true)]
        [DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
        private static extern bool MiniDumpWriteDump(IntPtr process, uint processId, SafeFileHandle output, uint kind,
            IntPtr exception, IntPtr streams, IntPtr callback);

        public static string Verify(SafeProcessHandle handle, uint id, string image)
        {
            var path = new StringBuilder(32768);
            var units = (uint)path.Capacity;
            if (GetProcessId(handle) != id || !QueryFullProcessImageName(handle, 0, path, ref units) ||
                !GetProcessTimes(handle, out var created, out _, out _, out _))
                throw new Win32Exception(Marshal.GetLastWin32Error());
            if (!string.Equals(path.ToString(), Path.GetFullPath(image), StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("The child image does not match the direct launch.");
            return DateTime.FromFileTimeUtc(created).ToString("O");
        }

        public static void Stop(SafeProcessHandle handle)
        {
            if (!TerminateProcess(handle, TestTimeoutExit))
                throw new Win32Exception(Marshal.GetLastWin32Error());
        }

        public static string CaptureStacks(SafeProcessHandle handle, uint id, string output, int waitMilliseconds)
        {
            bool addRef = false;
            handle.DangerousAddRef(ref addRef);
            Task<string> capture;
            try
            {
                capture = Task.Run(() =>
                {
                    try
                    {
                        lock (DbgHelpGate)
                        {
                            using var file = new FileStream(output, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.Read);
                            return MiniDumpWriteDump(handle.DangerousGetHandle(), id, file.SafeFileHandle, MiniDumpNormal,
                                IntPtr.Zero, IntPtr.Zero, IntPtr.Zero)
                                ? "Captured" : "DbgHelp failure " + Marshal.GetLastWin32Error();
                        }
                    }
                    catch (Exception error) { return error.GetType().Name + ": " + error.Message; }
                    finally { handle.DangerousRelease(); }
                });
            }
            catch
            {
                if (addRef) handle.DangerousRelease();
                throw;
            }
            return capture.Wait(waitMilliseconds) ? capture.Result : "Capture deadline expired";
        }
    }
}
