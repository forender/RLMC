using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;

namespace RLMCLauncher.Services;

/// <summary>Custom dark modal dialog matching the RLMC Launcher visual theme.</summary>
public static class LauncherDialog
{
    public static MessageBoxResult Show(Window? owner, string message, string title,
        MessageBoxButton buttons = MessageBoxButton.OK, MessageBoxImage image = MessageBoxImage.None, bool topmost = false)
    {
        message = LauncherLocalization.Translate(message, LauncherLocalization.CurrentLanguage);
        title = LauncherLocalization.Translate(title, LauncherLocalization.CurrentLanguage);
        var dialog = new Window
        {
            Title = title,
            Width = 520,
            SizeToContent = SizeToContent.Height,
            MinHeight = 190,
            MaxHeight = 620,
            WindowStyle = WindowStyle.None,
            ResizeMode = ResizeMode.NoResize,
            AllowsTransparency = true,
            Background = Brushes.Transparent,
            ShowInTaskbar = false,
            Topmost = topmost,
            WindowStartupLocation = WindowStartupLocation.CenterOwner,
            Foreground = new SolidColorBrush(Color.FromRgb(231, 240, 247)),
            FontFamily = new FontFamily("Segoe UI")
        };

        if (owner is not null) dialog.Owner = owner;
        else dialog.WindowStartupLocation = WindowStartupLocation.CenterScreen;

        MessageBoxResult selectedResult = MessageBoxResult.Cancel;
        void Complete(MessageBoxResult result)
        {
            selectedResult = result;
            dialog.DialogResult = true;
        }
        var shell = new Border
        {
            Background = new SolidColorBrush(Color.FromRgb(15, 24, 35)),
            BorderBrush = new SolidColorBrush(Color.FromRgb(54, 78, 99)),
            BorderThickness = new Thickness(1),
            CornerRadius = new CornerRadius(16),
            Padding = new Thickness(22),
            Effect = new System.Windows.Media.Effects.DropShadowEffect
            {
                BlurRadius = 28, ShadowDepth = 0, Opacity = 0.48,
                Color = Colors.Black
            }
        };
        var root = new DockPanel();
        var header = new Grid { Margin = new Thickness(0, 0, 0, 16) };
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(38) });
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        header.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        var accent = image == MessageBoxImage.Error ? Color.FromRgb(224, 111, 119)
            : image == MessageBoxImage.Warning ? Color.FromRgb(225, 175, 89)
            : Color.FromRgb(88, 174, 207);
        header.Children.Add(new Border
        {
            Width = 30, Height = 30, CornerRadius = new CornerRadius(10),
            Background = new SolidColorBrush(Color.FromArgb(35, accent.R, accent.G, accent.B)),
            Child = new TextBlock
            {
                Text = image == MessageBoxImage.Error ? "!" : image == MessageBoxImage.Warning ? "⚠" : "i",
                Foreground = new SolidColorBrush(accent), FontSize = 16, FontWeight = FontWeights.Bold,
                HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center
            }
        });
        var heading = new TextBlock
        {
            Text = title, FontSize = 16, FontWeight = FontWeights.SemiBold,
            VerticalAlignment = VerticalAlignment.Center, TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(Color.FromRgb(239, 246, 251))
        };
        Grid.SetColumn(heading, 1);
        header.Children.Add(heading);
        var close = new Button
        {
            Content = "×", Width = 28, Height = 28, FontSize = 18,
            Background = Brushes.Transparent, Foreground = new SolidColorBrush(Color.FromRgb(145, 164, 180)),
            BorderThickness = new Thickness(0), Cursor = Cursors.Hand
        };
        close.Click += (_, _) => Complete(buttons == MessageBoxButton.YesNo ? MessageBoxResult.No : MessageBoxResult.Cancel);
        Grid.SetColumn(close, 2);
        header.Children.Add(close);
        DockPanel.SetDock(header, Dock.Top);
        root.Children.Add(header);

        var body = new TextBlock
        {
            Text = message, FontSize = 12, LineHeight = 19,
            Foreground = new SolidColorBrush(Color.FromRgb(179, 197, 211)),
            TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 0, 0, 22),
            MaxWidth = 470
        };
        var bodyScroll = new ScrollViewer
        {
            Content = body, MaxHeight = 420,
            VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
            HorizontalScrollBarVisibility = ScrollBarVisibility.Disabled
        };

        var buttonRow = new StackPanel
        {
            Orientation = Orientation.Horizontal, HorizontalAlignment = HorizontalAlignment.Right,
            Margin = new Thickness(0, 18, 0, 0)
        };
        Button MakeButton(string caption, bool primary, MessageBoxResult result)
        {
            var button = new Button
            {
                Content = caption, MinWidth = 104, Height = 36, Padding = new Thickness(16, 0, 16, 0),
                Margin = new Thickness(8, 0, 0, 0), FontSize = 11, FontWeight = FontWeights.SemiBold,
                Cursor = Cursors.Hand, IsDefault = primary,
                Style = Application.Current?.TryFindResource("SecondaryButton") as Style,
                Background = new SolidColorBrush(primary ? Color.FromRgb(35, 111, 145) : Color.FromRgb(28, 43, 58)),
                Foreground = new SolidColorBrush(Color.FromRgb(245, 250, 255)),
                BorderBrush = new SolidColorBrush(primary ? Color.FromRgb(64, 151, 183) : Color.FromRgb(58, 78, 96)),
                BorderThickness = new Thickness(1)
            };
            button.Click += (_, _) => Complete(result);
            return button;
        }

        if (buttons == MessageBoxButton.YesNo)
        {
            buttonRow.Children.Add(MakeButton(LauncherLocalization.Translate("Нет", LauncherLocalization.CurrentLanguage), false, MessageBoxResult.No));
            buttonRow.Children.Add(MakeButton(LauncherLocalization.Translate("Да", LauncherLocalization.CurrentLanguage), true, MessageBoxResult.Yes));
        }
        else if (buttons == MessageBoxButton.OKCancel)
        {
            buttonRow.Children.Add(MakeButton(LauncherLocalization.Translate("Отмена", LauncherLocalization.CurrentLanguage), false, MessageBoxResult.Cancel));
            buttonRow.Children.Add(MakeButton(LauncherLocalization.Translate("ОК", LauncherLocalization.CurrentLanguage), true, MessageBoxResult.OK));
        }
        else
            buttonRow.Children.Add(MakeButton(LauncherLocalization.Translate("Понятно", LauncherLocalization.CurrentLanguage), true, MessageBoxResult.OK));

        DockPanel.SetDock(buttonRow, Dock.Bottom);
        root.Children.Add(buttonRow);
        root.Children.Add(bodyScroll);
        shell.Child = root;
        dialog.Content = shell;
        dialog.PreviewKeyDown += (_, e) =>
        {
            if (e.Key == Key.Escape)
            {
                Complete(buttons == MessageBoxButton.YesNo ? MessageBoxResult.No : MessageBoxResult.Cancel);
                e.Handled = true;
            }
        };
        dialog.ShowDialog();
        return selectedResult;
    }
}
