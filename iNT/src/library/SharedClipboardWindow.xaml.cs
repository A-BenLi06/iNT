// SPDX-License-Identifier: GPL-3.0-or-later
using System.Windows;
using System.Windows.Controls;

namespace Iuwp.Library;

public partial class SharedClipboardWindow : Window
{
    public InstalledApp? Partner => Choice.SelectedItem as InstalledApp;

    public SharedClipboardWindow(InstalledApp first, IReadOnlyList<InstalledApp> partners)
    {
        InitializeComponent();
        DataContext = first;
        Choice.ItemsSource = partners;
    }

    private void SelectionChanged(object sender, SelectionChangedEventArgs e) => Confirm.IsEnabled = Partner != null;

    private void Open(object sender, RoutedEventArgs e)
    {
        if (Partner != null) DialogResult = true;
    }
}
