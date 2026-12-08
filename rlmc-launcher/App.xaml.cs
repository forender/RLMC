using System.Windows;
using RLMCLauncher.Services;

namespace RLMCLauncher;

public partial class App : Application
{
    private Mutex? _singleInstance;
    private bool _ownsMutex;

    protected override void OnStartup(StartupEventArgs e)
    {
        _singleInstance = new Mutex(true, "Local\\RLMCLauncher.Singleton", out bool createdNew);
        _ownsMutex = createdNew;
        if (!createdNew)
        {
            LauncherDialog.Show(null, "RLMC Launcher уже запущен.", "RLMC Launcher", MessageBoxButton.OK, MessageBoxImage.Information);
            Shutdown();
            return;
        }
        base.OnStartup(e);
    }

    protected override void OnExit(ExitEventArgs e)
    {
        if (_ownsMutex)
        {
            try { _singleInstance?.ReleaseMutex(); } catch (ApplicationException) { }
        }
        _singleInstance?.Dispose();
        base.OnExit(e);
    }
}
