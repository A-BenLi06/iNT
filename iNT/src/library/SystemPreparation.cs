// SPDX-License-Identifier: GPL-3.0-or-later
using System.Diagnostics;
using System.IO;
using System.Text;

namespace Iuwp.Library;

internal static class SystemPreparation
{
    static string Extractor => Path.Combine(LibraryClient.Root, "build", "iuwp-firmware.exe");
    internal static bool Available => File.Exists(Extractor);

    internal static async Task Prepare(string ipsw, string system, IProgress<string> status,
                                       CancellationToken cancellation)
    {
        if (!Available) throw new FileNotFoundException(App.Text("MissingFirmwareTool"));
        if (!Path.IsPathFullyQualified(ipsw) || !File.Exists(ipsw))
            throw new FileNotFoundException(App.Text("FirmwareFile"), ipsw);
        if (!Path.IsPathFullyQualified(system)) throw new ArgumentException(App.Text("NewSystemDirectory"));
        system = Path.TrimEndingDirectorySeparator(Path.GetFullPath(system));
        var parent = Directory.GetParent(system);
        if (parent == null || !parent.Exists || Path.Exists(system))
            throw new ArgumentException(App.Text("NewSystemDirectory"));
        for (var directory = parent; directory != null; directory = directory.Parent)
            if (directory.Attributes.HasFlag(FileAttributes.ReparsePoint))
                throw new ArgumentException(App.Text("NewSystemDirectory"));

        using var list = new StreamReader(typeof(SystemPreparation).Assembly.GetManifestResourceStream(
            "Iuwp.Library.RuntimePaths")!);
        var paths = (await list.ReadToEndAsync(cancellation))
            .Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        var stage = Path.Combine(parent.FullName, $".int-runtime-{Guid.NewGuid():N}");
        Directory.CreateDirectory(stage);
        try
        {
            status.Report(App.Text("ExtractSystemResources"));
            await Extract(["-paths", "-out", stage, ipsw, .. paths], cancellation);
            const string trampolines = "usr/lib/libobjc-trampolines.dylib";
            const string caches = "System/Library/Caches/com.apple.dyld";
            status.Report(App.Text("ExtractSystemCache"));
            await Extract(["-volume", "Cryptex1,SystemOS", "-out", Path.Combine(stage, trampolines),
                           ipsw, trampolines], cancellation);
            await Extract(["-volume", "Cryptex1,SystemOS", "-cache-set", "-out",
                           Path.Combine(stage, "System/Cryptexes/OS", caches), ipsw, caches], cancellation);
            status.Report(App.Text("CheckingSystem"));
            await LibraryClient.CheckSystem(stage, cancellation);
            cancellation.ThrowIfCancellationRequested();
            Directory.Move(stage, system);
        }
        finally
        {
            if (Directory.Exists(stage)) Directory.Delete(stage, recursive: true);
        }
    }

    static async Task Extract(string[] arguments, CancellationToken cancellation)
    {
        cancellation.ThrowIfCancellationRequested();
        var start = new ProcessStartInfo(Extractor) {
            UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = LibraryClient.Root,
            RedirectStandardError = true, StandardErrorEncoding = Encoding.UTF8
        };
        foreach (var argument in arguments) start.ArgumentList.Add(argument);
        using var child = Process.Start(start)!;
        var errors = LibraryClient.ReadPipe(child.StandardError, 4096);
        try { await child.WaitForExitAsync(cancellation); }
        catch (OperationCanceledException)
        {
            try { child.Kill(); }
            catch (InvalidOperationException) when (child.HasExited) { }
            await child.WaitForExitAsync();
            await errors;
            throw;
        }
        var details = await errors;
        if (child.ExitCode != 0) throw new IOException(details.Length > 0 ? details :
            App.Text("UnexpectedExit", "iuwp-firmware", child.ExitCode));
    }
}
