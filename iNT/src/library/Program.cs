// SPDX-License-Identifier: GPL-3.0-or-later
using System.ComponentModel;
using System.IO;
using System.Runtime.CompilerServices;

namespace Iuwp.Library;

static class Program
{
    [STAThread]
    static int Main(string[] args) => TryOpenShortcut(args) ? 0 : RunManager();

    static bool TryOpenShortcut(string[] args)
    {
        // The shortcut generator always supplies these arguments in order.
        // Leave general command-line parsing and errors to the Manager.
        if (args.Length is not (6 or 8) || args[0] != "--library" || args[2] != "--sysroot" ||
            args[4] != "--open" || (args.Length == 8 && (args[6] != "--display" || args[7].Length == 0)) ||
            args[1].Length == 0 || args[3].Length == 0)
            return false;
        try
        {
            return Directory.Exists(Path.GetFullPath(args[3])) &&
                   LibraryClient.TryActivateInstalled(Path.GetFullPath(args[1]), args[5]).GetAwaiter().GetResult();
        }
        catch (Exception ex) when (ex is ArgumentException or IOException or UnauthorizedAccessException or Win32Exception)
        {
            return false;
        }
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    static int RunManager()
    {
        var app = new App();
        app.InitializeComponent();
        return app.Run();
    }
}
