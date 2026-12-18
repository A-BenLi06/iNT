// SPDX-License-Identifier: GPL-3.0-or-later
using Microsoft.Win32;
using System.IO;
using System.Windows;
using System.Windows.Controls;

namespace Iuwp.Library;

public partial class SettingsWindow : Window
{
    public Folders Result { get; private set; }
    public SettingsWindow(Folders paths)
    {
        InitializeComponent();
        Result = paths;
        LibraryPath.Text = paths.Library;
        SystemPath.Text = paths.Sysroot;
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
            if (SystemPath.Text.Trim() != system) SystemCheckStatus.Text = "";
        }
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
