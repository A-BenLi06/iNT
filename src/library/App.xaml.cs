// SPDX-License-Identifier: GPL-3.0-or-later
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Text.Json;
using System.Windows;

namespace Iuwp.Library;

public partial class App : Application
{
    public static string Text(string key, params object[] args) =>
        string.Format(CultureInfo.CurrentCulture, (string)Current.Resources[key], args);

    protected override async void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        ShutdownMode = ShutdownMode.OnExplicitShutdown;
        using var strings = Assembly.GetExecutingAssembly().GetManifestResourceStream("Iuwp.Library.Strings.json")!;
        var languages = JsonSerializer.Deserialize<Dictionary<string, Dictionary<string, string>>>(strings)!;
        var ui = CultureInfo.CurrentUICulture.TwoLetterISOLanguageName;
        foreach (var pair in languages["en"]) Resources[pair.Key] = pair.Value;
        if (languages.TryGetValue(ui, out var translated))
            foreach (var pair in translated) Resources[pair.Key] = pair.Value;

        try
        {
            var paths = Folders.Load();
            string? file = null, identifier = null, display = null;
            for (var i = 0; i < e.Args.Length; ++i)
            {
                var arg = e.Args[i];
                string Value() => ++i < e.Args.Length && e.Args[i].Length > 0 ? e.Args[i] :
                    throw new ArgumentException(Text("BadArguments", arg));
                switch (arg)
                {
                    case "--library": paths = paths with { Library = Path.GetFullPath(Value()) }; break;
                    case "--sysroot": paths = paths with { Sysroot = Path.GetFullPath(Value()) }; break;
                    case "--open": identifier = Value(); break;
                    case "--display": display = Value(); break;
                    default:
                        if (file != null || !arg.EndsWith(".ipa", StringComparison.OrdinalIgnoreCase))
                            throw new ArgumentException(Text("BadArguments", arg));
                        file = Path.GetFullPath(arg);
                        break;
                }
            }
            var client = new LibraryClient(paths);
            if (identifier != null)
            {
                if (file != null) throw new ArgumentException(Text("BadArguments", file));
                while (true)
                {
                    try
                    {
                        await client.Run(identifier, display);
                        Shutdown();
                        break;
                    }
                    catch (Exception error)
                    {
                        var dialog = new LaunchFailureWindow(identifier, error.Message) {
                            WindowStartupLocation = WindowStartupLocation.CenterScreen
                        };
                        if (dialog.ShowDialog() == true) continue;
                        Shutdown(1);
                        break;
                    }
                }
                return;
            }
            var window = new MainWindow(client, file);
            MainWindow = window;
            ShutdownMode = ShutdownMode.OnMainWindowClose;
            window.Show();
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "iNT Manager", MessageBoxButton.OK, MessageBoxImage.Error);
            Shutdown(1);
        }
    }
}
