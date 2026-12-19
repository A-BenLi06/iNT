// SPDX-License-Identifier: GPL-3.0-or-later
using System.Windows;

namespace Iuwp.Library;

public partial class LaunchFailureWindow : Window
{
    public LaunchFailureWindow(string name, string diagnostic)
    {
        InitializeComponent();
        Summary.Text = App.Text("LaunchFailureSummary", name);
        Details.Text = diagnostic;
    }

    private void Retry(object sender, RoutedEventArgs e) => DialogResult = true;
}
