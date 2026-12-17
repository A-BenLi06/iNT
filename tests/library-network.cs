#:property TargetFramework=net10.0-windows
#:property UseWPF=true
#:property PublishAot=false
#:project ../src/library/iUWP.Library.csproj
// SPDX-License-Identifier: GPL-3.0-or-later
// From the repository root, run dotnet run --file tests/library-network.cs --artifacts-path .cache/library-ui
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using Iuwp.Library;

static class LibraryNetwork
{
    [STAThread]
    public static int Main()
    {
        var temp = Directory.CreateDirectory(Path.Combine(".cache", $"library-ui-{Guid.NewGuid():N}"));
        var root = temp.FullName;
        AppContext.SetData("APP_CONTEXT_BASE_DIRECTORY", Path.Combine(root, "publish", "bin"));
        var app = new Application { ShutdownMode = ShutdownMode.OnExplicitShutdown };
        app.Startup += async (_, _) => {
            try
            {
                await CheckWindow(app, root);
                Console.WriteLine("Library network checks passed");
                app.Shutdown();
            }
            catch (Exception e) { Console.Error.WriteLine(e); app.Shutdown(1); }
        };
        try { return app.Run(); }
        finally { temp.Delete(recursive: true); }
    }

    static void Check(bool value, string message)
    {
        if (!value) throw new InvalidOperationException(message);
    }

    static async Task CheckWindow(Application app, string root)
    {
        // Keep the real launcher, guest and user profile out of this test.
        Check(LibraryClient.Root == root, "expected isolated library root");
        Directory.CreateDirectory(Path.Combine(root, ".venv/Scripts"));
        foreach (var file in new[] { ".venv/Scripts/python.exe", ".venv/pyvenv.cfg" })
            File.Copy(file, Path.Combine(root, file));
        Directory.CreateDirectory(Path.Combine(root, "tools"));
        File.WriteAllText(Path.Combine(root, "tools/ipa.py"), """
            from pathlib import Path
            import sys, time
            with open('runs', 'a', encoding='utf-8') as output:
                print(*sys.argv[3:], file=output)
            for _ in range(500):
                if not Path('hold').exists():
                    break
                time.sleep(.01)
            sys.exit(int(Path('fail').exists()))
            """);

        app.Resources.Source = new Uri("/iUWP.Library;component/Styles.xaml", UriKind.Relative);
        using var stream = typeof(App).Assembly.GetManifestResourceStream("Iuwp.Library.Strings.json")!;
        var strings = JsonSerializer.Deserialize<Dictionary<string, Dictionary<string, string>>>(stream)!;
        var client = new LibraryClient(new Folders(Path.Combine(root, "apps"), root));
        foreach (var locale in new[] { "en", "zh" })
        {
            foreach (var pair in strings[locale]) app.Resources[pair.Key] = pair.Value;
            var window = new MainWindow(client, null);
            var list = (ListBox)window.FindName("Apps");
            var launch = (Button)window.FindName("Launch");
            var network = (CheckBox)window.FindName("NetworkOnce");
            var details = (StackPanel)window.FindName("Details");
            foreach (var id in new[] { "org.first", "org.second" })
                list.Items.Add(new InstalledApp(id, id, "1", "1", null, false, Path.Combine(root, id)));
            Check(!network.IsEnabled && network.IsChecked == false, "no selection");
            Check((string)network.Content == strings[locale]["AllowNetworkOnce"], "localized label");
            list.SelectedIndex = 0;
            Check(network.IsEnabled && network.IsChecked == false, "initial selection");
            network.IsChecked = true;
            list.SelectedIndex = 1;
            Check(network.IsChecked == false, "switched app");
            network.IsChecked = true;
            list.SelectedIndex = -1;
            Check(!network.IsEnabled && network.IsChecked == false, "deselected");
            list.SelectedIndex = 0;

            var content = (FrameworkElement)window.Content;
            foreach (var size in new[] { new Size(744, 511), new Size(876, 561) })
            {
                content.Measure(size);
                content.Arrange(new Rect(size));
                content.UpdateLayout();
                Check(details.ActualHeight <= ((Grid)details.Parent).ActualHeight &&
                      network.ActualWidth > 0 && network.ActualWidth >= network.DesiredSize.Width, "layout");
            }

            var hold = Path.Combine(root, "hold");
            var fail = Path.Combine(root, "fail");
            var runs = Path.Combine(root, "runs");
            var expected = $"run --window --sysroot {root} --auto-uikit";
            async Task Finished(string arguments)
            {
                using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(10));
                while (!launch.IsEnabled) await Task.Delay(10, timeout.Token);
                Check(network.IsEnabled && network.IsChecked == false, "permission retained after exit");
                Check(File.ReadAllLines(runs).Single() == expected + arguments, "unexpected launch arguments");
                File.Delete(runs);
            }
            File.WriteAllText(hold, "");
            network.IsChecked = true;
            list.RaiseEvent(new MouseButtonEventArgs(Mouse.PrimaryDevice, 0, MouseButton.Left) {
                RoutedEvent = Control.MouseDoubleClickEvent, Source = list.ItemContainerGenerator.ContainerFromIndex(0)
            });
            Check(!network.IsEnabled && network.IsChecked == false && !launch.IsEnabled, "running app");
            list.SelectedIndex = 1;
            Check(network.IsEnabled && network.IsChecked == false, "other app while running");
            list.SelectedIndex = 0;
            Check(!network.IsEnabled, "returned to running app");
            File.Delete(hold);
            await Finished(" --network client -- org.first");
            launch.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            await Finished(" -- org.first");
            ((ComboBox)window.FindName("Display")).SelectedIndex = 1;
            File.WriteAllText(fail, "");
            network.IsChecked = true;
            launch.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            await Finished(" --display 360x480 --network client -- org.first");
            File.Delete(fail);
            await client.Run("org.second", null); // Same default as --open shortcuts.
            await Finished(" -- org.second");
            window.Close();
        }
    }
}
