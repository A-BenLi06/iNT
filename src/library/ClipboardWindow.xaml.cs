// SPDX-License-Identifier: GPL-3.0-or-later
using System.Windows;

namespace Iuwp.Library;

public partial class ClipboardWindow : Window
{
    public string Mode => Choice.SelectedValue as string ?? "off";

    public ClipboardWindow(InstalledApp app)
    {
        InitializeComponent();
        DataContext = app;
        Isolated.IsEnabled = LibraryClient.HasIsolatedBoard;
        Choice.SelectedValue = app.PasteboardDefault ?? "off";
    }

    private void Save(object sender, RoutedEventArgs e) => DialogResult = true;
}
