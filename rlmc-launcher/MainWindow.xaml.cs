using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Reflection;
using System.Text.RegularExpressions;
using Microsoft.Win32;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Threading;
using RLMCLauncher.Models;
using RLMCLauncher.Services;

namespace RLMCLauncher;

public partial class MainWindow : Window
{
    private readonly LauncherPreferences _preferences;
    private readonly InputRouterService _router;
    private readonly DispatcherTimer _statusTimer;
    private readonly List<BalanceSetting> _balanceSettings = new();
    private bool _capturingHotkey;
    private bool _initializing = true;
    private bool _allowClose;
    private string _balancePath = BalanceConfiguration.DefaultPath;
    private int _installCurrentStep;
    private string _minecraftInstallRoute = string.Empty;
    private string? _rocketLeagueBinPath;
    private string? _bakkesPluginsPath;
    private TextBox? _rocketLeaguePathInput;
    private TextBox? _bakkesPluginsPathInput;
    private string _launchSide = string.Empty;
    private string _launchPlayerRole = string.Empty;
    private bool _launchGameReady;
    private bool _launchMatchReady;
    private bool _launchCommandsSent;
    private bool _launchMinecraftReady;
    private bool _launchShaderReady;
    private string _launchCommandResult = string.Empty;
    private bool _launchSyncDone;
    private bool _carPositionPrepared;
    private string _currentPage = string.Empty;
    private bool _lastMinecraftMode;
    private Dictionary<string, double> _savedBalanceValues = new(StringComparer.OrdinalIgnoreCase);
    private string _launchSyncResult = string.Empty;
    private bool _hostAutoOpenedAfterLaunch;
    private bool _inputWarningShownThisRun;
    private bool _minecraftHost;
    private bool _hostStatusCheckInProgress;

    // Preserve canonical UI strings across language changes. Different source
    // labels can share the same translation, so reverse lookup is not reliable.
    private readonly Dictionary<TextBlock, (string Source, string Last)> _localizedTextSources = new();
    private readonly Dictionary<ContentControl, (string Source, string Last)> _localizedContentSources = new();
    private readonly Dictionary<FrameworkElement, (string Source, string Last)> _localizedToolTipSources = new();

    public ObservableCollection<BalanceGroup> BalanceGroups { get; } = new();

    public MainWindow()
    {
        InitializeComponent();
        DataContext = this;
        _preferences = LauncherPreferences.Load();
        // Restore the persisted language BEFORE the first ShowPage call. ShowPage applies
        // localization, so the selector must never still be sitting on its XAML default (EN).
        _preferences.Language = LauncherPreferences.NormalizeLanguage(_preferences.Language);
        LauncherLocalization.CurrentLanguage = _preferences.Language;
        LanguageSelector.SelectedItem = LanguageSelector.Items.OfType<ComboBoxItem>()
            .FirstOrDefault(item => string.Equals(item.Tag?.ToString(), _preferences.Language, StringComparison.OrdinalIgnoreCase))
            ?? LanguageSelector.Items.OfType<ComboBoxItem>().First(item => item.Tag?.ToString() == "en");

        string routerCache = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "RLMC", "Launcher", "Router");
        bool wasPreviouslyUsed = _preferences.HasOpenedBefore || File.Exists(LauncherPreferences.SettingsPath) || Directory.Exists(routerCache);
        ShowPage(wasPreviouslyUsed ? "Input" : "Install");
        if (!_preferences.HasOpenedBefore)
        {
            _preferences.HasOpenedBefore = true;
            _preferences.Save();
        }
        string routerPath = RouterBinary.EnsureExtracted();
        _router = new InputRouterService(routerPath);
        _statusTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(1400) };
        _statusTimer.Tick += StatusTimer_Tick;
        AutoStartCheckBox.IsChecked = _preferences.AutoStartInputRouter;
        UpdateHotkeyLabels();
        InitializeBalanceSettings();
        _rocketLeagueBinPath = !string.IsNullOrWhiteSpace(_preferences.RocketLeagueBinPath)
            ? _preferences.RocketLeagueBinPath : FindRocketLeagueBinaryDirectory();
        _bakkesPluginsPath = !string.IsNullOrWhiteSpace(_preferences.BakkesPluginsPath)
            ? _preferences.BakkesPluginsPath : GetDefaultBakkesPluginsPath();
        InitializeInstallSteps();
        BuildLaunchView();
        _savedBalanceValues = _balanceSettings.ToDictionary(x => x.Key, x => x.Value, StringComparer.OrdinalIgnoreCase);
        SetBalanceDirtyIndicator(false);
        RefreshBalancePresetCode();
        BalancePathText.Text = FormatAppDataPath(_balancePath);
    }

    private void WindowMinimize_Click(object sender, RoutedEventArgs e) => WindowState = WindowState.Minimized;

    private void WindowMaximize_Click(object sender, RoutedEventArgs e)
    {
        WindowState = WindowState == WindowState.Maximized ? WindowState.Normal : WindowState.Maximized;
        WindowMaximizeButton.Content = WindowState == WindowState.Maximized ? "❐" : "□";
    }

    private void WindowClose_Click(object sender, RoutedEventArgs e) => Close();

    private void Window_StateChanged(object? sender, EventArgs e)
        => WindowMaximizeButton.Content = WindowState == WindowState.Maximized ? "❐" : "□";

    private static string FormatAppDataPath(string path)
    {
        const string marker = "AppData";
        int index = path.IndexOf(marker, StringComparison.OrdinalIgnoreCase);
        return index >= 0 ? path[index..] : path;
    }

    private async void Window_Loaded(object sender, RoutedEventArgs e)
    {
        _initializing = false;
        ApplyFullLocalization(_preferences.Language);
        if (_preferences.AutoStartInputRouter)
        {
            try
            {
                await _router.StartAsync(GetHotkeyVirtualKey(), _preferences.PauseHotkeyModifiers);
                FooterMessage.Text = LauncherLocalization.Translate("Ввод Minecraft запущен вместе с лаунчером", LauncherLocalization.CurrentLanguage);
            }
            catch (Exception ex)
            {
                FooterMessage.Text = LauncherLocalization.Translate("Ввод Minecraft не запущен", LauncherLocalization.CurrentLanguage);
                InputStatusDescription.Text = ex.Message;
                LauncherDialog.Show(this, ex.Message, "Не удалось запустить передачу управления", MessageBoxButton.OK, MessageBoxImage.Warning);
            }
        }
        _statusTimer.Start();
        await RefreshRouterStatusAsync();
        await RefreshHostAuthorityAsync();
    }

    private void InitializeBalanceSettings()
    {
        var values = BalanceConfiguration.ReadValues(_balancePath);
        _balanceSettings.Clear();
        BalanceGroups.Clear();

        foreach (var definition in BalanceConfiguration.Definitions)
        {
            double value = values.TryGetValue(definition.Key, out double stored) ? stored : definition.Default;
            var setting = new BalanceSetting(definition, value);
            setting.PropertyChanged += BalanceSetting_PropertyChanged;
            _balanceSettings.Add(setting);
        }

        var groupTitles = new (string Key, string Title)[]
        {
            ("vehicle", "Урон Rocket League машине"),
            ("liquids", "Вода и лава"),
            ("mobs", "Столкновения с мобами и игроками"),
            ("melee", "Ближний бой Стива"),
            ("arrows", "Стрелы и снаряды"),
            ("match", "Старт раунда")
        };
        foreach (var group in groupTitles)
            BalanceGroups.Add(new BalanceGroup(group.Title, _balanceSettings.Where(x => x.Definition.Group == group.Key).ToArray()));
    }

    private void InitializeInstallSteps()
    {
        // Step 5 was inserted after the old BakkesMod plugin installation step.
        // Migrate saved progress from older launcher versions exactly once.
        int savedStep = Math.Clamp(_preferences.InstallCurrentStep, 0, 9);
        if (_preferences.InstallStepVersion < 2 || _preferences.InstallStepVersion == 2)
        {
            if (_preferences.InstallStepVersion < 2 && savedStep >= 5) savedStep = Math.Min(9, savedStep + 1);
            _preferences.InstallStepVersion = 3;
            _preferences.InstallCurrentStep = savedStep;
            try { _preferences.Save(); }
            catch (Exception ex) { FooterMessage.Text = "Не удалось сохранить обновлённый прогресс установки: " + ex.Message; }
        }
        _installCurrentStep = savedStep;
        _minecraftInstallRoute = _preferences.MinecraftInstallRoute ?? string.Empty;
        RenderInstallSteps();
    }

    private void SaveInstallProgress()
    {
        _preferences.InstallCurrentStep = _installCurrentStep;
        _preferences.InstallStepVersion = 3;
        _preferences.MinecraftInstallRoute = _minecraftInstallRoute;
        _preferences.RocketLeagueBinPath = _rocketLeagueBinPath;
        _preferences.BakkesPluginsPath = _bakkesPluginsPath;
        _preferences.InstallCompleted = _installCurrentStep >= 9;
        try { _preferences.Save(); }
        catch (Exception ex) { FooterMessage.Text = LauncherLocalization.Translate("Не удалось сохранить прогресс установки: ", LauncherLocalization.CurrentLanguage) + ex.Message; }
    }

    private void RenderInstallSteps()
    {
        InstallStepsPanel.Children.Clear();
        var steps = new (string Title, string Preview, string Details)[]
        {
            ("Установить BakkesMod и ReShade", "Два установщика · RocketLeague.exe",
                "Нажми «Запустить установщик BakkesMod» и пройди установку. Затем нажми «Запустить установщик ReShade», выбери RocketLeague.exe в Binaries\\Win64 и установи ReShade с поддержкой Add-on. После закрытия каждого установщика вернись сюда.\n\nКогда оба компонента установлены, нажми «Следующий шаг»."),
            ("Первый запуск Rocket League без EAC", "Нужно один раз запустить игру без Easy Anti-Cheat и затем выйти",
                "Steam:\nНажми «Играть» и выбери запуск Rocket League без Easy Anti-Cheat. Дождись главного меню и полностью выйди из игры.\n\nEpic Games:\nОткрой Библиотеку, нажми три точки рядом с Rocket League и выбери «Запустить без EAC». Если такого пункта нет: три точки → Управление → Параметры запуска → введи -noeac. Дождись главного меню и полностью выйди из игры.\n\nБольше никаких действий в этом шаге не требуется."),
            ("Найти Rocket League и установить файлы ReShade", "Автопоиск · автоматическое копирование FX и Add-on",
                "Лаунчер автоматически ищет папку Binaries\\Win64 с RocketLeague.exe. Если папка найдена, проверь путь. Если лаунчер её не нашёл, нажми «Обзор» и выбери папку вручную. Затем нажми «Проверить путь и установить файлы» — лаунчер скопирует RLMC_Overlay.fx в reshade-shaders\\Shaders и RLMCOverlayAddon.addon64 рядом с RocketLeague.exe."),
            ("Установить плагины BakkesMod", "Автопоиск папки plugins · копирование двух DLL",
                "Лаунчер находит папку plugins BakkesMod. Если путь не найден автоматически, нажми «Обзор» и выбери её. Затем нажми «Проверить путь и установить плагины» — RLMCViewProbe.dll и CameraControl.dll будут скопированы автоматически из встроенных ресурсов."),
            ("Включи два плагина в BakkesMod", "Один раз включи их в настройках игры",
                "Открой Rocket League без EAC. Нажми F2, чтобы открыть настройки BakkesMod. Перейди во вкладку Plugins, открой PluginManager и включи оба пункта: RLMCViewProbe и cameracontrol. После этого можно закрыть настройки игры и перейти дальше."),
            ("Выбрать способ установки Minecraft", "Prism Launcher или другой лаунчер",
                "Выбери способ, которым пользуешься. Обе кнопки равнозначны: Prism Launcher — для готовой сборки; другой лаунчер — для ручной установки мода и мира. После выбора появятся соответствующие кнопки копирования и точные дальнейшие действия."),
            ("Установить готовую сборку в Prism Launcher", "Копирование готового RL-MC-Bridge.zip",
                "Нажми кнопку выбора папки и укажи место, куда сохранить готовый RL-MC-Bridge.zip. Затем открой Prism Launcher → «Добавить экземпляр» → «Импорт», выбери скопированный ZIP и дождись импорта. Запускай созданный экземпляр RLMC."),
            ("Подготовить обычный Minecraft без Prism", "Minecraft 1.21.11 · Fabric 0.19.5 · Fabric API · RLMC JAR · мир",
                "Сначала вручную создай отдельную сборку Minecraft 1.21.11 с Fabric Loader 0.19.5 и Fabric API и хотя бы один раз запусти её. Затем нажми кнопку ниже и выбери папку .minecraft ИМЕННО этой созданной сборки (не общую папку другого профиля). Лаунчер скопирует RLMC JAR в mods и RLMCworld.zip в saves. После этого запускай эту сборку.\n\nМир RLMC уже подготовлен в комплекте."),
            ("Проверить установку Minecraft", "Мод и мир скопированы в выбранный экземпляр",
                "Проверь, что RLMC JAR лежит в папке mods выбранной сборки, Fabric API установлен, а мир RLMC импортирован в saves именно этой сборки. Запусти её и убедись, что мир открывается.\n\nНе перезаписывай существующий мир с таким же именем.")
        };

        for (int i = 0; i < steps.Length; i++)
        {
            // Do not render the alternative Minecraft route at all: showing both
            // branches as disabled cards made the wizard look like two simultaneous installs.
            bool hiddenAlternative = (_minecraftInstallRoute == "Prism" && i is 7 or 8) ||
                                     (_minecraftInstallRoute == "Manual" && i == 6);
            if (hiddenAlternative) continue;
            bool skipped = false;
            bool completed = i < _installCurrentStep;
            bool active = i == _installCurrentStep;
            var card = new Border
            {
                Background = new SolidColorBrush(active ? Color.FromRgb(21, 43, 59) : completed ? Color.FromRgb(18, 42, 36) : Color.FromRgb(18, 29, 42)),
                BorderBrush = new SolidColorBrush(active ? Color.FromRgb(64, 145, 170) : completed ? Color.FromRgb(54, 117, 87) : Color.FromRgb(42, 59, 77)),
                BorderThickness = new Thickness(active ? 2 : 1),
                CornerRadius = new CornerRadius(12),
                Padding = new Thickness(active ? 17 : 13),
                Margin = new Thickness(0, 0, 0, 9),
                MinHeight = active ? 150 : 68,
                HorizontalAlignment = HorizontalAlignment.Stretch,
                Opacity = skipped ? 0.56 : active ? 1.0 : 0.92
            };
            var content = new StackPanel();
            var header = new Grid();
            header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(34) });
            header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            header.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            var number = new Border
            {
                Width = 27, Height = 27, CornerRadius = new CornerRadius(14),
                Background = new SolidColorBrush(active ? Color.FromRgb(45, 119, 151) : completed ? Color.FromRgb(42, 112, 78) : Color.FromRgb(38, 55, 72)),
                Child = new TextBlock { Text = completed ? "✓" : (i + 1).ToString(CultureInfo.InvariantCulture), Foreground = Brushes.White, FontWeight = FontWeights.Bold, FontSize = 12, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center }
            };
            header.Children.Add(number);
            var titleStack = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
            titleStack.Children.Add(new TextBlock { Text = steps[i].Title, FontSize = active ? 14 : 12, FontWeight = FontWeights.SemiBold, Foreground = (Brush)FindResource("TextBrush"), TextWrapping = TextWrapping.Wrap });
            titleStack.Children.Add(new TextBlock { Text = steps[i].Preview, FontSize = 10, Foreground = (Brush)FindResource("MutedBrush"), Margin = new Thickness(0, 3, 0, 0), TextWrapping = TextWrapping.Wrap });
            Grid.SetColumn(titleStack, 1);
            header.Children.Add(titleStack);
            var state = new TextBlock { Text = skipped ? "НЕ ВЫБРАНО" : completed ? "ГОТОВО" : active ? "ТЕКУЩИЙ ШАГ" : "ДАЛЕЕ", FontSize = 9, FontWeight = FontWeights.Bold, Foreground = (Brush)FindResource("MutedBrush"), VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(8, 0, 0, 0) };
            Grid.SetColumn(state, 2);
            header.Children.Add(state);
            content.Children.Add(header);

            if (active)
            {
                content.Children.Add(new Border { Height = 1, Background = new SolidColorBrush(Color.FromRgb(48, 73, 91)), Margin = new Thickness(0, 13, 0, 11) });
                content.Children.Add(new TextBlock { Text = steps[i].Details, FontSize = 11, Foreground = (Brush)FindResource("MutedBrush"), TextWrapping = TextWrapping.Wrap, LineHeight = 17 });
                AddInstallStepActions(content, i);
            }
            else if (completed)
            {
                content.Children.Add(new TextBlock { Text = "Этот шаг пройден.", FontSize = 10, Foreground = new SolidColorBrush(Color.FromRgb(139, 205, 166)), Margin = new Thickness(34, 7, 0, 0) });
            }
            else if (skipped)
            {
                content.Children.Add(new TextBlock { Text = "Альтернативная ветка установки.", FontSize = 10, Foreground = (Brush)FindResource("MutedBrush"), Margin = new Thickness(34, 7, 0, 0) });
            }
            else
            {
                content.Children.Add(new TextBlock { Text = "Следующий этап — нажми кнопку перехода после завершения текущего шага.", FontSize = 10, Foreground = (Brush)FindResource("MutedBrush"), Margin = new Thickness(34, 7, 0, 0), TextWrapping = TextWrapping.Wrap });
            }
            // The Border is the visible card; without assigning Child, all generated
            // TextBlocks and buttons remain detached and the card renders empty.
            card.Child = content;
            InstallStepsPanel.Children.Add(card);
        }

        if (_installCurrentStep >= 9)
        {
            InstallStepsPanel.Children.Add(new Border
            {
                Background = new SolidColorBrush(Color.FromRgb(18, 47, 38)), BorderBrush = new SolidColorBrush(Color.FromRgb(54, 117, 87)),
                BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(12), Padding = new Thickness(16),
                Child = new TextBlock { Text = "Маршрут установки пройден. Когда будут добавлены готовые DLL/JAR/ZIP-файлы, соответствующие шаги смогут выполнять полное копирование автоматически.", Foreground = new SolidColorBrush(Color.FromRgb(153, 220, 177)), FontSize = 11, TextWrapping = TextWrapping.Wrap }
            });
        }
        ApplyFullLocalization(LanguageSelector.SelectedItem is ComboBoxItem langItem ? langItem.Tag?.ToString() ?? "ru" : "ru");
    }

    private void ShowInstallGuideAgain_Click(object sender, RoutedEventArgs e)
    {
        if (LauncherDialog.Show(this,
                "Запустить мастер установки с самого начала? Весь прогресс и выбранная ветка Minecraft будут сброшены. Сохранённые пути Rocket League и BakkesMod останутся без изменений.",
                "Перезапуск инструкции", MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes)
            return;

        _installCurrentStep = 0;
        _minecraftInstallRoute = string.Empty;
        SaveInstallProgress();
        RenderInstallSteps();
        ShowPage("Install");
        FooterMessage.Text = LauncherLocalization.Translate("Инструкция запущена заново · пути папок сохранены", LauncherLocalization.CurrentLanguage);
    }

    private void AddInstallStepActions(StackPanel content, int step)
    {
        var actions = new StackPanel { Margin = new Thickness(0, 13, 0, 0) };
        if (step == 0)
        {
            var bakkes = new Button { Content = "Запустить установщик BakkesMod", Style = (Style)FindResource("PrimaryButton"), Margin = new Thickness(0, 0, 8, 7) };
            bakkes.Click += (_, _) => LaunchEmbeddedInstaller("BakkesModSetup.exe");
            var reshade = new Button { Content = "Запустить установщик ReShade", Style = (Style)FindResource("SecondaryButton"), Margin = new Thickness(0, 0, 8, 7) };
            reshade.Click += (_, _) => LaunchEmbeddedInstallerByPrefix("ReShade_Setup_");
            actions.Children.Add(bakkes); actions.Children.Add(reshade);
        }
        else if (step == 2)
        {
            content.Children.Add(new TextBlock
            {
                Text = "Папка Binaries\\Win64 с RocketLeague.exe:",
                FontSize = 10, Foreground = (Brush)FindResource("MutedBrush"),
                Margin = new Thickness(0, 12, 0, 5)
            });

            bool rocketFound = !string.IsNullOrWhiteSpace(_rocketLeagueBinPath) &&
                               File.Exists(Path.Combine(_rocketLeagueBinPath, "RocketLeague.exe"));
            var pathStatus = new TextBlock
            {
                Text = rocketFound ? "Папка найдена. Можно продолжать." : "Папка не найдена — укажи папку Binaries\\Win64 с RocketLeague.exe.",
                Foreground = new SolidColorBrush(rocketFound ? Color.FromRgb(82, 224, 139) : Color.FromRgb(225, 175, 89)),
                FontSize = 11, Margin = new Thickness(0, 2, 0, 7), TextWrapping = TextWrapping.Wrap
            };
            content.Children.Add(pathStatus);

            var pathRow = new DockPanel { LastChildFill = true };
            _rocketLeaguePathInput = null;
            var browse = new Button { Content = rocketFound ? "Изменить папку…" : "Обзор…", Style = (Style)FindResource("SecondaryButton"), Margin = new Thickness(0, 0, 0, 0), MinWidth = 112 };
            DockPanel.SetDock(browse, Dock.Right);
            if (!rocketFound)
            {
                _rocketLeaguePathInput = new TextBox
                {
                    Text = _rocketLeagueBinPath ?? string.Empty,
                    Style = (Style)FindResource("BalanceNumberBox"),
                    Width = double.NaN, MinWidth = 260, Height = 34, TextAlignment = TextAlignment.Left,
                    VerticalContentAlignment = VerticalAlignment.Center,
                    ToolTip = "Укажи папку, содержащую RocketLeague.exe"
                };
                _rocketLeaguePathInput.TextChanged += (_, _) =>
                {
                    _rocketLeagueBinPath = _rocketLeaguePathInput.Text.Trim().Trim('"');
                    SaveInstallProgress();
                    bool found = !string.IsNullOrWhiteSpace(_rocketLeagueBinPath) && File.Exists(Path.Combine(_rocketLeagueBinPath, "RocketLeague.exe"));
                    pathStatus.Text = LauncherLocalization.Translate(found ? "Папка найдена. Можно продолжать." : "Папка не найдена — укажи папку Binaries\\Win64 с RocketLeague.exe.", LauncherLocalization.CurrentLanguage);
                    pathStatus.Foreground = new SolidColorBrush(found ? Color.FromRgb(82, 224, 139) : Color.FromRgb(225, 175, 89));
                };
                pathRow.Children.Add(_rocketLeaguePathInput);
            }
            browse.Click += (_, _) =>
            {
                string? selected = ChooseFolder("Выбери папку Binaries\\Win64 с RocketLeague.exe", _rocketLeagueBinPath);
                if (selected is not null)
                {
                    _rocketLeagueBinPath = selected;
                    SaveInstallProgress();
                    RenderInstallSteps();
                }
            };
            pathRow.Children.Add(browse);
            content.Children.Add(pathRow);

            var installFiles = new Button { Content = "Проверить путь и установить файлы", Style = (Style)FindResource("PrimaryButton"), Margin = new Thickness(0, 9, 8, 7) };
            installFiles.Click += InstallRocketLeagueFiles_Click;
            actions.Children.Add(installFiles);
        }
        else if (step == 3)
        {
            content.Children.Add(new TextBlock
            {
                Text = "Папка plugins BakkesMod:",
                FontSize = 10, Foreground = (Brush)FindResource("MutedBrush"),
                Margin = new Thickness(0, 12, 0, 5)
            });

            bool bakkesFound = !string.IsNullOrWhiteSpace(_bakkesPluginsPath) && Directory.Exists(_bakkesPluginsPath);
            var pathStatus = new TextBlock
            {
                Text = bakkesFound ? "Папка найдена. Можно продолжать." : "Папка не найдена — укажи папку plugins BakkesMod.",
                Foreground = new SolidColorBrush(bakkesFound ? Color.FromRgb(82, 224, 139) : Color.FromRgb(225, 175, 89)),
                FontSize = 11, Margin = new Thickness(0, 2, 0, 7), TextWrapping = TextWrapping.Wrap
            };
            content.Children.Add(pathStatus);

            var pathRow = new DockPanel { LastChildFill = true };
            _bakkesPluginsPathInput = null;
            var browse = new Button { Content = bakkesFound ? "Изменить папку…" : "Обзор…", Style = (Style)FindResource("SecondaryButton"), Margin = new Thickness(0, 0, 0, 0), MinWidth = 112 };
            DockPanel.SetDock(browse, Dock.Right);
            if (!bakkesFound)
            {
                _bakkesPluginsPathInput = new TextBox
                {
                    Text = _bakkesPluginsPath ?? GetDefaultBakkesPluginsPath(),
                    Style = (Style)FindResource("BalanceNumberBox"),
                    Width = double.NaN, MinWidth = 260, Height = 34, TextAlignment = TextAlignment.Left,
                    VerticalContentAlignment = VerticalAlignment.Center,
                    ToolTip = "Укажи папку plugins BakkesMod"
                };
                _bakkesPluginsPathInput.TextChanged += (_, _) =>
                {
                    _bakkesPluginsPath = _bakkesPluginsPathInput.Text.Trim().Trim('"');
                    SaveInstallProgress();
                    bool found = !string.IsNullOrWhiteSpace(_bakkesPluginsPath) && Directory.Exists(_bakkesPluginsPath);
                    pathStatus.Text = LauncherLocalization.Translate(found ? "Папка найдена. Можно продолжать." : "Папка не найдена — укажи папку plugins BakkesMod.", LauncherLocalization.CurrentLanguage);
                    pathStatus.Foreground = new SolidColorBrush(found ? Color.FromRgb(82, 224, 139) : Color.FromRgb(225, 175, 89));
                };
                pathRow.Children.Add(_bakkesPluginsPathInput);
            }
            browse.Click += (_, _) =>
            {
                string? selected = ChooseFolder("Выбери папку plugins BakkesMod", _bakkesPluginsPath);
                if (selected is not null)
                {
                    _bakkesPluginsPath = selected;
                    SaveInstallProgress();
                    RenderInstallSteps();
                }
            };
            pathRow.Children.Add(browse);
            content.Children.Add(pathRow);

            var installPlugins = new Button { Content = "Проверить путь и установить плагины", Style = (Style)FindResource("PrimaryButton"), Margin = new Thickness(0, 9, 8, 7) };
            installPlugins.Click += InstallBakkesPlugins_Click;
            actions.Children.Add(installPlugins);
        }
        else if (step == 5)
        {
            var prism = new Button { Content = "У меня Prism Launcher", Style = (Style)FindResource("PrimaryButton"), Margin = new Thickness(0, 0, 8, 7) };
            prism.Click += (_, _) => { _minecraftInstallRoute = "Prism"; _installCurrentStep = 6; SaveInstallProgress(); RenderInstallSteps(); };
            var manual = new Button { Content = "У меня не Prism Launcher", Style = (Style)FindResource("PrimaryButton"), Margin = new Thickness(0, 0, 8, 7) };
            manual.Click += (_, _) => { _minecraftInstallRoute = "Manual"; _installCurrentStep = 7; SaveInstallProgress(); RenderInstallSteps(); };
            actions.Children.Add(prism);
            actions.Children.Add(manual);
        }
        else if (step == 6)
        {
            var install = new Button { Content = "Выбрать папку и скопировать сборку Prism", Style = (Style)FindResource("PrimaryButton"), Margin = new Thickness(0, 0, 8, 7) };
            install.Click += (_, _) => InstallPrismPack_Click(); actions.Children.Add(install);
        }
        else if (step == 7)
        {
            var install = new Button { Content = "Выбрать папку Minecraft и скопировать мод + мир", Style = (Style)FindResource("PrimaryButton"), Margin = new Thickness(0, 0, 8, 7) };
            install.Click += (_, _) => InstallManualMinecraft_Click(); actions.Children.Add(install);
            var open = new Button { Content = "Открыть папку .minecraft", Style = (Style)FindResource("SecondaryButton"), Margin = new Thickness(0, 0, 8, 7) };
            open.Click += (_, _) => OpenFolder(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), ".minecraft"));
            actions.Children.Add(open);
        }

        if (step != 5)
        {
            string nextLabel = step == 8 ? "Завершить маршрут" : "Следующий шаг";
            var next = new Button { Content = nextLabel, Style = (Style)FindResource("SecondaryButton"), Margin = new Thickness(0, 0, 0, 7) };
            next.Click += (_, _) => AdvanceInstallStep(step);
            actions.Children.Add(next);
        }
        content.Children.Add(actions);
    }

    private static string BuildResourceName(string fileName) => "RLMCLauncher.BuildResources." + fileName;

    private void LaunchEmbeddedInstaller(string fileName) => LaunchEmbeddedInstallerByPrefix(fileName);

    private void LaunchEmbeddedInstallerByPrefix(string fileNameOrPrefix)
    {
        string? resource = Assembly.GetExecutingAssembly().GetManifestResourceNames()
            .FirstOrDefault(n => n.StartsWith("RLMCLauncher.BuildResources." + fileNameOrPrefix, StringComparison.OrdinalIgnoreCase) && n.EndsWith(".exe", StringComparison.OrdinalIgnoreCase));
        if (resource is null)
        {
            string missingInstallerMessage = LauncherLocalization.CurrentLanguage == "en"
                ? $"Installer {fileNameOrPrefix}*.exe is not bundled. Place it in rlmc-launcher\\BuildResources and rebuild the launcher."
                : $"Установщик {fileNameOrPrefix}*.exe не встроен. Помести его в rlmc-launcher\\BuildResources и пересобери лаунчер.";
            LauncherDialog.Show(this, missingInstallerMessage, "Установщик не найден", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }
        string fileName = resource["RLMCLauncher.BuildResources.".Length..];
        string? path = ExtractBuildResource(fileName);
        if (path is null) return;
        try { Process.Start(new ProcessStartInfo { FileName = path, UseShellExecute = true }); }
        catch (Exception ex) { LauncherDialog.Show(this, ex.Message, "Не удалось запустить установщик", MessageBoxButton.OK, MessageBoxImage.Error); }
    }

    private static string? ExtractBuildResource(string fileName)
    {
        using Stream? source = Assembly.GetExecutingAssembly().GetManifestResourceStream(BuildResourceName(fileName));
        if (source is null) return null;
        string dir = Path.Combine(Path.GetTempPath(), "RLMCLauncher", "BuildResources"); Directory.CreateDirectory(dir);
        string path = Path.Combine(dir, fileName);
        using var target = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.Read); source.CopyTo(target);
        return path;
    }

    private bool CopyBuildResource(string fileName, string destination)
    {
        using Stream? source = Assembly.GetExecutingAssembly().GetManifestResourceStream(BuildResourceName(fileName));
        if (source is null) return false;
        Directory.CreateDirectory(Path.GetDirectoryName(destination)!);
        using var target = new FileStream(destination, FileMode.Create, FileAccess.Write, FileShare.None); source.CopyTo(target);
        return true;
    }

    private void InstallPrismPack_Click()
    {
        string? folder = ChooseFolder("Выбери папку для готового архива Prism", Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory));
        if (folder is null) return;
        string dest = Path.Combine(folder, "RL-MC-Bridge.zip");
        if (!CopyBuildResource("RL-MC-Bridge.zip", dest))
        {
            LauncherDialog.Show(this, "RL-MC-Bridge.zip не встроен. Помести готовую сборку в rlmc-launcher\\BuildResources и пересобери EXE.", "Архив сборки не найден", MessageBoxButton.OK, MessageBoxImage.Warning); return;
        }
        string archiveMessage = LauncherLocalization.Translate("Архив скопирован:\n", LauncherLocalization.CurrentLanguage) + dest + "\n\n" +
            LauncherLocalization.Translate("\n\nОткрой Prism Launcher → Добавить экземпляр → Импорт → выбери этот ZIP. После импорта запусти новый экземпляр.", LauncherLocalization.CurrentLanguage);
        LauncherDialog.Show(this, archiveMessage, "Сборка Prism подготовлена", MessageBoxButton.OK, MessageBoxImage.Information);
    }

    private void InstallManualMinecraft_Click()
    {
        string? root = ChooseFolder("Выбери папку экземпляра Minecraft (внутри должны быть mods и saves)", Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), ".minecraft"));
        if (root is null) return;
        string? jarName = Assembly.GetExecutingAssembly().GetManifestResourceNames().FirstOrDefault(n => n.StartsWith("RLMCLauncher.BuildResources.rlmc-bridge-capture-", StringComparison.OrdinalIgnoreCase) && n.EndsWith(".jar", StringComparison.OrdinalIgnoreCase));
        string? worldName = Assembly.GetExecutingAssembly().GetManifestResourceNames().FirstOrDefault(n => n.Equals(BuildResourceName("RLMCworld.zip"), StringComparison.Ordinal));
        bool jarCopied = false, worldCopied = false;
        if (jarName is not null)
        {
            string name = jarName["RLMCLauncher.BuildResources.".Length..];
            using Stream? src = Assembly.GetExecutingAssembly().GetManifestResourceStream(jarName);
            if (src is not null) { Directory.CreateDirectory(Path.Combine(root, "mods")); using var dst = File.Create(Path.Combine(root, "mods", name)); src.CopyTo(dst); jarCopied = true; }
        }
        if (worldName is not null) worldCopied = CopyBuildResource("RLMCworld.zip", Path.Combine(root, "saves", "RLMCworld.zip"));
        string message = LauncherLocalization.Translate($"Папка: {root}\n", LauncherLocalization.CurrentLanguage) +
            LauncherLocalization.Translate(jarCopied ? "RLMC JAR скопирован в mods.\n" : "RLMC JAR отсутствует в BuildResources.\n", LauncherLocalization.CurrentLanguage) +
            LauncherLocalization.Translate(worldCopied ? "RLMCworld.zip скопирован в saves.\n" : "RLMCworld.zip отсутствует в BuildResources.\n", LauncherLocalization.CurrentLanguage) + "\n" +
            LauncherLocalization.Translate("\nСоздай установку Minecraft 1.21.11, установи Fabric Loader 0.19.5 и Fabric API. Импортируй мир RLMC с датапаком rlmc_arena из RLMCworld.zip в saves, не перезаписывая существующие миры.", LauncherLocalization.CurrentLanguage);
        LauncherDialog.Show(this, message, "Установка Minecraft", MessageBoxButton.OK, jarCopied && worldCopied ? MessageBoxImage.Information : MessageBoxImage.Warning);
    }

    private string? ChooseFolder(string title, string? initialPath)
    {
        var dialog = new OpenFolderDialog
        {
            Title = LauncherLocalization.Translate(title, LauncherLocalization.CurrentLanguage),
            Multiselect = false,
            InitialDirectory = !string.IsNullOrWhiteSpace(initialPath) && Directory.Exists(initialPath)
                ? initialPath
                : Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles)
        };
        return dialog.ShowDialog(this) == true ? dialog.FolderName : null;
    }

    private void AdvanceInstallStep(int step)
    {
        if (step == 6) _installCurrentStep = 9;       // Prism branch complete
        else if (step == 7) _installCurrentStep = 8;  // Manual route: verify the copied mod/world
        else if (step == 8) _installCurrentStep = 9;
        else _installCurrentStep = Math.Min(9, step + 1);
        SaveInstallProgress();
        RenderInstallSteps();
        if (_installCurrentStep >= 9)
        {
            var answer = LauncherDialog.Show(this, "Основные шаги мастера установки пройдены. Перейти во вкладку «Запуск»?", "Установка RLMC", MessageBoxButton.YesNo, MessageBoxImage.Information);
            if (answer == MessageBoxResult.Yes) ShowPage("Launch");
        }
    }

    private void InstallRocketLeagueFiles_Click(object sender, RoutedEventArgs e)
    {
        _rocketLeagueBinPath = _rocketLeaguePathInput?.Text.Trim().Trim('"') ?? _rocketLeagueBinPath ?? FindRocketLeagueBinaryDirectory();
        if (string.IsNullOrWhiteSpace(_rocketLeagueBinPath) || !File.Exists(Path.Combine(_rocketLeagueBinPath, "RocketLeague.exe")))
        {
            FooterMessage.Text = LauncherLocalization.Translate("Укажи корректную папку Rocket League", LauncherLocalization.CurrentLanguage);
            LauncherDialog.Show(this, LauncherLocalization.Translate("Папка Rocket League не найдена или в ней нет RocketLeague.exe. Нужно указать, где она находится: выбери папку Binaries\\Win64, внутри которой лежит RocketLeague.exe.", LauncherLocalization.CurrentLanguage), "Папка Rocket League не найдена", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        string shaderPath = Path.Combine(_rocketLeagueBinPath, "reshade-shaders", "Shaders", "RLMC_Overlay.fx");
        bool shaderCopied = CopyEmbeddedResource("RLMCLauncher.Resources.RLMC_Overlay.fx", shaderPath);
        string addonPath = Path.Combine(_rocketLeagueBinPath, "RLMCOverlayAddon.addon64");
        bool addonCopied = CopyBuildResource("RLMCOverlayAddon.addon64", addonPath);
        SaveInstallProgress();
        if (InstallStepsPanel.Children.Count > 0) RenderInstallSteps();
        FooterMessage.Text = LauncherLocalization.Translate("Rocket League найдена: ", LauncherLocalization.CurrentLanguage) + _rocketLeagueBinPath;
        LauncherDialog.Show(this,
            LauncherLocalization.Translate("Rocket League найдена:\n", LauncherLocalization.CurrentLanguage) + _rocketLeagueBinPath + "\n\n" +
            LauncherLocalization.Translate(shaderCopied ? "RLMC_Overlay.fx скопирован в reshade-shaders\\Shaders.\n" : "Не удалось скопировать RLMC_Overlay.fx.\n", LauncherLocalization.CurrentLanguage) +
            LauncherLocalization.Translate(addonCopied ? "RLMCOverlayAddon.addon64 установлен." : "RLMCOverlayAddon.addon64 пока отсутствует в комплекте — плейсхолдер, файл не создан.", LauncherLocalization.CurrentLanguage),
            "Файлы ReShade", MessageBoxButton.OK, shaderCopied ? MessageBoxImage.Information : MessageBoxImage.Warning);
    }

    private void InstallBakkesPlugins_Click(object sender, RoutedEventArgs e)
    {
        _bakkesPluginsPath = _bakkesPluginsPathInput?.Text.Trim().Trim('"') ?? _bakkesPluginsPath ?? GetDefaultBakkesPluginsPath();
        if (string.IsNullOrWhiteSpace(_bakkesPluginsPath) || !Directory.Exists(_bakkesPluginsPath))
        {
            FooterMessage.Text = LauncherLocalization.Translate("Укажи существующую папку plugins BakkesMod", LauncherLocalization.CurrentLanguage);
            LauncherDialog.Show(this, LauncherLocalization.Translate("Папка plugins BakkesMod не найдена. Нужно указать, где она находится. Если BakkesMod ещё не установлен, сначала установи его, затем выбери папку plugins.", LauncherLocalization.CurrentLanguage), "Папка BakkesMod не найдена", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }
        SaveInstallProgress();
        string? viewProbe = Path.Combine(_bakkesPluginsPath, "RLMCViewProbe.dll");
        string? cameraControl = Path.Combine(_bakkesPluginsPath, "cameracontrol.dll");
        bool viewCopied = CopyBuildResource("RLMCViewProbe.dll", viewProbe);
        bool cameraCopied = CopyBuildResource("CameraControl.dll", cameraControl);
        bool folderExists = Directory.Exists(_bakkesPluginsPath);
        string status = !folderExists
            ? LauncherLocalization.Translate("Папка BakkesMod не найдена. После установки BakkesMod повтори проверку.", LauncherLocalization.CurrentLanguage)
            : LauncherLocalization.Translate($"Папка найдена: {_bakkesPluginsPath}\n", LauncherLocalization.CurrentLanguage) +
              LauncherLocalization.Translate(viewCopied ? "RLMCViewProbe.dll установлен.\n" : "RLMCViewProbe.dll пока не собран и не включён в комплект.\n", LauncherLocalization.CurrentLanguage) +
              LauncherLocalization.Translate(cameraCopied ? "cameracontrol.dll установлен." : "cameracontrol.dll пока не собран и не включён в комплект.", LauncherLocalization.CurrentLanguage);
        LauncherDialog.Show(this, status, "Плагины BakkesMod", MessageBoxButton.OK, folderExists ? MessageBoxImage.Information : MessageBoxImage.Warning);
    }

    private static string GetDefaultBakkesPluginsPath() => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "bakkesmod", "bakkesmod", "plugins");

    private static bool CopyEmbeddedResource(string resourceName, string destination)
    {
        using Stream? source = Assembly.GetExecutingAssembly().GetManifestResourceStream(resourceName);
        if (source is null) return false;
        string? directory = Path.GetDirectoryName(destination);
        if (string.IsNullOrWhiteSpace(directory)) return false;
        Directory.CreateDirectory(directory);
        using var target = new FileStream(destination, FileMode.Create, FileAccess.Write, FileShare.None);
        source.CopyTo(target);
        return true;
    }

    private static string? FindRocketLeagueBinaryDirectory()
    {
        var roots = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        void AddSteamRoot(string? root)
        {
            if (string.IsNullOrWhiteSpace(root)) return;
            root = root.Trim().Trim('"').Replace("\\\\", "\\", StringComparison.Ordinal);
            roots.Add(root);
            string libraries = Path.Combine(root, "steamapps", "libraryfolders.vdf");
            if (!File.Exists(libraries)) return;
            try
            {
                string text = File.ReadAllText(libraries);
                foreach (Match match in Regex.Matches(text, "\\\"path\\\"\\s+\\\"([^\\\"]+)\\\"", RegexOptions.IgnoreCase))
                    roots.Add(match.Groups[1].Value.Replace("\\\\", "\\", StringComparison.Ordinal));
            }
            catch { }
        }

        AddSteamRoot(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), "Steam"));
        AddSteamRoot(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Steam"));
        try
        {
            foreach (RegistryHive hive in new[] { RegistryHive.CurrentUser, RegistryHive.LocalMachine })
            using (RegistryKey baseKey = RegistryKey.OpenBaseKey(hive, RegistryView.Registry64))
            using (RegistryKey? key = baseKey.OpenSubKey(@"Software\Valve\Steam"))
                AddSteamRoot(key?.GetValue("SteamPath") as string ?? key?.GetValue("InstallPath") as string);
        }
        catch { }

        var candidates = new List<string>
        {
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Epic Games", "rocketleague", "Binaries", "Win64")
        };
        foreach (string root in roots)
            candidates.Add(Path.Combine(root, "steamapps", "common", "rocketleague", "Binaries", "Win64"));
        foreach (string candidate in candidates.Distinct(StringComparer.OrdinalIgnoreCase))
            if (File.Exists(Path.Combine(candidate, "RocketLeague.exe"))) return candidate;
        return null;
    }

    private async void StatusTimer_Tick(object? sender, EventArgs e)
    {
        await RefreshRouterStatusAsync();
        if (_currentPage == "Host") await RefreshHostAuthorityAsync();
    }

    private async Task RefreshRouterStatusAsync()
    {
        if (!_router.IsRunning)
        {
            SetRouterUi(false, false, false, File.Exists(_router.ExecutablePath)
                ? "Ввод Minecraft остановлен" : "Компонент ввода не найден; проверь rlmc-launcher-control.log в %TEMP%");
            return;
        }

        string? response = await _router.PingAsync();
        if (response is null || !response.StartsWith("OK RUNNING", StringComparison.Ordinal))
        {
            SetRouterUi(true, false, false, "Процесс запущен, управляющий канал переподключается");
            return;
        }

        bool paused = response.Contains("paused=1", StringComparison.Ordinal);
        bool mode = response.Contains("mode=1", StringComparison.Ordinal);
        string detail = paused ? "Пауза · обычный ввод Rocket League восстановлен" :
            mode ? "Minecraft получает управление · активный режим" : "Ожидает включения режима Minecraft";
        SetRouterUi(true, paused, mode, detail);
    }

    private void SetRouterUi(bool running, bool paused, bool minecraftMode, string detail)
    {
        detail = LauncherLocalization.Translate(detail, LauncherLocalization.CurrentLanguage);
        bool enteredMinecraftMode = running && !paused && minecraftMode && !_lastMinecraftMode;
        _lastMinecraftMode = running && !paused && minecraftMode;
        if (enteredMinecraftMode && !_inputWarningShownThisRun)
        {
            _inputWarningShownThisRun = true;
            Dispatcher.BeginInvoke(new Action(() => LauncherDialog.Show(this,
                "Input Router начал передавать клавиатуру и мышь в Minecraft. Пока режим активен, эти нажатия управляют Minecraft, а не Rocket League. Для временной паузы и возврата управления Rocket League нажми Ctrl+Shift+F8.",
                "Передача ввода в Minecraft включена", MessageBoxButton.OK, MessageBoxImage.Warning, topmost: true)));
        }
        Brush statusBrush = !running || paused
            ? new SolidColorBrush(Color.FromRgb(225, 175, 89))
            : (Brush)FindResource(minecraftMode ? "MinecraftGreenBrush" : "RocketBlueBrush");
        string status = !running ? "Остановлен" : paused ? "На паузе" : minecraftMode ? "Активен" : "Ожидает Minecraft";
        status = LauncherLocalization.Translate(status, LauncherLocalization.CurrentLanguage);

        HeaderStatusDot.Fill = statusBrush;
        SidebarStatusDot.Fill = statusBrush;
        InputStatusDot.Fill = statusBrush;
        HeaderStatusText.Text = LauncherLocalization.Translate("Ввод Minecraft: ", LauncherLocalization.CurrentLanguage) + status;
        SidebarStatusText.Text = status;
        InputStatusText.Text = status;
        InputStatusDescription.Text = detail;
        InputStartButton.Visibility = running ? Visibility.Collapsed : Visibility.Visible;
        InputPauseButton.Visibility = running ? Visibility.Visible : Visibility.Collapsed;
        string pauseButtonText = LauncherLocalization.Translate(paused ? "Продолжить" : "Пауза", LauncherLocalization.CurrentLanguage);
        InputPauseButton.Content = pauseButtonText;
        FooterMessage.Text = detail;
    }

    private Border CreateLaunchCard(string title, string description)
    {
        var stack = new StackPanel();
        stack.Children.Add(new TextBlock { Text = title, FontSize = 15, FontWeight = FontWeights.SemiBold });
        stack.Children.Add(new TextBlock
        {
            Text = description, Foreground = new SolidColorBrush(Color.FromRgb(174, 195, 207)),
            FontSize = 11, TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 7, 0, 0)
        });
        return new Border
        {
            Background = new SolidColorBrush(Color.FromRgb(18, 31, 45)),
            BorderBrush = new SolidColorBrush(Color.FromRgb(41, 66, 87)),
            BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(13),
            Padding = new Thickness(18), Margin = new Thickness(0, 0, 0, 12), Child = stack
        };
    }

    private Button CreateLaunchButton(string text, RoutedEventHandler click, bool primary = false)
    {
        var button = new Button
        {
            Content = text,
            Style = (Style)FindResource(primary ? "PrimaryButton" : "SecondaryButton"),
            Margin = new Thickness(0, 12, 8, 0),
            MinWidth = 150,
            HorizontalAlignment = HorizontalAlignment.Left
        };
        button.Click += click;
        return button;
    }

    private static TextBlock CreateLaunchHint(string text, Color? color = null)
        => new()
        {
            Text = text, FontSize = 11, TextWrapping = TextWrapping.Wrap,
            Foreground = new SolidColorBrush(color ?? Color.FromRgb(145, 161, 181)),
            Margin = new Thickness(0, 10, 0, 0)
        };

    private void BuildLaunchView()
    {
        LaunchView.Children.Clear();
        var restartGuideButton = new Button { Content = "Запустить инструкцию заново", Style = (Style)FindResource("SecondaryButton"), HorizontalAlignment = HorizontalAlignment.Left, Margin = new Thickness(0, 0, 0, 14) };
        restartGuideButton.Click += (_, _) => RestartLaunchGuide_Click();
        LaunchView.Children.Add(restartGuideButton);
        bool reshadePresent = !string.IsNullOrWhiteSpace(_rocketLeagueBinPath) && File.Exists(Path.Combine(_rocketLeagueBinPath, "dxgi.dll"));
        var reshadeCard = new Border { Background = new SolidColorBrush(Color.FromRgb(18, 29, 42)), BorderBrush = new SolidColorBrush(reshadePresent ? Color.FromRgb(54, 117, 87) : Color.FromRgb(64, 145, 170)), BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(12), Padding = new Thickness(15), Margin = new Thickness(0, 0, 0, 10) };
        var reshadeContent = new StackPanel();
        reshadeContent.Children.Add(new TextBlock { Text = "ПРОВЕРКА RESHADE ПЕРЕД ЗАПУСКОМ", FontSize = 10, FontWeight = FontWeights.Bold, Foreground = (Brush)FindResource("MutedBrush") });
        reshadeContent.Children.Add(new TextBlock { Text = reshadePresent ? "ReShade обнаружен (dxgi.dll)." : "ReShade не обнаружен рядом с RocketLeague.exe.", FontSize = 12, Margin = new Thickness(0, 5, 0, 8), Foreground = (Brush)FindResource("TextBrush") });
        if (!reshadePresent)
        {
            reshadeContent.Children.Add(CreateLaunchButton("Установить ReShade и скопировать файлы RLMC", (_, _) => InstallLaunchReShade(), true));
            reshadeContent.Children.Add(new TextBlock { Text = "Сначала укажи путь к RocketLeague.exe во вкладке установки. Кнопка запускает встроенный установщик и устанавливает FX/Add-on после его завершения.", FontSize = 10, Foreground = (Brush)FindResource("MutedBrush"), TextWrapping = TextWrapping.Wrap, Margin = new Thickness(0, 6, 0, 0) });
        }
        else reshadeContent.Children.Add(CreateLaunchHint("Проверка пройдена — установка ReShade пропущена.", Color.FromRgb(82, 224, 139)));
        reshadeCard.Child = reshadeContent; LaunchView.Children.Add(reshadeCard);
        int activeStep = !_launchGameReady ? 0
            : string.IsNullOrEmpty(_launchSide) || !_launchMatchReady ? 1
            : !_launchCommandsSent ? 2
            : !_launchMinecraftReady ? 3
            : string.IsNullOrEmpty(_launchPlayerRole) ? 4
            : !_launchShaderReady ? 5
            : _launchPlayerRole == "Steve" && !_launchSyncDone ? 6 : _launchPlayerRole == "Car" && !_carPositionPrepared ? 7 : 8;

        var stepTitles = new[]
        {
            ("Запусти Rocket League", "Без Easy Anti-Cheat · дождись главного меню"),
            ("Создай матч или подключись к другу", "Выбери обычную арену"),
            ("Подготовь Rocket League для RLMC", "Подготовка к совместной игре"),
            ("Открой Minecraft-мир RLMC", "Или подключись к миру друга"),
            ("Выбери, кем будешь играть", "Стив или машина"),
            ("Настрой изображение игры", "Включи или выключи эффект RLMC"),
            ("Совмести положение Стива", "Этот шаг нужен только игроку за Стива"),
            ("Подготовь позицию игрока за машину", "Только для игрока, управляющего машиной")
        };

        for (int i = 0; i < stepTitles.Length; i++)
        {
            bool completed = i < activeStep;
            bool active = i == activeStep;
            var card = new Border
            {
                Background = new SolidColorBrush(active ? Color.FromRgb(21, 43, 59) : completed ? Color.FromRgb(18, 42, 36) : Color.FromRgb(18, 29, 42)),
                BorderBrush = new SolidColorBrush(active ? Color.FromRgb(64, 145, 170) : completed ? Color.FromRgb(54, 117, 87) : Color.FromRgb(42, 59, 77)),
                BorderThickness = new Thickness(active ? 2 : 1),
                CornerRadius = new CornerRadius(12),
                Padding = new Thickness(active ? 17 : 13),
                Margin = new Thickness(0, 0, 0, 9),
                MinHeight = active ? 150 : 68,
                HorizontalAlignment = HorizontalAlignment.Stretch,
                Opacity = active || completed ? 1.0 : 0.92
            };
            var content = new StackPanel();
            var header = new Grid();
            header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(34) });
            header.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            header.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            var number = new Border
            {
                Width = 27, Height = 27, CornerRadius = new CornerRadius(14),
                Background = new SolidColorBrush(active ? Color.FromRgb(45, 119, 151) : completed ? Color.FromRgb(42, 112, 78) : Color.FromRgb(38, 55, 72)),
                Child = new TextBlock { Text = completed ? "✓" : (i + 1).ToString(CultureInfo.InvariantCulture), Foreground = Brushes.White, FontWeight = FontWeights.Bold, FontSize = 12, HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center }
            };
            header.Children.Add(number);
            var titleStack = new StackPanel { VerticalAlignment = VerticalAlignment.Center };
            titleStack.Children.Add(new TextBlock { Text = stepTitles[i].Item1, FontSize = active ? 14 : 12, FontWeight = FontWeights.SemiBold, Foreground = (Brush)FindResource("TextBrush"), TextWrapping = TextWrapping.Wrap });
            titleStack.Children.Add(new TextBlock { Text = stepTitles[i].Item2, FontSize = 10, Foreground = (Brush)FindResource("MutedBrush"), Margin = new Thickness(0, 3, 0, 0), TextWrapping = TextWrapping.Wrap });
            Grid.SetColumn(titleStack, 1);
            header.Children.Add(titleStack);
            string stateText = completed ? "ГОТОВО" : active ? "ТЕКУЩИЙ ШАГ" : "ДАЛЕЕ";
            var state = new TextBlock { Text = stateText, FontSize = 9, FontWeight = FontWeights.Bold, Foreground = (Brush)FindResource("MutedBrush"), VerticalAlignment = VerticalAlignment.Center, Margin = new Thickness(8, 0, 0, 0) };
            Grid.SetColumn(state, 2);
            header.Children.Add(state);
            content.Children.Add(header);

            if (active)
            {
                content.Children.Add(new Border { Height = 1, Background = new SolidColorBrush(Color.FromRgb(48, 73, 91)), Margin = new Thickness(0, 13, 0, 11) });
                switch (i)
                {
                    case 0:
                        content.Children.Add(new TextBlock { Text = "Открой Rocket League без Easy Anti-Cheat (EAC). Дождись главного меню и проверь, что BakkesMod запустился вместе с игрой.", FontSize = 11, Foreground = (Brush)FindResource("MutedBrush"), TextWrapping = TextWrapping.Wrap, LineHeight = 17 });
                        content.Children.Add(CreateLaunchButton("Rocket League запущена без EAC", (_, _) => { _launchGameReady = true; BuildLaunchView(); }, true));
                        break;
                    case 1:
                        content.Children.Add(new TextBlock { Text = "Если ты создаёшь игру, выбери локальный матч и обычную арену. Если играешь с другом — подключись к его матчу. Специальные режимы и пользовательские арены пока не подходят.", FontSize = 11, Foreground = (Brush)FindResource("MutedBrush"), TextWrapping = TextWrapping.Wrap, LineHeight = 17 });
                        var sideButtons = new WrapPanel();
                        sideButtons.Children.Add(CreateLaunchButton("Я создаю матч", (_, _) => { _launchSide = "Host"; ResetLaunchAfterSideChange(); BuildLaunchView(); }, _launchSide == "Host"));
                        sideButtons.Children.Add(CreateLaunchButton("Я подключаюсь к матчу", (_, _) => { _launchSide = "Client"; ResetLaunchAfterSideChange(); BuildLaunchView(); }, _launchSide == "Client"));
                        content.Children.Add(sideButtons);
                        if (_launchSide == "Host")
                            content.Children.Add(CreateLaunchButton("Я создал матч", (_, _) => { _launchMatchReady = true; BuildLaunchView(); }, true));
                        else if (_launchSide == "Client")
                            content.Children.Add(CreateLaunchButton("Я подключился к матчу", (_, _) => { _launchMatchReady = true; BuildLaunchView(); }, true));
                        break;
                    case 2:
                        content.Children.Add(new TextBlock { Text = "Нажми кнопку ниже. Лаунчер подготовит Rocket League к работе с миром Minecraft. Игра должна быть запущена, оба дополнения BakkesMod включены.", FontSize = 11, Foreground = (Brush)FindResource("MutedBrush"), TextWrapping = TextWrapping.Wrap, LineHeight = 17 });
                        content.Children.Add(CreateLaunchHint(_launchCommandsSent ? "Всё готово. Можно продолжать." : "Нажми кнопку, когда Rocket League будет готова.", _launchCommandsSent ? Color.FromRgb(82, 224, 139) : null));
                        var setup = CreateLaunchButton("Подготовить Rocket League", RunLaunchCommands_Click, true);
                        setup.IsEnabled = _launchGameReady && _launchMatchReady;
                        content.Children.Add(setup);
                        break;
                    case 3:
                        string worldInstruction = _launchSide == "Client" ? "Запусти Minecraft и подключись к миру друга." : "Открой Minecraft и загрузи подготовленный мир RLMC.";
                        content.Children.Add(new TextBlock { Text = worldInstruction + " Дождись полной загрузки мира.", FontSize = 11, Foreground = (Brush)FindResource("MutedBrush"), TextWrapping = TextWrapping.Wrap, LineHeight = 17 });
                        content.Children.Add(CreateLaunchButton(_launchSide == "Client" ? "Я подключился к миру друга" : "Я открыл мир RLMC", (_, _) => { _launchMinecraftReady = true; BuildLaunchView(); }, true));
                        break;
                    case 4:
                        content.Children.Add(new TextBlock { Text = "Выбери свой способ игры. Если хочешь управлять Стивом — выбери первый вариант. Если будешь играть только на машине — второй.", FontSize = 11, Foreground = (Brush)FindResource("MutedBrush"), TextWrapping = TextWrapping.Wrap, LineHeight = 17 });
                        var roleButtons = new WrapPanel();
                        roleButtons.Children.Add(CreateLaunchButton("Я играю за Стива", (_, _) => { _launchPlayerRole = "Steve"; _launchShaderReady = false; _launchSyncDone = false; _launchSyncResult = string.Empty; BuildLaunchView(); }, _launchPlayerRole == "Steve"));
                        roleButtons.Children.Add(CreateLaunchButton("Я играю за машину", SelectCarRole_Click, _launchPlayerRole == "Car"));
                        content.Children.Add(roleButtons);
                        break;
                    case 5:
                        string shaderText = _launchPlayerRole == "Steve"
                            ? "Если играешь за Стива, включи эффект RLMC_HUD_And_Hand в меню ReShade (обычно оно открывается клавишей Home)."
                            : "Если играешь за машину, выключи эффект RLMC_HUD_And_Hand в меню ReShade (обычно оно открывается клавишей Home).";
                        content.Children.Add(new TextBlock { Text = shaderText, FontSize = 11, Foreground = (Brush)FindResource("MutedBrush"), TextWrapping = TextWrapping.Wrap, LineHeight = 17 });
                        content.Children.Add(CreateLaunchButton("Я настроил ReShade", (_, _) => { _launchShaderReady = true; BuildLaunchView(); }, true));
                        break;
                    case 6:
                        if (_launchPlayerRole == "Steve")
                        {
                            content.Children.Add(new TextBlock { Text = "Убедись, что мир Minecraft загружен и Стив стоит на нужном месте.\n\nНажми кнопку — лаунчер совместит его положение с Rocket League и вернёт тебя в игру.\n\nПозже обычный режим можно вернуть во вкладке «Ввод Minecraft» кнопкой «Вернуть машину Rocket League».", FontSize = 11, Foreground = (Brush)FindResource("MutedBrush"), TextWrapping = TextWrapping.Wrap, LineHeight = 17 });
                            content.Children.Add(CreateLaunchButton("Совместить Стива с Rocket League", SyncCenter_Click, true));
                        }
                        else
                        {
                            content.Children.Add(CreateLaunchHint("Для игрока за машиной синхронизация центра не требуется. Шаг автоматически считается пройденным.", Color.FromRgb(82, 224, 139)));
                            content.Children.Add(CreateLaunchButton("Завершить запуск", (_, _) => { _launchSyncDone = true; BuildLaunchView(); ShowPage("Host"); }, true));
                        }
                        break;
                }
            }
            else if (completed)
            {
                string summary = i switch
                {
                    0 => "Rocket League запущена без EAC.",
                    1 => _launchSide == "Host" ? "Ты создал матч." : "Ты подключился к матчу друга.",
                    2 => "Rocket League подготовлена для RLMC.",
                    3 => "Minecraft-мир загружен.",
                    4 => _launchPlayerRole == "Steve" ? "Выбрана роль Стива." : "Выбрана роль машины.",
                    5 => "Изображение игры настроено.",
                    6 => _launchPlayerRole == "Car" ? "Для машины этот шаг не нужен." : "Положение Стива подготовлено.",
                    7 => _launchPlayerRole == "Car" ? "Позиция игрока за машину подготовлена." : "Этот шаг не требуется игроку за Стива.",
                    _ => "Шаг пройден."
                };
                content.Children.Add(new TextBlock { Text = summary, FontSize = 10, Foreground = new SolidColorBrush(Color.FromRgb(139, 205, 166)), Margin = new Thickness(34, 7, 0, 0), TextWrapping = TextWrapping.Wrap });
            }
            else
            {
                content.Children.Add(new TextBlock { Text = "Следующий этап — сначала заверши предыдущий шаг.", FontSize = 10, Foreground = (Brush)FindResource("MutedBrush"), Margin = new Thickness(34, 7, 0, 0), TextWrapping = TextWrapping.Wrap });
            }

            card.Child = content;
            LaunchView.Children.Add(card);
        }

        if (activeStep >= 8)
        {
            if (!_hostAutoOpenedAfterLaunch && _currentPage == "Launch")
            {
                _hostAutoOpenedAfterLaunch = true;
                Dispatcher.BeginInvoke(new Action(() => ShowPage("Host")), DispatcherPriority.Background);
            }
            LaunchView.Children.Add(new Border
            {
                Background = new SolidColorBrush(Color.FromRgb(18, 47, 38)), BorderBrush = new SolidColorBrush(Color.FromRgb(54, 117, 87)),
                BorderThickness = new Thickness(1), CornerRadius = new CornerRadius(12), Padding = new Thickness(16),
                Child = new TextBlock { Text = "Всё готово! Можно играть. Лаунчер больше не нужен — Minecraft и Rocket League продолжат работать вместе.", Foreground = new SolidColorBrush(Color.FromRgb(153, 220, 177)), FontSize = 11, TextWrapping = TextWrapping.Wrap }
            });
        }
        ApplyFullLocalization(LanguageSelector.SelectedItem is ComboBoxItem langItem ? langItem.Tag?.ToString() ?? "ru" : "ru");
    }

    private async void PrepareCarPlayerPosition_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            using var client = new System.Net.Sockets.TcpClient();
            await client.ConnectAsync("127.0.0.1", 31419);
            using var stream = client.GetStream();
            using var writer = new StreamWriter(stream, System.Text.Encoding.UTF8, 1024, leaveOpen: true);
            using var reader = new StreamReader(stream, System.Text.Encoding.UTF8, false, 1024, leaveOpen: true);
            await writer.WriteLineAsync("TELEPORT_SELF"); await writer.FlushAsync();
            string response = await reader.ReadLineAsync() ?? "";
            if (!response.StartsWith("OK", StringComparison.Ordinal)) throw new InvalidOperationException(response);
            _carPositionPrepared = true;
            FooterMessage.Text = LauncherLocalization.Translate("Позиция игрока за машину подготовлена. Больше не двигайся в Minecraft.", LauncherLocalization.CurrentLanguage);
            BuildLaunchView();
            await Task.Delay(100); FocusRocketLeagueWindow();
        }
        catch (Exception ex) { LauncherDialog.Show(this, ex.Message, "Не удалось подготовить позицию игрока", MessageBoxButton.OK, MessageBoxImage.Warning); }
    }

    private void RestartLaunchGuide_Click()
    {
        if (LauncherDialog.Show(this, "Запустить инструкцию подготовки к игре заново? Текущий прогресс запуска будет сброшен.", "Перезапуск инструкции", MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes) return;
        _launchSide = _launchPlayerRole = string.Empty;
        _launchGameReady = _launchMatchReady = _launchCommandsSent = _launchMinecraftReady = _launchShaderReady = _launchSyncDone = false;
        _carPositionPrepared = false;
        _launchSyncResult = string.Empty; _launchCommandResult = string.Empty; _hostAutoOpenedAfterLaunch = false;
        ShowPage("Launch");
    }

    private async void SelectCarRole_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            if (_router.IsRunning)
            {
                await _router.StopAsync();
                await RefreshRouterStatusAsync();
                FooterMessage.Text = LauncherLocalization.Translate("Передача управления Minecraft остановлена для игры за машину", LauncherLocalization.CurrentLanguage);
            }
            _launchPlayerRole = "Car";
            _launchShaderReady = false;
            _launchSyncDone = true;
            _launchSyncResult = string.Empty;
            BuildLaunchView();
        }
        catch (Exception ex)
        {
            LauncherDialog.Show(this, LauncherLocalization.Translate("Не удалось остановить передачу управления Minecraft:\n", LauncherLocalization.CurrentLanguage) + ex.Message,
                "Выбор роли машины", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    private void InstallLaunchReShade()
    {
        if (string.IsNullOrWhiteSpace(_rocketLeagueBinPath) || !File.Exists(Path.Combine(_rocketLeagueBinPath, "RocketLeague.exe")))
        {
            LauncherDialog.Show(this, LauncherLocalization.Translate("Сначала открой вкладку «Установка RLMC с нуля» и укажи папку Binaries\\Win64 с RocketLeague.exe.", LauncherLocalization.CurrentLanguage), "Путь Rocket League не задан", MessageBoxButton.OK, MessageBoxImage.Warning); return;
        }
        string? reshadeResource = Assembly.GetExecutingAssembly().GetManifestResourceNames()
            .FirstOrDefault(n => n.StartsWith("RLMCLauncher.BuildResources.ReShade_Setup_", StringComparison.OrdinalIgnoreCase) && n.EndsWith(".exe", StringComparison.OrdinalIgnoreCase));
        if (reshadeResource is null) { LauncherDialog.Show(this, LauncherLocalization.Translate("ReShade_Setup_X.X.X_Addon.exe отсутствует в BuildResources. Добавь установщик и пересобери лаунчер.", LauncherLocalization.CurrentLanguage), "Установщик не найден", MessageBoxButton.OK, MessageBoxImage.Warning); return; }
        string? installer = ExtractBuildResource(reshadeResource["RLMCLauncher.BuildResources.".Length..]);
        if (installer is null) return;
        try
        {
            Process.Start(new ProcessStartInfo { FileName = installer, UseShellExecute = true })?.WaitForExit();
            string fx = Path.Combine(_rocketLeagueBinPath, "reshade-shaders", "Shaders", "RLMC_Overlay.fx");
            bool fxOk = CopyEmbeddedResource("RLMCLauncher.Resources.RLMC_Overlay.fx", fx);
            bool addonOk = CopyBuildResource("RLMCOverlayAddon.addon64", Path.Combine(_rocketLeagueBinPath, "RLMCOverlayAddon.addon64"));
            LauncherDialog.Show(this,
                LauncherLocalization.Translate(fxOk ? "RLMC_Overlay.fx скопирован.\n" : "Не удалось скопировать RLMC_Overlay.fx.\n", LauncherLocalization.CurrentLanguage) +
                LauncherLocalization.Translate(addonOk ? "RLMCOverlayAddon.addon64 скопирован." : "RLMCOverlayAddon.addon64 отсутствует в BuildResources.", LauncherLocalization.CurrentLanguage),
                "Файлы RLMC для ReShade", MessageBoxButton.OK, fxOk && addonOk ? MessageBoxImage.Information : MessageBoxImage.Warning);
            BuildLaunchView();
        }
        catch (Exception ex) { LauncherDialog.Show(this, ex.Message, "Установка ReShade", MessageBoxButton.OK, MessageBoxImage.Error); }
    }

    private void ResetLaunchAfterSideChange()
    {
        _launchMatchReady = false;
        _launchCommandsSent = false;
        _launchCommandResult = string.Empty;
        _launchSyncDone = false;
        _carPositionPrepared = false;
        _launchSyncResult = string.Empty;
        _launchMinecraftReady = false;
        _launchPlayerRole = string.Empty;
        _launchShaderReady = false;
    }

    private async void RunLaunchCommands_Click(object sender, RoutedEventArgs e)
    {
        if (!_launchGameReady || !_launchMatchReady) return;
        if (LauncherDialog.Show(this,
                "Лаунчер включит необходимые компоненты RLMC. Убедись, что Rocket League запущена без EAC и оба дополнения BakkesMod включены.",
                "Подготовить игру", MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes) return;
        try
        {
            IsEnabled = false;
            string result = await ViewProbeControlClient.StartSetupAsync();
            _launchCommandsSent = true;
            _launchCommandResult = result;
            FooterMessage.Text = LauncherLocalization.Translate("Rocket League подготовлена для RLMC", LauncherLocalization.CurrentLanguage);
            BuildLaunchView();
        }
        catch (Exception ex)
        {
            LauncherDialog.Show(this, ex.Message, "Не удалось выполнить команды RLMC", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
        finally { IsEnabled = true; }
    }

    private async void SyncCenter_Click(object sender, RoutedEventArgs e)
    {
        if (_launchPlayerRole != "Steve" || !_launchShaderReady || !_launchMinecraftReady) return;
        if (LauncherDialog.Show(this,
                "Совместить положение Стива с Rocket League? Убедись, что мир Minecraft загружен.",
                "Подготовка Стива", MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes) return;
        try
        {
            IsEnabled = false;
            string result = await ViewProbeControlClient.SyncCenterAsync();
            _launchSyncResult = result;
            _launchSyncDone = true;
            FooterMessage.Text = LauncherLocalization.Translate("Стив готов · возвращаемся в Rocket League", LauncherLocalization.CurrentLanguage);
            BuildLaunchView();
            await Task.Delay(120);
            FocusRocketLeagueWindow();
        }
        catch (Exception ex)
        {
            LauncherDialog.Show(this, ex.Message, "Не удалось синхронизировать Стива", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
        finally { IsEnabled = true; }
    }

    private static void FocusRocketLeagueWindow()
    {
        try
        {
            foreach (Process process in Process.GetProcessesByName("RocketLeague"))
            {
                try
                {
                    process.Refresh();
                    IntPtr handle = process.MainWindowHandle;
                    if (handle == IntPtr.Zero) continue;
                    ShowWindow(handle, 9); // SW_RESTORE
                    SetForegroundWindow(handle);
                    return;
                }
                finally { process.Dispose(); }
            }
        }
        catch { /* Windows may deny foreground activation; the user can still switch to the game. */ }
    }

    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern bool SetForegroundWindow(IntPtr hWnd);

    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

    private void Nav_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not Button button || string.IsNullOrWhiteSpace(button.Uid)) return;
        ShowPage(button.Uid);
    }

    private bool HasUnsavedBalanceChanges() => _balanceSettings.Any(x => !_savedBalanceValues.TryGetValue(x.Key, out double saved) || Math.Abs(saved - x.Value) > 0.0000001);

    private bool ConfirmLeaveBalance()
    {
        if (_currentPage != "Balance" || !HasUnsavedBalanceChanges()) return true;
        var choice = LauncherDialog.Show(this, "Изменения баланса ещё не сохранены. Сохранить их перед переходом на другую вкладку?", "Несохранённые изменения", MessageBoxButton.YesNo, MessageBoxImage.Warning);
        if (choice == MessageBoxResult.No) { RestoreSavedBalanceSnapshot(); return true; }
        try
        {
            BalanceConfiguration.Save(_balancePath, _balanceSettings);
            _savedBalanceValues = _balanceSettings.ToDictionary(x => x.Key, x => x.Value, StringComparer.OrdinalIgnoreCase);
            BalanceSaveStatus.Text = LauncherLocalization.Translate("Сохранено перед переходом", LauncherLocalization.CurrentLanguage);
            BalanceSaveStatus.Foreground = new SolidColorBrush(Color.FromRgb(153, 220, 177));
            BalanceSaveStatusBorder.Background = new SolidColorBrush(Color.FromRgb(20, 52, 42));
            BalanceSaveStatusBorder.BorderBrush = new SolidColorBrush(Color.FromRgb(54, 117, 87));
            FooterMessage.Text = LauncherLocalization.Translate("Изменения баланса сохранены перед переходом", LauncherLocalization.CurrentLanguage);
            return true;
        }
        catch (Exception ex)
        {
            LauncherDialog.Show(this, LauncherLocalization.Translate("Не удалось сохранить настройки. Переход отменён.\n\n", LauncherLocalization.CurrentLanguage) + ex.Message,
                "Ошибка сохранения", MessageBoxButton.OK, MessageBoxImage.Error);
            return false;
        }
    }

    private void RestoreSavedBalanceSnapshot()
    {
        foreach (var setting in _balanceSettings)
            if (_savedBalanceValues.TryGetValue(setting.Key, out double value)) setting.Value = value;
        SetBalanceDirtyIndicator(false);
    }

    private async void HideCarAndSync_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            await ViewProbeControlClient.CameraHideSyncAsync();
            await RefreshCameraSyncStateAsync();
            FocusRocketLeagueWindow();
        }
        catch (Exception ex) { LauncherDialog.Show(this, ex.Message, "Не удалось синхронизировать камеру", MessageBoxButton.OK, MessageBoxImage.Warning); }
    }

    private async void RestoreCar_Click(object sender, RoutedEventArgs e)
    {
        try { await ViewProbeControlClient.CameraRestoreAsync(); await RefreshCameraSyncStateAsync(); }
        catch (Exception ex) { LauncherDialog.Show(this, ex.Message, "Не удалось вернуть машину", MessageBoxButton.OK, MessageBoxImage.Warning); }
    }

    private async Task RefreshCameraSyncStateAsync()
    {
        try
        {
            string status = await ViewProbeControlClient.GetStatusAsync();
            bool synced = status.Contains("camera_sync=on", StringComparison.Ordinal);
            HideCarSyncButton.IsEnabled = !synced; RestoreCarButton.IsEnabled = synced;
            CameraSyncStateText.Text = LauncherLocalization.Translate(synced ? "Камера синхронизирована с Minecraft; машина скрыта." : "Камера работает в обычном режиме Rocket League.", LauncherLocalization.CurrentLanguage);
        }
        catch { HideCarSyncButton.IsEnabled = true; RestoreCarButton.IsEnabled = false; CameraSyncStateText.Text = LauncherLocalization.Translate("View Probe недоступен — состояние камеры неизвестно.", LauncherLocalization.CurrentLanguage); }
    }

    private async void RestoreBarriers_Click(object sender, RoutedEventArgs e) => await RunMinecraftAdminCommandAsync("RESTORE_BARRIERS", "Восстановление барьеров");
    private async void GiveStarterKit_Click(object sender, RoutedEventArgs e) => await RunMinecraftAdminCommandAsync("STARTER_KIT", "Стартовый набор");
    private async void GiveSpeed_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(SpeedLevelBox.Text, out int n) || n < 1 || n > 5) { LauncherDialog.Show(this, "Укажи силу эффекта от 1 до 5.", "Некорректная сила эффекта", MessageBoxButton.OK, MessageBoxImage.Warning); return; }
        await RunMinecraftAdminCommandAsync("PERMANENT_SPEED|" + n, "Эффект скорости");
    }
    private async void GiveJump_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(JumpLevelBox.Text, out int n) || n < 1 || n > 5) { LauncherDialog.Show(this, "Укажи силу эффекта от 1 до 5.", "Некорректная сила эффекта", MessageBoxButton.OK, MessageBoxImage.Warning); return; }
        await RunMinecraftAdminCommandAsync("PERMANENT_JUMP|" + n, "Эффект прыгучести");
    }
    private async void ClearEffects_Click(object sender, RoutedEventArgs e)
    {
        if (LauncherDialog.Show(this, "Снять все эффекты у всех игроков? Это также отключит постоянные эффекты, выданные лаунчером.", "Подтверждение", MessageBoxButton.YesNo, MessageBoxImage.Warning) != MessageBoxResult.Yes) return;
        await RunMinecraftAdminCommandAsync("CLEAR_EFFECTS", "Снятие эффектов");
    }
    private async Task RunMinecraftAdminCommandAsync(string command, string title)
    {
        if (!_minecraftHost) { LauncherDialog.Show(this, "Команды Minecraft доступны только на компьютере хоста мира.", "Недостаточно прав", MessageBoxButton.OK, MessageBoxImage.Warning); return; }
        try
        {
            await MinecraftAdminClient.SendAsync(command);
            FooterMessage.Text = LauncherLocalization.CurrentLanguage == "en"
                ? LauncherLocalization.Translate(title, "en") + ": completed"
                : title + ": выполнено";
        }
        catch (Exception ex) { LauncherDialog.Show(this, ex.Message, title, MessageBoxButton.OK, MessageBoxImage.Warning); }
    }
    private async Task RefreshHostAuthorityAsync()
    {
        if (_hostStatusCheckInProgress) return;
        _hostStatusCheckInProgress = true;
        try
        {
            async Task<bool> CheckMinecraftHostAsync()
            {
                try { string status = await MinecraftAdminClient.SendAsync("STATUS"); return status.Contains("host=yes", StringComparison.Ordinal); }
                catch { return false; }
            }
            _minecraftHost = await CheckMinecraftHostAsync();

            RestoreBarriersButton.IsEnabled = _minecraftHost;
            StarterKitButton.IsEnabled = _minecraftHost;
            GiveSpeedButton.IsEnabled = _minecraftHost;
            GiveJumpButton.IsEnabled = _minecraftHost;
            ClearEffectsButton.IsEnabled = _minecraftHost;
            SpeedLevelBox.IsEnabled = _minecraftHost;
            JumpLevelBox.IsEnabled = _minecraftHost;

            bool anyMissing = !_minecraftHost;
            HostRoleBanner.Visibility = anyMissing ? Visibility.Visible : Visibility.Collapsed;
            string minecraftNotice = !_minecraftHost
                ? LauncherLocalization.Translate("Ты не являешься хостом Minecraft или локальный сервер RLMC не запущен: команды управления Minecraft отключены. ", LauncherLocalization.CurrentLanguage)
                : string.Empty;
            HostRoleBannerText.Text = minecraftNotice;
        }
        finally { _hostStatusCheckInProgress = false; }
    }
    private void RunReShadeUninstaller_Click(object sender, RoutedEventArgs e)
    {
        try { LaunchEmbeddedInstallerByPrefix("ReShade_Setup_"); }
        catch (Exception ex) { LauncherDialog.Show(this, ex.Message, "Не удалось запустить ReShade Setup", MessageBoxButton.OK, MessageBoxImage.Error); }
    }
    private static string? FindBakkesUninstaller()
    {
        var roots = new[] { Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "bakkesmod"), Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), "BakkesMod"), Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "BakkesMod") };
        foreach (var root in roots) { if (!Directory.Exists(root)) continue; try { var found = Directory.GetFiles(root, "unins000.exe", SearchOption.AllDirectories).FirstOrDefault(); if (found != null) return found; } catch { } }
        return null;
    }
    private void UninstallBakkes_Click(object sender, RoutedEventArgs e)
    {
        string? uninstaller = FindBakkesUninstaller();
        if (uninstaller == null) { UninstallBakkesHint.Text = LauncherLocalization.Translate("unins000.exe не найден. Удали BakkesMod вручную через Параметры Windows → Приложения → Установленные приложения. Если его нет в списке, удали папку BakkesMod после завершения процесса.", LauncherLocalization.CurrentLanguage); return; }
        if (LauncherDialog.Show(this, "Будет запущен деинсталлятор BakkesMod. Продолжить?", "Удаление BakkesMod", MessageBoxButton.YesNo, MessageBoxImage.Warning) == MessageBoxResult.Yes)
            Process.Start(new ProcessStartInfo { FileName = uninstaller, UseShellExecute = true });
    }
    private void ApplyFullLocalization(string language)
    {
        language = LauncherPreferences.NormalizeLanguage(language);
        // This method only applies UI text. Persistence belongs exclusively to the
        // explicit language-selection handler; startup/page navigation must never write
        // a transient default selection over the user's saved preference.
        LauncherLocalization.CurrentLanguage = language;
        TranslateLogicalTree(this, language);
        // Bound balance labels read the active language dynamically.
        BalanceGroupsViewRefresh();
        ApplyLocalizedPageHeader(language);
    }

    private void BalanceGroupsViewRefresh()
    {
        // Recreate item containers so bound Title/Description/Unit getters use the selected language.
        BalanceGroupsView.Items.Refresh();
    }

    private void TranslateLogicalTree(DependencyObject node, string language)
    {
        if (node is TextBlock text && !System.Windows.Data.BindingOperations.IsDataBound(text, TextBlock.TextProperty))
        {
            string source = GetLocalizationSource(text, text.Text, _localizedTextSources);
            string translated = LauncherLocalization.Translate(source, language);
            _localizedTextSources[text] = (source, translated);
            text.Text = translated;
        }
        if (node is ContentControl content && !System.Windows.Data.BindingOperations.IsDataBound(content, ContentControl.ContentProperty) && content.Content is string contentText)
        {
            string source = GetLocalizationSource(content, contentText, _localizedContentSources);
            string translated = LauncherLocalization.Translate(source, language);
            _localizedContentSources[content] = (source, translated);
            content.Content = translated;
        }
        if (node is FrameworkElement element && element.ToolTip is string tip)
        {
            string source = GetLocalizationSource(element, tip, _localizedToolTipSources);
            string translated = LauncherLocalization.Translate(source, language);
            _localizedToolTipSources[element] = (source, translated);
            element.ToolTip = translated;
        }
        foreach (object child in LogicalTreeHelper.GetChildren(node))
            if (child is DependencyObject dependencyChild) TranslateLogicalTree(dependencyChild, language);
    }

    private static string GetLocalizationSource<T>(T element, string current, Dictionary<T, (string Source, string Last)> cache) where T : class
    {
        if (cache.TryGetValue(element, out var previous) && string.Equals(current, previous.Last, StringComparison.Ordinal))
            return previous.Source;
        return current;
    }

    private void LanguageSelector_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!IsLoaded || LanguageSelector.SelectedItem is not ComboBoxItem item) return;
        // The centralized catalog keeps the RU source text and its EN equivalent together.
        string lang = LauncherPreferences.NormalizeLanguage(item.Tag?.ToString());
        _preferences.Language = lang;
        try
        {
            LauncherPreferences.SaveLanguage(lang);
            _preferences.Save();
            FooterMessage.Text = LauncherLocalization.Translate("Язык сохранён.", lang);
        }
        catch (Exception ex)
        {
            FooterMessage.Text = LauncherLocalization.Translate("Язык сохранён, но не удалось сохранить остальные настройки: ", lang) + ex.Message;
        }
        ApplyLocalizedPageHeader(lang);
        ApplyFullLocalization(lang);
    }

    private void ShowPage(string page)
    {
        if (page == _currentPage) { if (page == "Launch") BuildLaunchView(); return; }
        if (!ConfirmLeaveBalance()) return;
        _currentPage = page;
        if (page == "Launch") BuildLaunchView();
        if (page == "Input") _ = RefreshCameraSyncStateAsync();
        if (page == "Host") _ = RefreshHostAuthorityAsync();
        
        InputView.Visibility = page == "Input" ? Visibility.Visible : Visibility.Collapsed;
        BalanceView.Visibility = page == "Balance" ? Visibility.Visible : Visibility.Collapsed;
        InstallView.Visibility = page == "Install" ? Visibility.Visible : Visibility.Collapsed;
        HostView.Visibility = page == "Host" ? Visibility.Visible : Visibility.Collapsed;
        LaunchView.Visibility = page == "Launch" ? Visibility.Visible : Visibility.Collapsed;
        RemoveView.Visibility = page == "Remove" ? Visibility.Visible : Visibility.Collapsed;
        
        NavInputButton.Tag = page == "Input" ? "Active" : string.Empty;
        NavBalanceButton.Tag = page == "Balance" ? "Active" : string.Empty;
        NavInstallButton.Tag = page == "Install" ? "Active" : string.Empty;
        NavHostButton.Tag = page == "Host" ? "Active" : string.Empty;
        NavLaunchButton.Tag = page == "Launch" ? "Active" : string.Empty;
        NavRemoveButton.Tag = page == "Remove" ? "Active" : string.Empty;
        (PageTitle.Text, PageSubtitle.Text) = page switch
        {
            "Input" => ("Ввод Minecraft", "Управление отправкой клавиатуры и мыши в Minecraft"),
            "Balance" => ("Баланс игры", "Настройка параметров RLMC без редактирования INI вручную"),
            "Install" => ("Установка RLMC", "Папки игры и пошаговая инструкция"),
            "Host" => ("Админ-панель хоста", "Управление сервером Minecraft"),
            "Launch" => ("Запуск", "Подготовка к совместной игре в Minecraft и Rocket League"),
            "Remove" => ("Удаление RLMC", "Частичное или полное удаление компонентов RLMC"),
            _ => ("Ввод Minecraft", "Управление отправкой клавиатуры и мыши в Minecraft")
        };
        // The persisted/current language is authoritative; do not infer it from the
        // ComboBox's transient selection while the window is being initialized.
        string activeLanguage = LauncherLocalization.CurrentLanguage;
        ApplyLocalizedPageHeader(activeLanguage);
        ApplyFullLocalization(activeLanguage);
    }

    private void ApplyLocalizedPageHeader(string language)
    {
        string key = _currentPage switch { "Host" => "host", "Input" => "input", "Balance" => "balance", "Install" => "install", "Launch" => "launch", "Remove" => "remove", _ => "input" };
        if (key.Length == 0) return;
        PageTitle.Text = LauncherLocalization.Get(language, "page." + key + ".title", PageTitle.Text);
        if (_currentPage == "Host") PageSubtitle.Text = LauncherLocalization.Get(language, "page.host.subtitle", PageSubtitle.Text);
    }

    private void GoInput_Click(object sender, RoutedEventArgs e) => ShowPage("Input");
    private void GoBalance_Click(object sender, RoutedEventArgs e) => ShowPage("Balance");

    private async void StartRouter_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            _inputWarningShownThisRun = false;
            await _router.StartAsync(GetHotkeyVirtualKey(), _preferences.PauseHotkeyModifiers);
            await RefreshRouterStatusAsync();
            await Task.Delay(120); FocusRocketLeagueWindow();
        }
        catch (Exception ex)
        {
            LauncherDialog.Show(this, ex.Message, "Не удалось запустить передачу управления", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private async void PauseResume_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            string? status = await _router.PingAsync();
            if (status is null) throw new IOException("Ввод Minecraft не отвечает.");
            bool currentlyPaused = status.Contains("paused=1", StringComparison.Ordinal);
            await _router.SetPausedAsync(!currentlyPaused);
            await RefreshRouterStatusAsync();
            if (currentlyPaused) { await Task.Delay(120); FocusRocketLeagueWindow(); }
        }
        catch (Exception ex)
        {
            LauncherDialog.Show(this, ex.Message, "Ввод Minecraft", MessageBoxButton.OK, MessageBoxImage.Warning);
            await RefreshRouterStatusAsync();
        }
    }

    private async void StopRouter_Click(object sender, RoutedEventArgs e)
    {
        await _router.StopAsync();
        await RefreshRouterStatusAsync();
    }

    private async void RestartRouter_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            await _router.StopAsync();
            _inputWarningShownThisRun = false;
            await _router.StartAsync(GetHotkeyVirtualKey(), _preferences.PauseHotkeyModifiers);
            await RefreshRouterStatusAsync();
        }
        catch (Exception ex)
        {
            LauncherDialog.Show(this, ex.Message, "Перезапуск передачи управления", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private void RecordHotkey_Click(object sender, RoutedEventArgs e)
    {
        _capturingHotkey = true;
        RecordHotkeyButton.Content = "Нажми комбинацию…";
        HotkeyCaptureHint.Text = LauncherLocalization.Translate("Нажми нужную комбинацию. Esc — отмена. Нужен минимум один модификатор: Ctrl, Shift или Alt.", LauncherLocalization.CurrentLanguage);
        Activate();
        Focus();
    }

    private async void Window_PreviewKeyDown(object sender, KeyEventArgs e)
    {
        if (!_capturingHotkey) return;
        e.Handled = true;
        Key key = e.Key == Key.System ? e.SystemKey : e.Key;
        if (key == Key.Escape)
        {
            _capturingHotkey = false;
            RecordHotkeyButton.Content = "Изменить комбинацию";
            HotkeyCaptureHint.Text = LauncherLocalization.Translate("Изменение отменено.", LauncherLocalization.CurrentLanguage);
            return;
        }
        if (key is Key.LeftCtrl or Key.RightCtrl or Key.LeftShift or Key.RightShift or Key.LeftAlt or Key.RightAlt or Key.LWin or Key.RWin)
            return;

        ModifierKeys modifiers = Keyboard.Modifiers;
        int mask = ModifierMask(modifiers);
        if (mask == 0)
        {
            HotkeyCaptureHint.Text = LauncherLocalization.Translate("Добавь Ctrl, Shift или Alt к клавише.", LauncherLocalization.CurrentLanguage);
            return;
        }

        _preferences.PauseHotkeyKey = key.ToString();
        _preferences.PauseHotkeyModifiers = mask;
        _preferences.Save();
        _capturingHotkey = false;
        RecordHotkeyButton.Content = "Изменить комбинацию";
        HotkeyCaptureHint.Text = LauncherLocalization.Translate("Комбинация сохранена и будет использоваться при передаче управления.", LauncherLocalization.CurrentLanguage);
        UpdateHotkeyLabels();
        if (_router.IsRunning)
        {
            try { await _router.StartAsync(GetHotkeyVirtualKey(), _preferences.PauseHotkeyModifiers); }
            catch (Exception ex) { HotkeyCaptureHint.Text = LauncherLocalization.Translate("Сохранено локально, но Router не подтвердил изменение: ", LauncherLocalization.CurrentLanguage) + ex.Message; }
        }
    }

    private static int ModifierMask(ModifierKeys modifiers)
    {
        int mask = 0;
        if (modifiers.HasFlag(ModifierKeys.Control)) mask |= 1;
        if (modifiers.HasFlag(ModifierKeys.Shift)) mask |= 2;
        if (modifiers.HasFlag(ModifierKeys.Alt)) mask |= 4;
        return mask;
    }

    private int GetHotkeyVirtualKey()
    {
        if (!Enum.TryParse(_preferences.PauseHotkeyKey, out Key key)) key = Key.F8;
        int vk = KeyInterop.VirtualKeyFromKey(key);
        return vk is > 0 and <= 255 ? vk : 0x77; // VK_F8 fallback
    }

    private string HotkeyDisplayText()
    {
        var parts = new List<string>();
        int mask = _preferences.PauseHotkeyModifiers;
        if ((mask & 1) != 0) parts.Add("Ctrl");
        if ((mask & 2) != 0) parts.Add("Shift");
        if ((mask & 4) != 0) parts.Add("Alt");
        parts.Add(_preferences.PauseHotkeyKey);
        return string.Join(" + ", parts);
    }

    private void UpdateHotkeyLabels()
    {
        string text = HotkeyDisplayText();
        HotkeyDisplay.Text = text;
    }

    private void AutoStart_Checked(object sender, RoutedEventArgs e)
    {
        if (_initializing) return;
        _preferences.AutoStartInputRouter = AutoStartCheckBox.IsChecked == true;
        _preferences.Save();
        FooterMessage.Text = LauncherLocalization.Translate(_preferences.AutoStartInputRouter ? "Автоматический ввод Minecraft включён" : "Автоматический ввод Minecraft отключён", LauncherLocalization.CurrentLanguage);
    }

    private void InitializeBalanceSettingsFromDisk()
    {
        var values = BalanceConfiguration.ReadValues(_balancePath);
        foreach (var setting in _balanceSettings)
            setting.Value = values.TryGetValue(setting.Key, out double value) ? value : setting.Definition.Default;
    }

    private void BalanceValue_LostFocus(object sender, RoutedEventArgs e)
    {
        CommitBalanceValue(sender as TextBox);
    }

    private void BalanceValue_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key != Key.Enter) return;
        CommitBalanceValue(sender as TextBox);
        e.Handled = true;
    }

    private void CommitBalanceValue(TextBox? textBox)
    {
        if (textBox?.DataContext is not BalanceSetting setting) return;
        if (setting.CommitInputValue(textBox.Text))
            BalanceSaveStatus.Text = LauncherLocalization.Translate("Есть несохранённые изменения", LauncherLocalization.CurrentLanguage);
        else
            BalanceSaveStatus.Text = LauncherLocalization.Translate("Некорректное число — восстановлено прежнее значение", LauncherLocalization.CurrentLanguage);
    }

    private void SetBalanceDirtyIndicator(bool dirty)
    {
        if (dirty)
        {
            BalanceSaveStatus.Text = LauncherLocalization.Translate("ИЗМЕНЕНИЯ ЕЩЁ НЕ СОХРАНЕНЫ", LauncherLocalization.CurrentLanguage);
            BalanceSaveStatus.Foreground = new SolidColorBrush(Color.FromRgb(255, 137, 148));
            BalanceSaveStatusBorder.Background = new SolidColorBrush(Color.FromRgb(74, 32, 40));
            BalanceSaveStatusBorder.BorderBrush = new SolidColorBrush(Color.FromRgb(217, 76, 92));
        }
        else
        {
            BalanceSaveStatus.Text = LauncherLocalization.Translate("Все изменения сохранены", LauncherLocalization.CurrentLanguage);
            BalanceSaveStatus.Foreground = new SolidColorBrush(Color.FromRgb(153, 220, 177));
            BalanceSaveStatusBorder.Background = new SolidColorBrush(Color.FromRgb(20, 52, 42));
            BalanceSaveStatusBorder.BorderBrush = new SolidColorBrush(Color.FromRgb(54, 117, 87));
        }
    }

    private void BalanceSetting_PropertyChanged(object? sender, PropertyChangedEventArgs e)
    {
        if (e.PropertyName == nameof(BalanceSetting.Value))
        {
            SetBalanceDirtyIndicator(HasUnsavedBalanceChanges());
            RefreshBalancePresetCode();
        }
    }

    private void RefreshBalancePresetCode()
    {
        try
        {
            if (BalancePresetTextBox != null) BalancePresetTextBox.Text = BalancePresetCodec.Export(_balanceSettings);
        }
        catch (Exception ex) { if (BalancePresetStatus != null) BalancePresetStatus.Text = LauncherLocalization.Translate("Не удалось обновить код: ", LauncherLocalization.CurrentLanguage) + ex.Message; }
    }

    private async void SaveBalance_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            BalanceConfiguration.Save(_balancePath, _balanceSettings);
            _savedBalanceValues = _balanceSettings.ToDictionary(x => x.Key, x => x.Value, StringComparer.OrdinalIgnoreCase);
            BalanceSaveStatus.Foreground = new SolidColorBrush(Color.FromRgb(153, 220, 177));
            BalanceSaveStatusBorder.Background = new SolidColorBrush(Color.FromRgb(20, 52, 42));
            BalanceSaveStatusBorder.BorderBrush = new SolidColorBrush(Color.FromRgb(54, 117, 87));
            BalanceSaveStatus.Text = "Сохранено · " + DateTime.Now.ToString("HH:mm:ss", CultureInfo.InvariantCulture);
            FooterMessage.Text = LauncherLocalization.Translate("Настройки баланса сохранены", LauncherLocalization.CurrentLanguage);
            try
            {
                await ViewProbeControlClient.ReloadBalanceAsync();
                BalanceSaveStatus.Text = LauncherLocalization.Translate("Сохранено и применено в игре · ", LauncherLocalization.CurrentLanguage) + DateTime.Now.ToString("HH:mm:ss", CultureInfo.InvariantCulture);
                FooterMessage.Text = LauncherLocalization.Translate("Новые настройки баланса уже действуют в Rocket League", LauncherLocalization.CurrentLanguage);
                LauncherDialog.Show(this, "Настройки сохранены и сразу применены в запущенной Rocket League.",
                    "Баланс игры обновлён", MessageBoxButton.OK, MessageBoxImage.Information);
            }
            catch (Exception ex)
            {
                LauncherDialog.Show(this,
                    "Файл с настройками сохранён, но Rocket League сейчас не ответила. Если игра запущена, проверь, что BakkesMod и RLMCViewProbe включены. После их запуска нажми «Сохранить изменения» ещё раз.\n\n" + ex.Message,
                    "Настройки сохранены не в игре", MessageBoxButton.OK, MessageBoxImage.Warning);
            }
        }
        catch (Exception ex)
        {
            LauncherDialog.Show(this, LauncherLocalization.Translate("Не удалось сохранить rlmc-balance.ini:\n", LauncherLocalization.CurrentLanguage) + ex.Message, "Ошибка сохранения", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private void ResetBalance_Click(object sender, RoutedEventArgs e)
    {
        if (LauncherDialog.Show(this, "Вернуть все 28 параметров к значениям по умолчанию? Неизвестные ключи и комментарии в INI сохранятся.",
                "Сброс баланса", MessageBoxButton.YesNo, MessageBoxImage.Question) != MessageBoxResult.Yes) return;
        foreach (var setting in _balanceSettings) setting.Reset();
        SetBalanceDirtyIndicator(HasUnsavedBalanceChanges());
    }

    private void ExportBalancePreset_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            string code = BalancePresetCodec.Export(_balanceSettings);
            BalancePresetTextBox.Text = code;
            Clipboard.SetText(code);
            BalancePresetStatus.Text = LauncherLocalization.Translate("Код создан и скопирован. Отправь его другому игроку.", LauncherLocalization.CurrentLanguage);
        }
        catch (Exception ex)
        {
            BalancePresetStatus.Text = LauncherLocalization.Translate("Не удалось создать код: ", LauncherLocalization.CurrentLanguage) + ex.Message;
        }
    }

    private void ImportBalancePreset_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            string clipboardCode = Clipboard.ContainsText() ? Clipboard.GetText().Trim() : string.Empty;
            if (string.IsNullOrWhiteSpace(clipboardCode)) throw new InvalidOperationException("Буфер обмена пуст. Сначала скопируй код настроек другого игрока.");
            BalancePresetTextBox.Text = clipboardCode;
            IReadOnlyDictionary<string, double> values = BalancePresetCodec.Import(clipboardCode);
            foreach (var setting in _balanceSettings)
                setting.Value = values[setting.Key];
            BalanceSaveStatus.Text = LauncherLocalization.Translate("Импортировано · требуется сохранить", LauncherLocalization.CurrentLanguage);
            BalancePresetStatus.Text = LauncherLocalization.CurrentLanguage == "en"
                ? $"All {values.Count} settings were applied. Click Save Changes to write them to the INI file."
                : $"Успешно применены все {values.Count} параметров. Нажми «Сохранить изменения», чтобы записать их в INI.";
        }
        catch (Exception ex)
        {
            BalancePresetStatus.Text = LauncherLocalization.Translate("Не удалось импортировать: ", LauncherLocalization.CurrentLanguage) + ex.Message;
            LauncherDialog.Show(this, ex.Message, "Код настроек RLMC", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    private void OpenBakkesFolder_Click(object sender, RoutedEventArgs e) => OpenFolder(_bakkesPluginsPath ?? GetDefaultBakkesPluginsPath());
    private void OpenFolder(string path)
    {
        try
        {
            Directory.CreateDirectory(path);
            Process.Start(new ProcessStartInfo { FileName = "explorer.exe", Arguments = '"' + path + '"', UseShellExecute = true });
        }
        catch (Exception ex)
        {
            LauncherDialog.Show(this, LauncherLocalization.Translate("Не удалось открыть папку:\n", LauncherLocalization.CurrentLanguage) + ex.Message, "Проводник Windows", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    private async void Window_Closing(object? sender, CancelEventArgs e)
    {
        if (_allowClose) return;
        e.Cancel = true;
        try { _preferences.Save(); } catch (Exception ex) { Debug.WriteLine("RLMC preferences save failed during close: " + ex); }
        IsEnabled = false;
        _statusTimer.Stop();
        _capturingHotkey = false;
        try { await _router.StopAsync(); }
        catch { }
        _router.Dispose();
        _allowClose = true;
        Close();
    }
}
