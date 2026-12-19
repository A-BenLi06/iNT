// SPDX-License-Identifier: GPL-3.0-or-later
// Shared by the WPF library and tools/desktop-shortcut.ps1.
using System;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.ComTypes;
using Microsoft.Win32.SafeHandles;

namespace Iuwp.Library
{
    public static class ShortcutIdentity
    {
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
        static extern SafeFileHandle CreateFileW(string name, uint access, uint share, IntPtr security,
                                                 uint disposition, uint flags, IntPtr template);

        [DllImport("kernel32.dll")]
        static extern bool GetFileInformationByHandleEx(SafeFileHandle file, int kind,
                                                         [Out] byte[] info, uint length);

        // The same FILE_ID_INFO bytes as windowKey() in src/desktop.cpp.
        internal static string AppId(string data)
        {
            using var dir = CreateFileW(data, 0x80, 7, IntPtr.Zero, 3, 0x02000000, IntPtr.Zero);
            var info = new byte[24];
            if (dir.IsInvalid || !GetFileInformationByHandleEx(dir, 18, info, (uint)info.Length))
                return string.Empty; // Allow links created before installation.
            return "iUWP.App." + BitConverter.ToUInt64(info, 0).ToString(CultureInfo.InvariantCulture) +
                   "." + Convert.ToHexString(info, 8, 16).ToLowerInvariant();
        }

        [StructLayout(LayoutKind.Sequential, Pack = 4)]
        struct PropertyKey { public Guid Format; public uint Id; }

        [StructLayout(LayoutKind.Explicit, Size = 24)]
        struct PropVariant
        {
            [FieldOffset(0)] public ushort Type;
            [FieldOffset(8)] public IntPtr Text;
        }

        [ComImport, Guid("886D8EEB-8CF2-4446-8D02-CDBA1DBDCF99"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        interface IPropertyStore
        {
            void GetCount(out uint count);
            void GetAt(uint index, out PropertyKey key);
            void GetValue(ref PropertyKey key, out PropVariant value);
            void SetValue(ref PropertyKey key, ref PropVariant value);
            void Commit();
        }

        public static string IconPath(string data)
        {
            var icon = new FileInfo(Path.Combine(Path.GetDirectoryName(data)!, "shell.ico"));
            return icon.Exists && !icon.Attributes.HasFlag(FileAttributes.ReparsePoint) &&
                   icon.Length > 0 && icon.Length <= 1048576 ? icon.FullName : string.Empty;
        }

        public static void Stamp(string temporaryLink, string data)
        {
            string id = AppId(data);
            if (id.Length == 0) return;
            // Open the unpublished shell link itself, never the target executable.
            object link = Activator.CreateInstance(Type.GetTypeFromCLSID(
                new Guid("00021401-0000-0000-C000-000000000046"), true)!)!;
            var value = new PropVariant { Type = 31, Text = Marshal.StringToCoTaskMemUni(id) };
            try
            {
                var file = (IPersistFile)link;
                file.Load(temporaryLink, 2);
                var key = new PropertyKey { Format = new Guid("9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3"), Id = 5 };
                ((IPropertyStore)link).SetValue(ref key, ref value);
                file.Save(temporaryLink, true);
            }
            finally
            {
                Marshal.FreeCoTaskMem(value.Text);
                Marshal.ReleaseComObject(link);
            }
        }
    }
}
