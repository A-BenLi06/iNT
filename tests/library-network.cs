#:property TargetFramework=net10.0-windows
#:property UseWPF=true
#:property PublishAot=false
#:project ../src/library/iUWP.Library.csproj
// SPDX-License-Identifier: GPL-3.0-or-later
// From the repository root, run dotnet run --file tests/library-network.cs --artifacts-path .cache/library-ui
// Append -- --host-window to include the native host and build/traps.
using System.Collections.ObjectModel;
using System.Diagnostics;
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using Iuwp.Library;

static class LibraryNetwork
{
    // Exercise the real activation handlers without showing a WPF window.
    static void Notify(Window window, string method) =>
        typeof(Window).GetMethod(method, System.Reflection.BindingFlags.Instance |
            System.Reflection.BindingFlags.NonPublic)!.Invoke(window, [EventArgs.Empty]);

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
                Console.WriteLine("Library network and pasteboard checks passed");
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
        // Keep the real IPA launcher and user profile out of this test.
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
            if Path('diagnostic').exists():
                print('startup log ' * 4096, file=sys.stderr)
                print('iuwp: unexpected ARM64 exception at ImagePlayground+0x4e960', file=sys.stderr)
                sys.exit(125)
            sys.exit(int(Path('fail').exists()))
            """);

        app.Resources.Source = new Uri("/iUWP.Library;component/Styles.xaml", UriKind.Relative);
        using var stream = typeof(App).Assembly.GetManifestResourceStream("Iuwp.Library.Strings.json")!;
        var strings = JsonSerializer.Deserialize<Dictionary<string, Dictionary<string, string>>>(stream)!;
        Directory.CreateDirectory(Path.Combine(root, "build/Runtime"));
        foreach (var file in new[] { "phase3-sessiond.exe", "iuwp_phase3.dll", "Runtime/iUWPPasted" })
            File.WriteAllText(Path.Combine(root, "build", file), "");
        var client = new LibraryClient(new Folders(Path.Combine(root, "apps"), root));
        var diagnostic = Path.Combine(root, "diagnostic");
        File.WriteAllText(diagnostic, "");
        try
        {
            await client.Run("org.diagnostic", null);
            throw new Exception("expected a guest failure");
        }
        catch (InvalidOperationException error)
        {
            Check(error.Message.Length <= 2048 && error.Message.EndsWith(
                "iuwp: unexpected ARM64 exception at ImagePlayground+0x4e960", StringComparison.Ordinal),
                "keep the bounded final guest diagnostic after verbose startup output");
        }
        File.Delete(diagnostic);
        File.Delete(Path.Combine(root, "runs"));
        foreach (var locale in new[] { "en", "zh" })
        {
            foreach (var pair in strings[locale]) app.Resources[pair.Key] = pair.Value;
            var window = new MainWindow(client, null);
            var list = (ListBox)window.FindName("Apps");
            var launch = (Button)window.FindName("Launch");
            var network = (CheckBox)window.FindName("NetworkOnce");
            var pasteboard = (CheckBox)window.FindName("PasteboardOnce");
            var isolated = (CheckBox)window.FindName("IsolatedOnce");
            var details = (StackPanel)window.FindName("Details");
            var rows = (ObservableCollection<CatalogRow>)list.ItemsSource;
            foreach (var id in new[] { "org.first", "org.second", "org.embedded" })
                rows.Add(new CatalogRow(new InstalledApp(id, id, "1", "1", null, id == "org.embedded", Path.Combine(root, id),
                    id == "org.first" ? ["group.first", "group.alt"] : null)));
            var item = rows[0].App;
            item = item with { Data = Path.Combine(item.Data, "data") };
            Directory.CreateDirectory(item.Data);
            var icon = Path.Combine(Path.GetDirectoryName(item.Data)!, "shell.ico");
            File.WriteAllBytes(icon, [0, 0, 1, 0]); // The link only stores a path.

            var programs = Directory.CreateDirectory(Path.Combine(root, locale)).FullName;
            var shortcut = client.AddToStartMenu(programs, item with { Name = "小/阅读器" }, "360x480");
            Check(shortcut == Path.Combine(programs, "iNT", "小阅读器.lnk"), "Start menu path");
            dynamic shell = Activator.CreateInstance(Type.GetTypeFromProgID("WScript.Shell", true)!)!;
            dynamic link = shell.CreateShortcut(shortcut);
            Check(((string)link.IconLocation).Split(',')[0] == icon, "Start menu icon path");
            dynamic explorer = Activator.CreateInstance(Type.GetTypeFromProgID("Shell.Application", true)!)!;
            string Identity(string path) => explorer.NameSpace(Path.GetDirectoryName(path))
                .ParseName(Path.GetFileName(path)).ExtendedProperty("System.AppUserModel.ID");
            string appId = Identity(shortcut);
            Check(appId.StartsWith("iUWP.App.", StringComparison.Ordinal), "Start menu AppUserModelID");
            var manual = Path.Combine(programs, "manual.lnk");
            client.Shortcut(manual, item, null);
            Check(Identity(manual) == appId, "same app across shortcut types");
            var other = rows[1].App;
            Directory.CreateDirectory(other.Data);
            var second = client.AddToStartMenu(programs, other, null);
            Check(Identity(second).StartsWith("iUWP.App.", StringComparison.Ordinal) && Identity(second) != appId,
                  "separate app groups");
            string args = link.Arguments;
            Check(args.EndsWith("\"--open\" \"org.first\" \"--display\" \"360x480\"") &&
                  !args.Contains("--network") && !args.Contains("--local-pasteboard"), "Start menu arguments");
            Check(LibraryClient.ShortcutStem(item with { Name = "CON.txt" }) == "_CON.txt", "device name");
            try
            {
                client.AddToStartMenu(programs, item with { Name = "小阅读器" }, null);
                throw new InvalidOperationException("overwrote Start menu entry");
            }
            catch (IOException) { }
            void CheckOptions(bool enabled, string stage, bool embedded = false)
            {
                Check(isolated.IsEnabled == (enabled && !embedded && LibraryClient.HasIsolatedBoard) &&
                      isolated.IsChecked == false, $"isolated board at {stage}");
                Check(network.IsEnabled == enabled && network.IsChecked == false, $"network at {stage}");
                Check(pasteboard.IsEnabled == (enabled && !embedded) && pasteboard.IsChecked == false,
                      $"pasteboard at {stage}");
            }
            CheckOptions(false, "no selection");
            Check((string)network.Content == strings[locale]["AllowNetworkOnce"], "localized label");
            Check((string)pasteboard.Content == strings[locale]["UsePasteboardOnce"] &&
                  AutomationProperties.GetName(pasteboard) == strings[locale]["UsePasteboardOnce"] &&
                  AutomationProperties.GetHelpText(pasteboard) == strings[locale]["PasteboardHint"] &&
                  (string)pasteboard.ToolTip == strings[locale]["PasteboardHint"], "localized pasteboard option");
            list.SelectedIndex = 0;
            CheckOptions(true, "initial selection");
            var groupButton = (Button)window.FindName("GroupSettings");
            Check(groupButton.Visibility == Visibility.Visible, "declared group choices");
            var groupDialog = new GroupWindow(item);
            Check(groupDialog.SelectedGroup == null, "no group selected by default");
            ((ComboBox)groupDialog.FindName("Choice")).SelectedIndex = 2;
            Check(groupDialog.SelectedGroup == "group.alt", "group selection");
            groupDialog.Close();
            var saved = new GroupWindow(item with { PrivateGroup = "group.first" });
            Check(saved.SelectedGroup == "group.first", "previously saved group");
            saved.Close();
            network.IsChecked = pasteboard.IsChecked = true;
            list.SelectedIndex = 1;
            CheckOptions(true, "switched app");
            Check(groupButton.Visibility == Visibility.Collapsed, "no group choices");
            network.IsChecked = pasteboard.IsChecked = true;
            list.SelectedIndex = -1;
            CheckOptions(false, "deselected");
            list.SelectedIndex = 0;

            var content = (FrameworkElement)window.Content;
            pasteboard.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
            var pasteboardWidth = pasteboard.DesiredSize.Width;
            foreach (var size in new[] { new Size(744, 511), new Size(876, 561) })
            {
                content.Measure(size);
                content.Arrange(new Rect(size));
                content.UpdateLayout();
                var boardOptions = (StackPanel)pasteboard.Parent;
                boardOptions.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
                Check(boardOptions.ActualWidth >= boardOptions.DesiredSize.Width, $"clipboard row {locale} {size}");
                Check(details.ActualHeight <= ((Grid)details.Parent).ActualHeight &&
                      network.ActualWidth > 0 && network.ActualWidth >= network.DesiredSize.Width &&
                      pasteboardWidth > 0 && pasteboard.ActualWidth >= pasteboardWidth, $"layout {locale} {size}");
            }

            var hold = Path.Combine(root, "hold");
            var fail = Path.Combine(root, "fail");
            var runs = Path.Combine(root, "runs");
            await client.SetPrivateGroup("org.first", "group.alt");
            await client.SetPrivateGroup("org.first", null);
            Check(File.ReadAllLines(runs).SequenceEqual(["private-group --name group.alt -- org.first",
                                                       "private-group --clear -- org.first"]), "group command arguments");
            File.Delete(runs);
            var firstVersion = item with { LaunchVersion = new string('a', 32), PasteboardDefault = "isolated" };
            var secondVersion = other with { LaunchVersion = new string('b', 32), PasteboardDefault = "isolated" };
            var sharing = new SharedClipboardWindow(firstVersion, [secondVersion]);
            var confirm = (Button)sharing.FindName("Confirm");
            Check(sharing.Title == strings[locale]["ShareClipboardText"] && !confirm.IsEnabled && sharing.Partner == null,
                "shared text requires selecting the other app");
            ((ComboBox)sharing.FindName("Choice")).SelectedIndex = 0;
            Check(confirm.IsEnabled && sharing.Partner == secondVersion, "the dialog retains the exact selected version");
            await client.RunSharedText(firstVersion, sharing.Partner!);
            sharing.Close();
            Check(File.ReadAllLines(runs).Single() == $"run-pasteboard-group --sysroot {root} " +
                $"--share-text-version org.first={firstVersion.LaunchVersion} " +
                $"--share-text-version org.second={secondVersion.LaunchVersion} -- org.first org.second",
                "shared text launch uses two explicit installation grants");
            File.Delete(runs);
            var expected = $"run --window --reuse-window --sysroot {root} --auto-uikit";
            async Task Finished(string arguments, bool embedded = false)
            {
                using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(10));
                while (!network.IsEnabled) await Task.Delay(10, timeout.Token);
                CheckOptions(true, "after exit", embedded);
                Check(File.ReadAllLines(runs).Single() == expected + arguments, "unexpected launch arguments");
                File.Delete(runs);
            }
            File.WriteAllText(hold, "");
            network.IsChecked = pasteboard.IsChecked = true;
            list.RaiseEvent(new MouseButtonEventArgs(Mouse.PrimaryDevice, 0, MouseButton.Left) {
                RoutedEvent = Control.MouseDoubleClickEvent, Source = list.ItemContainerGenerator.ContainerFromIndex(0)
            });
            Check(launch.IsEnabled && ((TextBlock)window.FindName("LaunchLabel")).Text == strings[locale]["Running"],
                  "switch to running app");
            var buttons = (StackPanel)launch.Parent;
            buttons.Measure(new Size(double.PositiveInfinity, double.PositiveInfinity));
            Check(buttons.DesiredSize.Width <= window.MinWidth - 300 - 52 - 16,
                  $"action row too wide at minimum size ({locale}, {buttons.DesiredSize.Width})");
            CheckOptions(false, "running app");
            list.SelectedIndex = 1;
            CheckOptions(true, "other app while running");
            list.SelectedIndex = 0;
            CheckOptions(false, "returned to running app");
            File.Delete(hold);
            await Finished(" --network client --local-pasteboard -- org.first");
            launch.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            await Finished(" -- org.first");
            pasteboard.IsChecked = true;
            launch.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            await Finished(" --local-pasteboard -- org.first");
            if (LibraryClient.HasIsolatedBoard)
            {
                Check(isolated.Visibility == Visibility.Visible &&
                      (string)isolated.Content == strings[locale]["UseIsolatedOnce"], "service option");
                pasteboard.IsChecked = true;
                isolated.IsChecked = true;
                Check(pasteboard.IsChecked == false, "exclusive board mode");
                launch.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                await Finished(" --isolated-pasteboard -- org.first");
            }
            ((ComboBox)window.FindName("Display")).SelectedIndex = 1;
            File.WriteAllText(fail, "");
            network.IsChecked = pasteboard.IsChecked = true;
            launch.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            await Finished(" --display 360x480 --network client --local-pasteboard -- org.first");
            File.Delete(fail);
            pasteboard.IsChecked = true;
            list.SelectedIndex = 2;
            CheckOptions(true, "built-in presenter", embedded: true);
            pasteboard.IsChecked = true; // A disabled control must not enable the runtime option.
            network.IsChecked = true;
            launch.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
            await Finished(" --network client -- org.embedded", embedded: true);
            list.SelectedIndex = 0;
            CheckOptions(true, "returned to UIKit");
            await client.Run("org.second", null); // Same default as --open shortcuts.
            await Finished(" -- org.second");
            // Optional integration with the built host, no IPA or iOS files needed.
            if (locale == "zh" && Environment.GetCommandLineArgs().Contains("--host-window"))
            {
                Console.WriteLine("Testing external host window");
                var hostName = System.Runtime.InteropServices.RuntimeInformation.OSArchitecture ==
                    System.Runtime.InteropServices.Architecture.Arm64 ? "iuwp-arm64.exe" : "iuwp.exe";
                var host = Path.Combine(Directory.CreateDirectory(Path.Combine(root, "build")).FullName, hostName);
                File.Copy(Path.Combine("build", hostName), host);
                var label = (TextBlock)window.FindName("LaunchLabel");
                var data = rows[0].App.Data;
                Notify(window, "OnActivated");
                network.IsChecked = pasteboard.IsChecked = true;
                using var child = Process.Start(new ProcessStartInfo(host) {
                    UseShellExecute = false, CreateNoWindow = true, WindowStyle = ProcessWindowStyle.Hidden,
                    RedirectStandardError = true,
                    ArgumentList = { "--window", "--reuse-window", "--bundle-id", "org.first",
                                     "--home", data, "--timeout-ms", "4500", Path.GetFullPath("build/traps"), "loop" }
                })!;
                using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(10));
                while (network.IsEnabled && !child.HasExited) await Task.Delay(20, timeout.Token);
                CheckOptions(false, "external window");
                Check(label.Text == strings[locale]["Running"], "external switch button");
                using var refused = Process.Start(new ProcessStartInfo(host) {
                    UseShellExecute = false, CreateNoWindow = true, RedirectStandardError = true,
                    ArgumentList = { "--window", "--exclusive-window", "--bundle-id", "org.first",
                                     "--home", data, "--timeout-ms", "1000", Path.GetFullPath("build/traps"), "loop" }
                })!;
                await refused.WaitForExitAsync(timeout.Token);
                Check(refused.ExitCode == 125 && (await refused.StandardError.ReadToEndAsync()).Contains("close the existing application window") &&
                      !child.HasExited, "an exclusive launch must never attach to the existing window");
                list.SelectedIndex = 1;
                CheckOptions(true, "unrelated directory");
                list.SelectedIndex = 0;
                CheckOptions(false, "external reselect");
                launch.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                while (!launch.IsEnabled) await Task.Delay(20, timeout.Token);
                Check(((TextBlock)window.FindName("Status")).Text ==
                      string.Format(strings[locale]["Reused"], "org.first") && !File.Exists(runs), "external activation");
                Notify(window, "OnDeactivated");
                await child.WaitForExitAsync(timeout.Token);
                Check(child.ExitCode == 125 && (await child.StandardError.ReadToEndAsync()).Contains("execution budget"),
                      "expected timed guest exit");
                launch.RaiseEvent(new RoutedEventArgs(Button.ClickEvent));
                Check(!launch.IsEnabled && !network.IsEnabled, "pending switch");
                while (!launch.IsEnabled) await Task.Delay(20, timeout.Token);
                Check(!File.Exists(runs), "stale switch relaunched the guest");
                Notify(window, "OnActivated");
                CheckOptions(true, "external exit");
                Check(label.Text == strings[locale]["OpenApp"], "external close button");
            }
            window.Close();
        }
    }
}
