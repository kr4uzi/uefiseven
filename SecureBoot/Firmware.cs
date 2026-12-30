// Windows 7 has the non-Ex firmware APIs. Keep the privilege scoped to each
// access and expose only reads and shim's two pending enrollment variables.
using System;
using System.ComponentModel;
using System.Security;
using System.Security.Cryptography;
using System.Runtime.InteropServices;

namespace UefiSeven
{
    public static class Firmware
    {
        const string Global = "{8be4df61-93ca-11d2-aa0d-00e098032b8c}";
        const string ImageSecurity = "{d719b2cb-3d3a-4596-a3bc-dad00e67656f}";
        const string Shim = "{605dab50-e046-4300-abb6-3dd810dd8b23}";

        [StructLayout(LayoutKind.Sequential, Pack = 4)]
        struct TokenPrivileges
        {
            public uint Count;
            public long Luid;
            public uint Attributes;
        }

        [DllImport("kernel32.dll")]
        static extern IntPtr GetCurrentProcess();
        [DllImport("kernel32.dll")]
        static extern bool CloseHandle(IntPtr handle);
        [DllImport("advapi32.dll", SetLastError = true)]
        static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
        [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern bool LookupPrivilegeValue(string host, string name, out long luid);
        [DllImport("advapi32.dll", SetLastError = true)]
        static extern bool AdjustTokenPrivileges(IntPtr token, bool disableAll, ref TokenPrivileges state,
                                                  int size, out TokenPrivileges previous, out int used);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern int GetFirmwareEnvironmentVariable(string name, string guid, [Out] byte[] data, int size);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        static extern bool SetFirmwareEnvironmentVariable(string name, string guid, byte[] data, int size);

        static byte[] Access(string name, byte[] write)
        {
            string guid = Shim;
            if (name == "SecureBoot" || name == "SetupMode") guid = Global;
            if (name == "db") guid = ImageSecurity;
            if (write != null && name != "MokNew" && name != "MokAuth")
                throw new ArgumentException("Only pending MOK enrollment requests can be written.");

            TokenPrivileges state = new TokenPrivileges();
            state.Count = 1;
            state.Attributes = 2; // SE_PRIVILEGE_ENABLED
            IntPtr token;
            if (!LookupPrivilegeValue(null, "SeSystemEnvironmentPrivilege", out state.Luid) ||
                !OpenProcessToken(GetCurrentProcess(), 0x28, out token)) // TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY
                throw new Win32Exception(Marshal.GetLastWin32Error());
            try {
                TokenPrivileges saved;
                int used;
                int size = Marshal.SizeOf(typeof(TokenPrivileges));
                if (!AdjustTokenPrivileges(token, false, ref state, size, out saved, out used) ||
                    Marshal.GetLastWin32Error() != 0)
                    throw new Win32Exception(Marshal.GetLastWin32Error());
                try {
                    if (write != null) {
                        if (!SetFirmwareEnvironmentVariable(name, guid, write, write.Length))
                            throw new Win32Exception(Marshal.GetLastWin32Error());
                        return null;
                    }
                    byte[] data = new byte[1024 * 1024];
                    int count = GetFirmwareEnvironmentVariable(name, guid, data, data.Length);
                    if (count == 0) {
                        int error = Marshal.GetLastWin32Error();
                        if (error == 203) return null; // ERROR_ENVVAR_NOT_FOUND
                        throw new Win32Exception(error);
                    }
                    Array.Resize(ref data, count);
                    return data;
                } finally {
                    if (saved.Count != 0 &&
                        (!AdjustTokenPrivileges(token, false, ref saved, size, out state, out used) ||
                         Marshal.GetLastWin32Error() != 0))
                        throw new Win32Exception(Marshal.GetLastWin32Error());
                }
            } finally {
                CloseHandle(token);
            }
        }

        // MokVars.txt specifies SHA-256 of MokNew followed by the UCS-2
        // password without a terminator. Never put the password on a command line.
        public static byte[] Authenticate(byte[] request, SecureString password)
        {
            if (password.Length < 12 || password.Length > 64)
                throw new ArgumentException("Choose 12 to 64 ASCII letters and digits.");
            byte[] buffer = new byte[request.Length + 2 * password.Length];
            IntPtr chars = Marshal.SecureStringToGlobalAllocUnicode(password);
            try {
                Buffer.BlockCopy(request, 0, buffer, 0, request.Length);
                Marshal.Copy(chars, buffer, request.Length, 2 * password.Length);
                for (int i = request.Length; i < buffer.Length; i += 2) {
                    int c = buffer[i];
                    if (buffer[i + 1] != 0 || !((c >= '0' && c <= '9') ||
                        (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')))
                        throw new ArgumentException("Use only ASCII letters and digits.");
                }
                using (SHA256 sha = SHA256.Create()) return sha.ComputeHash(buffer);
            } finally {
                Marshal.ZeroFreeGlobalAllocUnicode(chars);
                Array.Clear(buffer, 0, buffer.Length);
            }
        }

        public static byte[] Read(string name) { return Access(name, null); }

        public static void WriteRequest(string name, byte[] data)
        {
            if (data == null) throw new ArgumentNullException("data");
            Access(name, data);
        }
    }
}
