// SPDX-License-Identifier: GPL-3.0-or-later
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Windows;
using System.Windows.Media;
using System.Windows.Media.Imaging;

namespace Iuwp.Library;

public record Folders(string Library, string Sysroot)
{
    static string Profile()
    {
        var profile = Environment.GetEnvironmentVariable("INT_MANAGER_PROFILE");
        if (string.IsNullOrEmpty(profile))
            return Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "iUWP");
        if (!Path.IsPathFullyQualified(profile))
            throw new ArgumentException(App.Text("InvalidManagerProfile"));
        return Path.GetFullPath(profile);
    }

    public static Folders Load()
    {
        var profile = Profile();
        var config = Path.Combine(profile, "library.json");
        if (File.Exists(config))
        {
            try
            {
                var saved = JsonSerializer.Deserialize<Folders>(File.ReadAllText(config));
                if (saved != null && Path.IsPathFullyQualified(saved.Library) && Path.IsPathFullyQualified(saved.Sysroot))
                    return saved;
                throw new InvalidDataException();
            }
            catch (Exception ex) when (ex is JsonException or IOException or UnauthorizedAccessException or ArgumentException)
            {
                MessageBox.Show(App.Text("InvalidSettings"), "iNT Manager");
            }
        }
        return new(Path.Combine(profile, "Apps"), Path.Combine(LibraryClient.Root, ".cache", "sysroot"));
    }

    public void Save()
    {
        if (string.IsNullOrWhiteSpace(Library) || string.IsNullOrWhiteSpace(Sysroot)
            || !Path.IsPathFullyQualified(Library) || !Path.IsPathFullyQualified(Sysroot)
            || string.Equals(Path.TrimEndingDirectorySeparator(Path.GetFullPath(Library)),
                             Path.TrimEndingDirectorySeparator(Path.GetFullPath(Sysroot)), StringComparison.OrdinalIgnoreCase))
            throw new ArgumentException(App.Text("InvalidFolder"));
        var profile = Profile();
        Directory.CreateDirectory(profile);
        var tmp = Path.Combine(profile, Path.GetRandomFileName());
        try
        {
            File.WriteAllText(tmp, JsonSerializer.Serialize(this));
            File.Move(tmp, Path.Combine(profile, "library.json"), true);
        }
        finally { File.Delete(tmp); }
    }
}

public sealed record Catalog(InstalledApp[] Apps, string[] Issues);

public sealed class CatalogRow(InstalledApp app) : INotifyPropertyChanged
{
    public InstalledApp App { get; private set; } = app;
    public event PropertyChangedEventHandler? PropertyChanged;

    public void Refresh(InstalledApp updated)
    {
        if (ReferenceEquals(App, updated)) return;
        App = updated;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(App)));
    }
}

public sealed record InstalledApp(string Identifier, string Name, string Version, string Build,
    string? Icon, bool Embedded, string Data, string[]? Groups = null, string? PrivateGroup = null,
    string? LaunchVersion = null, string? PasteboardDefault = null)
{
    public override string ToString() => Name;
    public string Label => string.IsNullOrEmpty(Version) ? (string.IsNullOrEmpty(Build) ? App.Text("Unknown") : Build)
        : string.IsNullOrEmpty(Build) || Build == Version ? Version : $"{Version} ({Build})";
    public string Mode => App.Text(Embedded ? "BuiltInMode" : "UIKitMode");
    public string Initial => StringInfo.GetNextTextElement(string.IsNullOrEmpty(Name) ? Identifier : Name).ToUpper();
    static readonly (string Start, string End)[] Palette = [
        ("#3489FF", "#2051CA"), ("#8C62F8", "#5232BB"), ("#02BCA6", "#007B7A"),
        ("#FF9462", "#DC472A"), ("#4685A5", "#1F445C"), ("#E75D96", "#B52165")];
    public Brush Tile
    {
        get
        {
            var colors = Palette[SHA256.HashData(Encoding.UTF8.GetBytes(Identifier))[0] % Palette.Length];
            return new LinearGradientBrush((Color)ColorConverter.ConvertFromString(colors.Start),
                (Color)ColorConverter.ConvertFromString(colors.End), 65);
        }
    }

    private BitmapImage? image;
    public BitmapImage? Image
    {
        get
        {
            if (Icon == null || image != null) return image;
            using var stream = new MemoryStream(Convert.FromBase64String(Icon));
            var bitmap = new BitmapImage();
            bitmap.BeginInit();
            bitmap.CacheOption = BitmapCacheOption.OnLoad;
            bitmap.StreamSource = stream;
            bitmap.EndInit();
            bitmap.Freeze();
            return image = bitmap;
        }
    }
}

public sealed class LibraryClient(Folders paths)
{
    public const int AlreadyInstalled = 80; // ERROR_FILE_EXISTS from ipa.py install --new-only
    // Published to build/Library or build/Library-arm64 beside the host binaries.
    public static readonly string Root = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", ".."));
    public Folders Paths { get; } = paths;
    public static bool HasIsolatedBoard => RuntimeInformation.OSArchitecture ==
        System.Runtime.InteropServices.Architecture.X64 &&
        new[] { "phase3-sessiond.exe", "iuwp_phase3.dll", "Runtime/iUWPPasted" }
            .All(file => File.Exists(Path.Combine(Root, "build", file)));

    internal static async Task<string> ReadPipe(StreamReader reader, int limit, bool keepTail = false)
    {
        // Drain both pipes throughout the app's lifetime, including output we
        // don't display. Guest logs must not grow the library's working set.
        var kept = new StringBuilder();
        var buffer = new char[4096];
        int n;
        while ((n = await reader.ReadAsync(buffer).ConfigureAwait(false)) != 0)
        {
            if (keepTail)
            {
                kept.Append(buffer, 0, n);
                if (kept.Length > limit) kept.Remove(0, kept.Length - limit);
            }
            else kept.Append(buffer, 0, Math.Min(n, limit - kept.Length));
        }
        return kept.ToString().Trim();
    }

    async Task<(int Code, string Output)> Invoke(string[] arguments, bool allowExisting = false)
    {
        var bundledPython = Path.Combine(Root, "python");
        var python = Directory.Exists(bundledPython) ? Path.Combine(bundledPython, "python.exe")
            : Path.Combine(Root, ".venv", "Scripts", "python.exe");
        var tool = Path.Combine(Root, "tools", "ipa.py");
        foreach (var file in new[] { python, tool })
            if (!File.Exists(file)) throw new FileNotFoundException(App.Text("MissingTools", file));
        var start = new ProcessStartInfo(python) {
            UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Root,
            RedirectStandardOutput = true, RedirectStandardError = true,
            StandardOutputEncoding = Encoding.UTF8, StandardErrorEncoding = Encoding.UTF8,
        };
        foreach (var arg in new[] { "-B", "-X", "utf8", tool, "--library", Paths.Library }.Concat(arguments))
            start.ArgumentList.Add(arg);
        using var child = Process.Start(start)!;
        bool guest = arguments[0] is "run" or "run-pasteboard-group";
        var stdout = ReadPipe(child.StandardOutput, guest ? 0 : int.MaxValue);
        var stderr = ReadPipe(child.StandardError, 2048, keepTail: guest);
        await child.WaitForExitAsync();
        var output = await stdout;
        var details = (await stderr).Trim();
        if (child.ExitCode != 0 && !(allowExisting && child.ExitCode == AlreadyInstalled && output.Length > 0))
            throw new InvalidOperationException(string.IsNullOrEmpty(details)
                ? App.Text("UnexpectedExit", "iNT", child.ExitCode) : details);
        return (child.ExitCode, guest ? details : output);
    }

    public async Task<Catalog> List()
    {
        var result = await Invoke(["list", "--locale", CultureInfo.CurrentUICulture.Name]);
        return JsonSerializer.Deserialize<Catalog>(result.Output, JsonSerializerOptions.Web)!;
    }

    public Task<(int Code, string Output)> Install(string file, string? confirmedId = null) => confirmedId != null
        ? Invoke(["install", "--expected-id=" + confirmedId, file])
        : Invoke(["install", "--new-only", file], allowExisting: true);

    public async Task<string> Uninstall(string identifier)
    {
        var result = await Invoke(["uninstall", "--", identifier]);
        return JsonSerializer.Deserialize<string>(result.Output)!;
    }

    public Task SetPrivateGroup(string identifier, string? name) =>
        Invoke(name == null ? ["private-group", "--clear", "--", identifier]
                            : ["private-group", "--name", name, "--", identifier]);

    public Task SetPasteboardDefault(string identifier, string version, string mode) =>
        Invoke(["pasteboard-default", "--expected-version=" + version, "--mode", mode, "--", identifier]);

    public Task RunSharedText(InstalledApp first, InstalledApp second)
    {
        if (!Directory.Exists(Paths.Sysroot)) throw new DirectoryNotFoundException(App.Text("MissingSystem"));
        return Invoke(["run-pasteboard-group", "--sysroot", Paths.Sysroot,
            "--share-text-version", $"{first.Identifier}={first.LaunchVersion}",
            "--share-text-version", $"{second.Identifier}={second.LaunchVersion}",
            "--", first.Identifier, second.Identifier]);
    }

    static string HostPath => Path.Combine(Root, "build",
        RuntimeInformation.OSArchitecture == System.Runtime.InteropServices.Architecture.Arm64
            ? "iuwp-arm64.exe" : "iuwp.exe");

    public static async Task CheckSystem(string system, CancellationToken cancellation = default)
    {
        if (!Path.IsPathFullyQualified(system))
            throw new ArgumentException(App.Text("MissingSystem"));
        var bridge = Path.Combine(Root, "build", "Runtime", "iUWPUIKit.dylib");
        if (!File.Exists(HostPath))
            throw new FileNotFoundException(App.Text("MissingTools", HostPath));
        var start = new ProcessStartInfo(HostPath) {
            UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardError = true, StandardErrorEncoding = Encoding.UTF8,
            ArgumentList = { "--check-system", system }
        };
        using var child = Process.Start(start)!;
        var stderr = ReadPipe(child.StandardError, 2048);
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(cancellation);
        timeout.CancelAfter(TimeSpan.FromSeconds(20));
        try { await child.WaitForExitAsync(timeout.Token); }
        catch (OperationCanceledException) {
            try { child.Kill(); }
            catch (InvalidOperationException) when (child.HasExited) { }
            await child.WaitForExitAsync();
            await stderr;
            cancellation.ThrowIfCancellationRequested();
            throw new TimeoutException(App.Text("SystemCheckTimeout"));
        }
        var details = await stderr;
        if (child.ExitCode != 0)
            throw new InvalidOperationException(string.IsNullOrEmpty(details)
                ? App.Text("UnexpectedExit", "iNT", child.ExitCode) : details);
        if (!File.Exists(bridge))
            throw new FileNotFoundException(App.Text("MissingTools", bridge));
    }

    public static async Task<bool> Activate(string data)
    {
        var start = new ProcessStartInfo(HostPath) {
            UseShellExecute = false, CreateNoWindow = true,
            ArgumentList = { "--activate-window", data }
        };
        using var child = Process.Start(start)!;
        await child.WaitForExitAsync();
        return child.ExitCode == 0;
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr FindWindowExW(IntPtr parent, IntPtr after, string className, string? title);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern IntPtr GetPropW(IntPtr window, string name);

    static IntPtr NextWindow(IntPtr after) => FindWindowExW(IntPtr.Zero, after, "iUWP.Desktop", null);

    // Presentation hint only. Never activate a window or pass it data here.
    // The host checks the actual directory and owning executable on click.
    internal static bool HasWindow(string key)
    {
        if (key.Length == 0) return false;
        for (var window = NextWindow(IntPtr.Zero); window != IntPtr.Zero; window = NextWindow(window))
            if (GetPropW(window, key) != IntPtr.Zero) return true;
        return false;
    }

    // Match tools/ipa.py location(). This hint can only activate an existing
    // window. The host verifies both the directory ID and the owning executable.
    internal static async Task<bool> TryActivateInstalled(string library, string identifier)
    {
        if (NextWindow(IntPtr.Zero) == IntPtr.Zero ||
            identifier.Length == 0 || identifier.Any(c => !char.IsAsciiLetterOrDigit(c) && c != '.' && c != '-'))
            return false;
        var hash = Convert.ToHexStringLower(SHA256.HashData(Encoding.UTF8.GetBytes(identifier)));
        var data = new DirectoryInfo(Path.Combine(library, hash, "data"));
        static bool OrdinaryDirectory(DirectoryInfo dir) =>
            (dir.Parent == null || OrdinaryDirectory(dir.Parent)) && dir.Exists &&
            !dir.Attributes.HasFlag(FileAttributes.ReparsePoint);
        try
        {
            return OrdinaryDirectory(data) && HasWindow(ShortcutIdentity.AppId(data.FullName)) &&
                   await Activate(data.FullName);
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or System.ComponentModel.Win32Exception)
        {
            return false; // Let the normal launcher diagnose missing or inaccessible files.
        }
    }

    public async Task<bool> Run(string identifier, string? display, bool allowNetwork = false,
                                bool localPasteboard = false, bool isolatedPasteboard = false)
    {
        if (!Directory.Exists(Paths.Sysroot)) throw new DirectoryNotFoundException(App.Text("MissingSystem"));
        if (await TryActivateInstalled(Paths.Library, identifier)) return true;
        List<string> arguments = ["run", "--window", "--reuse-window", "--sysroot", Paths.Sysroot, "--auto-uikit"];
        if (!string.IsNullOrEmpty(display)) arguments.AddRange(["--display", display]);
        if (allowNetwork) arguments.AddRange(["--network", "client"]);
        if (localPasteboard) arguments.Add("--local-pasteboard");
        if (isolatedPasteboard) arguments.Add("--isolated-pasteboard");
        arguments.AddRange(["--", identifier]);
        var result = await Invoke(arguments.ToArray());
        return result.Output == "iUWP window reused";
    }

    public static string ShortcutStem(InstalledApp app)
    {
        var name = string.Concat(app.Name.Split(Path.GetInvalidFileNameChars())).Trim().TrimEnd('.');
        if (string.IsNullOrWhiteSpace(name))
            name = string.Concat(app.Identifier.Split(Path.GetInvalidFileNameChars())).Trim().TrimEnd('.');
        if (string.IsNullOrWhiteSpace(name)) name = "iNT";
        if (name.Length > 96) name = name[..(char.IsHighSurrogate(name[95]) ? 95 : 96)];
        // Windows treats device names as reserved even with an extension.
        if (System.Text.RegularExpressions.Regex.IsMatch(name.Split('.')[0].TrimEnd(),
            @"^(CON|PRN|AUX|NUL|COM[1-9¹²³]|LPT[1-9¹²³])$",
            System.Text.RegularExpressions.RegexOptions.IgnoreCase | System.Text.RegularExpressions.RegexOptions.CultureInvariant))
            name = "_" + name;
        return name;
    }

    public string AddToStartMenu(string programs, InstalledApp app, string? display)
    {
        if (!Path.IsPathFullyQualified(programs) || !Directory.Exists(programs))
            throw new DirectoryNotFoundException(App.Text("MissingPrograms"));
        var folder = Path.Combine(programs, "iNT");
        Directory.CreateDirectory(folder);
        if (File.GetAttributes(folder).HasFlag(FileAttributes.ReparsePoint))
            throw new IOException(App.Text("MissingPrograms"));
        var path = Path.Combine(folder, ShortcutStem(app) + ".lnk");
        if (File.Exists(path)) throw new IOException(App.Text("ShortcutExists", path));
        Shortcut(path, app, display);
        return path;
    }

    public void Shortcut(string filename, InstalledApp app, string? display)
    {
        // Paths and identifiers cannot contain quotes. Escape trailing slashes
        // before the closing quote, including a volume root selected as a folder.
        static string Quote(string value)
        {
            if (value.Contains('"')) throw new ArgumentException(App.Text("BadArguments", value));
            return "\"" + value + new string('\\', value.Length - value.TrimEnd('\\').Length) + "\"";
        }
        List<string> args = ["--library", Paths.Library, "--sysroot", Paths.Sysroot, "--open", app.Identifier];
        if (!string.IsNullOrEmpty(display)) args.AddRange(["--display", display]);
        string tmp = Path.Combine(Path.GetDirectoryName(filename)!, Guid.NewGuid() + ".lnk");
        try
        {
            dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("WScript.Shell", true)!)!;
            dynamic link = shell.CreateShortcut(tmp);
            link.TargetPath = Environment.ProcessPath!;
            link.Arguments = string.Join(" ", args.Select(Quote));
            link.WorkingDirectory = Root;
            link.Description = app.Name;
            var icon = ShortcutIdentity.IconPath(app.Data);
            if (icon.Length != 0) link.IconLocation = icon + ",0";
            link.Save();
            ShortcutIdentity.Stamp(tmp, app.Data);
            File.Move(tmp, filename, false);
        }
        finally { File.Delete(tmp); }
    }
}
