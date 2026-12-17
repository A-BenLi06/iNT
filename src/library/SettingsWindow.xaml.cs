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
