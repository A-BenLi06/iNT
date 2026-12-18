// SPDX-License-Identifier: GPL-3.0-or-later
using System.Windows;

namespace Iuwp.Library;

public partial class GroupWindow : Window
{
    public string? SelectedGroup => Choice.SelectedIndex > 0 ? (string)Choice.SelectedItem : null;

    public GroupWindow(InstalledApp app)
    {
        InitializeComponent();
        DataContext = app;
        Choice.Items.Add(App.Text("GroupOff"));
        foreach (var name in app.Groups ?? []) Choice.Items.Add(name);
        Choice.SelectedIndex = app.PrivateGroup == null ? 0 : Math.Max(0, Choice.Items.IndexOf(app.PrivateGroup));
    }

    private void Save(object sender, RoutedEventArgs e) => DialogResult = true;
}
