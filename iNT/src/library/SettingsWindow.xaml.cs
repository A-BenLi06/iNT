// SPDX-License-Identifier: GPL-3.0-or-later
using Microsoft.Win32;
using System.IO;
using System.Threading;
using System.Windows;
using System.Windows.Controls;

namespace Iuwp.Library;

public partial class SettingsWindow : Window
{
    private CancellationTokenSource? preparation;
    public Folders Result { get; private set; }
    public SettingsWindow(Folders paths)
    {
        InitializeComponent();
        Result = paths;
        LibraryPath.Text = paths.Library;
        SystemPath.Text = paths.Sysroot;
        PrepareButton.IsEnabled = SystemPreparation.Available;
        if (!PrepareButton.IsEnabled) PrepareButton.ToolTip = App.Text("MissingFirmwareTool");
        Closing += (_, e) => {
            if (preparation == null) return;
            preparation.Cancel();
            e.Cancel = true;
        };
    }

    private void Browse(TextBox box, string label)
    {
        var picker = new OpenFolderDialog { Title = App.Text(label) };
        if (Directory.Exists(box.Text)) picker.InitialDirectory = box.Text;
        if (picker.ShowDialog(this) == true) box.Text = picker.FolderName;
    }
    private void BrowseLibrary(object sender, RoutedEventArgs e) => Browse(LibraryPath, "AppsDirectory");
    private void BrowseSystem(object sender, RoutedEventArgs e) => Browse(SystemPath, "SysDirectory");
    private void SystemPathChanged(object sender, TextChangedEventArgs e)
    {
        if (SystemCheckStatus != null) SystemCheckStatus.Text = "";
    }
    private async void CheckSystem(object sender, RoutedEventArgs e)
    {
        var system = SystemPath.Text.Trim();
        CheckSystemButton.IsEnabled = false;
        PrepareButton.IsEnabled = false;
        SystemCheckStatus.Text = App.Text("CheckingSystem");
        try
        {
            await LibraryClient.CheckSystem(system);
            if (SystemPath.Text.Trim() == system) SystemCheckStatus.Text = App.Text("SystemCheckPassed");
        }
        catch (Exception ex)
        {
            if (SystemPath.Text.Trim() == system) SystemCheckStatus.Text = ex.Message;
        }
        finally
        {
            CheckSystemButton.IsEnabled = true;
            PrepareButton.IsEnabled = SystemPreparation.Available;
            if (SystemPath.Text.Trim() != system) SystemCheckStatus.Text = "";
        }
    }

    private async void PrepareSystem(object sender, RoutedEventArgs e)
    {
        var source = new OpenFileDialog { Title = App.Text("PrepareSystem"),
            Filter = App.Text("FirmwareFile") + " (*.ipsw)|*.ipsw" };
        if (source.ShowDialog(this) != true) return;
        var output = new OpenFolderDialog { Title = App.Text("ChooseRuntimeParent") };
        if (output.ShowDialog(this) != true) return;
        var target = Path.Combine(output.FolderName, Path.GetFileNameWithoutExtension(source.FileName) + " - iNT");
        using var cancellation = new CancellationTokenSource();
        preparation = cancellation;
        SystemPath.IsEnabled = BrowseSystemButton.IsEnabled = CheckSystemButton.IsEnabled =
            PrepareButton.IsEnabled = SaveButton.IsEnabled = CancelButton.IsCancel = false;
        try
        {
            var status = new Progress<string>(text => SystemCheckStatus.Text = text);
            await SystemPreparation.Prepare(source.FileName, target, status, cancellation.Token);
            SystemPath.Text = target;
            SystemCheckStatus.Text = App.Text("SystemPrepared");
        }
        catch (OperationCanceledException) { SystemCheckStatus.Text = App.Text("PreparationCancelled"); }
        catch (Exception ex) { SystemCheckStatus.Text = ex.Message; }
        finally
        {
            preparation = null;
            SystemPath.IsEnabled = BrowseSystemButton.IsEnabled = CheckSystemButton.IsEnabled =
                SaveButton.IsEnabled = CancelButton.IsCancel = true;
            PrepareButton.IsEnabled = SystemPreparation.Available;
        }
    }

    private void Cancel(object sender, RoutedEventArgs e)
    {
        preparation?.Cancel();
    }

    private void Save(object sender, RoutedEventArgs e)
    {
        try
        {
            Result = new(LibraryPath.Text.Trim(), SystemPath.Text.Trim());
            Result.Save();
            DialogResult = true;
        }
        catch (Exception ex) { MessageBox.Show(this, ex.Message, Title, MessageBoxButton.OK, MessageBoxImage.Warning); }
    }
}
