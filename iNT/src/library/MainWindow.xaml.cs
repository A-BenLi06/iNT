// SPDX-License-Identifier: GPL-3.0-or-later
using Microsoft.Win32;
using System.Collections.ObjectModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using static Iuwp.Library.App;

namespace Iuwp.Library;

public partial class MainWindow : Window
{
    private LibraryClient client;
    private Catalog catalog = new([], []);
    private readonly ObservableCollection<CatalogRow> rows = [];
    private readonly HashSet<string> running = new(StringComparer.OrdinalIgnoreCase);
    private readonly HashSet<string> switching = new(StringComparer.OrdinalIgnoreCase);
    private string selectionKey = "";
    private bool externalWindow;
    private bool busy;
    private InstalledApp? Selection => (Apps.SelectedItem as CatalogRow)?.App;
    private string? SizeOption => Display.SelectedValue as string;
    private string? LastId;

    public MainWindow(LibraryClient client, string? initialFile)
    {
        this.client = client;
        InitializeComponent();
        Apps.ItemsSource = rows;
        IsolatedOnce.Visibility = LibraryClient.HasIsolatedBoard ? Visibility.Visible : Visibility.Collapsed;
        SharedClipboard.Visibility = IsolatedOnce.Visibility;
        Title = "iNT · " + Text("LibraryTitle");
        Architecture.Text = RuntimeInformation.OSArchitecture.ToString().ToLowerInvariant();
        Display.DisplayMemberPath = "Key";
        Display.SelectedValuePath = "Value";
        var dimensions = new[] { "360x480", "360x540", "390x844", "520x340", "844x390" };
        Display.ItemsSource = new[] { KeyValuePair.Create(Text("Automatic"), "") }
            .Concat(dimensions.Select(x => KeyValuePair.Create(x.Replace("x", " × "), x))).ToArray();
        Display.SelectedIndex = 0;
        UpdateLaunch();
        // Only monitor the selected app while the library is in use. Opening
        // a shortcut doesn't create a child process owned by this window.
        var monitor = new System.Windows.Threading.DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
        monitor.Tick += (_, _) => RefreshWindow();
        Activated += (_, _) => { RefreshWindow(); monitor.Start(); };
        Deactivated += (_, _) => monitor.Stop();
        Closed += (_, _) => monitor.Stop();
        Loaded += async (_, _) => {
            await Reload();
            if (initialFile != null) await Import(initialFile);
        };
    }

    private void ShowError(Exception error)
    {
        if (!IsVisible) return;
        Status.Text = Text("Problem");
        MessageBox.Show(this, error.Message, Text("Problem"), MessageBoxButton.OK, MessageBoxImage.Warning);
    }

    private async Task WithLibrary(string message, Func<Task> operation)
    {
        if (busy) return;
        busy = true;
        Status.Text = message;
        Tools.IsEnabled = Details.IsEnabled = EmptyImport.IsEnabled = false;
        try { await operation(); }
        catch (Exception error) { ShowError(error); }
        finally
        {
            Tools.IsEnabled = Details.IsEnabled = EmptyImport.IsEnabled = true;
            busy = false;
            UpdateLaunch();
        }
    }

    private async Task ReadCatalog(string? identifier)
    {
        catalog = await client.List();
        Warnings.Visibility = catalog.Issues.Length == 0 ? Visibility.Collapsed : Visibility.Visible;
        Filter(identifier);
    }

    private Task Reload() => WithLibrary(Text("Loading"), async () => {
        await ReadCatalog(Selection?.Identifier);
        Status.Text = Text(Directory.Exists(client.Paths.Sysroot) ? "Ready" : "MissingSystem");
    });

    private void Filter(string? identifier)
    {
        var query = Search.Text.Trim();
        SearchHint.Visibility = Search.Text.Length == 0 ? Visibility.Visible : Visibility.Hidden;
        var visible = catalog.Apps.Where(a => a.Name.Contains(query, StringComparison.CurrentCultureIgnoreCase)
            || a.Identifier.Contains(query, StringComparison.OrdinalIgnoreCase)).ToArray();
        Count.Text = visible.Length.ToString();
        // Preserve WPF item identity when an installed app's metadata changes.
        var visibleIds = visible.Select(app => app.Identifier).ToHashSet(StringComparer.Ordinal);
        for (int index = rows.Count - 1; index >= 0; --index)
            if (!visibleIds.Contains(rows[index].App.Identifier)) rows.RemoveAt(index);
        var existing = rows.ToDictionary(row => row.App.Identifier, StringComparer.Ordinal);
        for (int index = 0; index < visible.Length; ++index)
        {
            var app = visible[index];
            if (!existing.TryGetValue(app.Identifier, out var row))
            {
                rows.Insert(index, new CatalogRow(app));
                continue;
            }
            row.Refresh(app);
            if (rows[index] != row) rows.Move(rows.IndexOf(row), index);
        }
        var selected = rows.FirstOrDefault(row => row.App.Identifier == identifier) ?? rows.FirstOrDefault();
        Apps.SelectedItem = selected;
        if (selected != null) Apps.ScrollIntoView(selected);
        if (!ReferenceEquals(Details.DataContext, selected?.App)) ShowSelection(selected?.App);
        EmptyPanel.Visibility = visible.Length > 0 ? Visibility.Collapsed : Visibility.Visible;
        EmptyLabel.Text = Text(catalog.Apps.Length == 0 ? "Empty" : "NoMatches");
        EmptyHint.Visibility = EmptyImport.Visibility = catalog.Apps.Length == 0 ? Visibility.Visible : Visibility.Collapsed;
    }

    private void ChooseBoard(object sender, RoutedEventArgs e)
    {
        if (sender == PasteboardOnce) IsolatedOnce.IsChecked = false;
        else PasteboardOnce.IsChecked = false;
    }

    private void Selected(object sender, SelectionChangedEventArgs e) => ShowSelection(Selection);

    private void ShowSelection(InstalledApp? app)
    {
        NetworkOnce.IsChecked = PasteboardOnce.IsChecked = IsolatedOnce.IsChecked = false;
        selectionKey = app != null ? ShortcutIdentity.AppId(app.Data) : "";
        Details.DataContext = app;
        GroupSettings.Visibility = app is { Embedded: false, Groups.Length: > 0 }
            ? Visibility.Visible : Visibility.Collapsed;
        Details.Visibility = app == null ? Visibility.Collapsed : Visibility.Visible;
        if (app != null && LastId != app.Identifier)
        {
            Display.SelectedIndex = 0;
            LastId = app.Identifier;
        }
        UpdateLaunch();
    }

    private void RefreshWindow()
    {
        var found = LibraryClient.HasWindow(selectionKey);
        if (found != externalWindow) UpdateLaunch(found);
    }

    private static bool HasSharedClipboardGrant(InstalledApp app) =>
        app is { Embedded: false, LaunchVersion: not null, PasteboardDefault: "isolated" };

    private bool HasOpenWindow(InstalledApp app) => running.Contains(app.Data) || switching.Contains(app.Data) ||
        LibraryClient.HasWindow(ShortcutIdentity.AppId(app.Data));

    private void UpdateLaunch(bool? found = null)
    {
        externalWindow = found ?? LibraryClient.HasWindow(selectionKey);
        var pending = Selection != null && switching.Contains(Selection.Data);
        var active = pending || externalWindow || (Selection != null && running.Contains(Selection.Data));
        if (active) NetworkOnce.IsChecked = PasteboardOnce.IsChecked = IsolatedOnce.IsChecked = false;
        Launch.IsEnabled = !busy && !pending && Selection != null;
        Uninstall.IsEnabled = Launch.IsEnabled && !active;
        NetworkOnce.IsEnabled = Launch.IsEnabled && !active;
        PasteboardOnce.IsEnabled = NetworkOnce.IsEnabled && Selection is { Embedded: false };
        IsolatedOnce.IsEnabled = PasteboardOnce.IsEnabled && IsolatedOnce.Visibility == Visibility.Visible;
        ClipboardSettings.Visibility = Selection is { Embedded: false, LaunchVersion: not null }
            ? Visibility.Visible : Visibility.Collapsed;
        ClipboardSettings.IsEnabled = !busy && ClipboardSettings.Visibility == Visibility.Visible;
        SharedClipboard.IsEnabled = !busy && !active && SharedClipboard.Visibility == Visibility.Visible &&
            Selection is { } app && HasSharedClipboardGrant(app);
        LaunchLabel.Text = Text(active ? "Running" : "OpenApp");
    }

    private void SearchChanged(object sender, TextChangedEventArgs e) => Filter(Selection?.Identifier);
    private async void RefreshClick(object sender, RoutedEventArgs e) => await Reload();
    private void IssuesClick(object sender, RoutedEventArgs e) =>
        MessageBox.Show(this, string.Join(Environment.NewLine, catalog.Issues.Take(12)), Text("Damaged"));

    private async void ImportClick(object sender, RoutedEventArgs e)
    {
        if (busy) return;
        var dialog = new OpenFileDialog { Filter = Text("IpaFile") + " (*.ipa)|*.ipa", Title = Text("Import") };
        if (dialog.ShowDialog(this) == true) await Import(dialog.FileName);
    }

    private Task Import(string file) => WithLibrary(Text("Importing", Path.GetFileName(file)), async () => {
        var (code, id) = await client.Install(file);
        var existing = code == LibraryClient.AlreadyInstalled;
        if (existing)
        {
            var name = catalog.Apps.FirstOrDefault(a => a.Identifier == id)?.Name ?? id;
            if (MessageBox.Show(this, Text("Update", name, Path.GetFileName(file)), Text("Import"),
                MessageBoxButton.YesNo, MessageBoxImage.Question, MessageBoxResult.No) != MessageBoxResult.Yes)
            {
                Status.Text = Text("Ready");
                return;
            }
            (_, id) = await client.Install(file, id);
        }
        Search.Clear();
        await ReadCatalog(id);
        var imported = catalog.Apps.FirstOrDefault(a => a.Identifier == id)
            ?? throw new InvalidDataException(Text("MissingApp", id));
        Status.Text = Text(existing ? "Updated" : "Imported", imported.Name);
    });

    private static string? DroppedFile(DragEventArgs e) =>
        e.Data.GetData(DataFormats.FileDrop) is string[] { Length: 1 } paths &&
        Path.GetExtension(paths[0]).Equals(".ipa", StringComparison.OrdinalIgnoreCase) ? paths[0] : null;

    private void OnDragOver(object sender, DragEventArgs e)
    {
        var allowed = !busy && DroppedFile(e) != null;
        e.Effects = allowed ? DragDropEffects.Copy : DragDropEffects.None;
        Overlay.Visibility = allowed ? Visibility.Visible : Visibility.Collapsed;
        e.Handled = true;
    }

    private void OnDragLeave(object sender, DragEventArgs e) => Overlay.Visibility = Visibility.Collapsed;

    private async void OnDrop(object sender, DragEventArgs e)
    {
        e.Handled = true;
        Overlay.Visibility = Visibility.Collapsed;
        if (busy) return;
        if (DroppedFile(e) is string file) await Import(file);
        else Status.Text = Text("InvalidDrop");
    }

    private void AppDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (e.ChangedButton == MouseButton.Left && e.OriginalSource is DependencyObject node &&
            ItemsControl.ContainerFromElement(Apps, node) is ListBoxItem { IsSelected: true })
            LaunchClick(sender, e);
    }

    private async void LaunchClick(object sender, RoutedEventArgs e)
    {
        if (busy || Selection is not { } app || switching.Contains(app.Data)) return;
        // A stale "Switch" action must never start a new guest after exit.
        if (externalWindow || LibraryClient.HasWindow(selectionKey) || running.Contains(app.Data))
        {
            switching.Add(app.Data);
            UpdateLaunch();
            try
            {
                if (await LibraryClient.Activate(app.Data))
                    Status.Text = Text("Reused", app.Name);
                else if (!running.Contains(app.Data))
                    Status.Text = Text("SwitchFailed", app.Name);
            }
            catch (Exception error) { ShowError(error); }
            finally { switching.Remove(app.Data); UpdateLaunch(); }
            return;
        }
        var allowNetwork = NetworkOnce.IsChecked == true;
        var localPasteboard = !app.Embedded && PasteboardOnce.IsChecked == true;
        var isolatedPasteboard = !app.Embedded && IsolatedOnce.IsEnabled && IsolatedOnce.IsChecked == true;
        var display = SizeOption;
        NetworkOnce.IsChecked = PasteboardOnce.IsChecked = IsolatedOnce.IsChecked = false;
        while (true)
        {
            running.Add(app.Data);
            UpdateLaunch();
            Status.Text = Text("Started", app.Name);
            try
            {
                var reused = await client.Run(app.Identifier, display, allowNetwork, localPasteboard, isolatedPasteboard);
                Status.Text = Text(reused ? "Reused" : "Closed", app.Name);
                return;
            }
            catch (Exception error)
            {
                if (!IsVisible) return;
                Status.Text = Text("Problem");
                var dialog = new LaunchFailureWindow(app.Name, error.Message) { Owner = this };
                if (dialog.ShowDialog() != true) return;
                allowNetwork = localPasteboard = isolatedPasteboard = false;
            }
            finally { running.Remove(app.Data); UpdateLaunch(); }
        }
    }

    private async void GroupClick(object sender, RoutedEventArgs e)
    {
        if (busy || Selection is not { Embedded: false, Groups.Length: > 0 } app) return;
        var dialog = new GroupWindow(app) { Owner = this };
        if (dialog.ShowDialog() != true || dialog.SelectedGroup == app.PrivateGroup) return;
        await WithLibrary(Text("SavingGroup"), async () => {
            await client.SetPrivateGroup(app.Identifier, dialog.SelectedGroup);
            await ReadCatalog(app.Identifier);
            Status.Text = Text("GroupSaved", app.Name);
        });
    }

    private async void ClipboardSettingsClick(object sender, RoutedEventArgs e)
    {
        if (busy || !ClipboardSettings.IsEnabled || Selection is not { LaunchVersion: { } version } app) return;
        var dialog = new ClipboardWindow(app) { Owner = this };
        if (dialog.ShowDialog() != true) return;
        await WithLibrary(Text("SavingClipboardDefault"), async () => {
            await client.SetPasteboardDefault(app.Identifier, version, dialog.Mode);
            await ReadCatalog(app.Identifier);
            Status.Text = Text("ClipboardDefaultSaved", app.Name);
        });
    }

    private async void SharedClipboardClick(object sender, RoutedEventArgs e)
    {
        if (!SharedClipboard.IsEnabled || Selection is not { } first || HasOpenWindow(first)) return;
        var partners = catalog.Apps.Where(app => app.Identifier != first.Identifier && HasSharedClipboardGrant(app) &&
            !HasOpenWindow(app)).ToArray();
        if (partners.Length == 0)
        {
            Status.Text = Text("SharedClipboardEligibility");
            return;
        }
        var dialog = new SharedClipboardWindow(first, partners) { Owner = this };
        if (dialog.ShowDialog() != true || dialog.Partner is not { } second) return;
        if (HasOpenWindow(first) || HasOpenWindow(second))
        {
            Status.Text = Text("SharedClipboardEligibility");
            return;
        }
        running.Add(first.Data);
        running.Add(second.Data);
        UpdateLaunch();
        Status.Text = Text("SharedClipboardStarted", first.Name, second.Name);
        try
        {
            await client.RunSharedText(first, second);
            Status.Text = Text("SharedClipboardClosed");
        }
        catch (Exception error) { ShowError(error); }
        finally
        {
            running.Remove(first.Data);
            running.Remove(second.Data);
            UpdateLaunch();
        }
    }

    private void DataClick(object sender, RoutedEventArgs e)
    {
        if (Selection is not { } app) return;
        try
        {
            if (!Directory.Exists(app.Data)) throw new DirectoryNotFoundException(app.Data);
            Process.Start(new ProcessStartInfo(app.Data) { UseShellExecute = true });
        }
        catch (Exception error) { ShowError(error); }
    }

    private async void UninstallClick(object sender, RoutedEventArgs e)
    {
        if (busy || Selection is not { } app || !Uninstall.IsEnabled) return;
        if (MessageBox.Show(this, Text("ConfirmUninstall", app.Name), Text("Uninstall"),
            MessageBoxButton.YesNo, MessageBoxImage.Question, MessageBoxResult.No) != MessageBoxResult.Yes) return;
        await WithLibrary(Text("Uninstalling", app.Name), async () => {
            var archive = await client.Uninstall(app.Identifier);
            await ReadCatalog(null);
            Status.Text = Text("Uninstalled", app.Name);
            if (IsVisible) MessageBox.Show(this, Text("UninstallArchive", archive), Text("Uninstall"));
        });
    }

    private void StartMenuClick(object sender, RoutedEventArgs e)
    {
        if (Selection is not { } app) return;
        try
        {
            var programs = Environment.GetFolderPath(Environment.SpecialFolder.Programs,
                Environment.SpecialFolderOption.Create);
            var path = client.AddToStartMenu(programs, app, SizeOption);
            Status.Text = Text("ShortcutSaved", path);
        }
        catch (Exception error) { ShowError(error); }
    }

    private void ShortcutClick(object sender, RoutedEventArgs e)
    {
        if (Selection is not { } app) return;
        var dialog = new SaveFileDialog {
            Title = Text("Shortcut"), Filter = Text("LinkFile") + " (*.lnk)|*.lnk",
            DefaultExt = ".lnk", AddExtension = true, DereferenceLinks = false, OverwritePrompt = false,
            FileName = LibraryClient.ShortcutStem(app)
        };
        try
        {
            if (dialog.ShowDialog(this) != true) return;
            var path = dialog.FileName;
            if (!path.EndsWith(".lnk", StringComparison.OrdinalIgnoreCase)) path += ".lnk";
            client.Shortcut(path, app, SizeOption);
            Status.Text = Text("ShortcutSaved", path);
        }
        catch (Exception error) { ShowError(error); }
    }

    private async void SettingsClick(object sender, RoutedEventArgs e)
    {
        var dialog = new SettingsWindow(client.Paths) { Owner = this };
        if (dialog.ShowDialog() != true) return;
        client = new LibraryClient(dialog.Result);
        catalog = new([], []);
        Search.Clear();
        Filter(null);
        await Reload();
    }

    private async void OnKey(object sender, KeyEventArgs e)
    {
        if (e.Key == Key.F5) { e.Handled = true; await Reload(); }
        else if (e.Key == Key.F && Keyboard.Modifiers == ModifierKeys.Control)
        {
            e.Handled = true;
            Search.Focus();
            Search.SelectAll();
        }
        else if (e.Key == Key.O && Keyboard.Modifiers == ModifierKeys.Control)
        {
            e.Handled = true;
            ImportClick(sender, e);
        }
        else if (e.Key == Key.Enter && (Apps.IsKeyboardFocusWithin || Search.IsKeyboardFocusWithin))
        {
            e.Handled = true;
            LaunchClick(sender, e);
        }
    }
}
