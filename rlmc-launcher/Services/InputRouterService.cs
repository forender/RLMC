using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;

namespace RLMCLauncher.Services;

public sealed class InputRouterService : IDisposable
{
    private const string PipeName = "RLMCInputRouterControl_v2";
    private static readonly string ControlLogPath = Path.Combine(Path.GetTempPath(), "rlmc-launcher-control.log");
    private const uint JobObjectLimitKillOnJobClose = 0x00002000;
    private const int JobObjectInfoClassExtendedLimitInformation = 9;

    private Process? _process;
    private IntPtr _jobHandle;
    private readonly string _routerPath;
    private readonly SemaphoreSlim _lifecycle = new(1, 1);
    private readonly SemaphoreSlim _pipeGate = new(1, 1);
    private bool _disposed;

    public InputRouterService(string routerPath) => _routerPath = routerPath;

    public string ExecutablePath => _routerPath;

    public bool IsRunning
    {
        get
        {
            try { return _process is { HasExited: false }; }
            catch { return false; }
        }
    }

    public async Task StartAsync(int virtualKey, int modifiers)
    {
        await _lifecycle.WaitAsync();
        try
        {
            ThrowIfDisposed();
            if (IsRunning)
            {
                string? hotkeyResponse = await SendCommandCoreAsync("HOTKEY " + virtualKey + " " + modifiers, 700);
                if (hotkeyResponse != "OK HOTKEY")
                    throw new IOException("Input Router не подтвердил изменение горячей клавиши.");
                return;
            }

            string? alreadyRunning = await SendCommandCoreAsync("PING", 180);
            if (alreadyRunning?.StartsWith("OK RUNNING", StringComparison.Ordinal) == true)
                throw new InvalidOperationException("Input Router уже запущен отдельно от лаунчера. Закрой старый RLMCInputRouter.exe и повтори запуск.");

            if (!File.Exists(_routerPath))
                throw new FileNotFoundException("Не найден RLMCInputRouter.exe. Собери пакет через build_windows.bat.", _routerPath);

            _process?.Dispose();
            _process = null;
            CreateLifetimeJob();
            var startInfo = new ProcessStartInfo
            {
                FileName = _routerPath,
                WorkingDirectory = Path.GetDirectoryName(_routerPath)!,
                UseShellExecute = false,
                CreateNoWindow = true,
                WindowStyle = ProcessWindowStyle.Hidden
            };

            try
            {
                _process = Process.Start(startInfo) ?? throw new InvalidOperationException("Windows не смогла запустить Input Router.");
                if (!AssignProcessToJobObject(_jobHandle, _process.Handle))
                    throw new Win32Exception(Marshal.GetLastWin32Error(), "Не удалось связать Input Router с жизненным циклом лаунчера.");

                string? ping = null;
                for (int attempt = 0; attempt < 35; attempt++)
                {
                    if (_process.HasExited)
                        throw new InvalidOperationException($"Input Router завершился сразу после запуска (код {_process.ExitCode}). Проверь rlmc-input-router.log и rlmc-launcher-control.log в %TEMP%.");
                    ping = await SendCommandCoreAsync("PING", 180);
                    if (ping?.StartsWith("OK RUNNING", StringComparison.Ordinal) == true) break;
                    await Task.Delay(100);
                }
                if (ping?.StartsWith("OK RUNNING", StringComparison.Ordinal) != true)
                    throw new TimeoutException("Input Router запущен, но управляющий канал не ответил. Проверь rlmc-input-router.log и rlmc-launcher-control.log в %TEMP%.");

                string? hotkeyResponse = await SendCommandCoreAsync("HOTKEY " + virtualKey + " " + modifiers, 700);
                if (hotkeyResponse != "OK HOTKEY")
                    throw new IOException("Input Router запущен, но не подтвердил горячую клавишу.");
            }
            catch
            {
                try { if (_process is { HasExited: false }) _process.Kill(entireProcessTree: true); } catch { }
                _process?.Dispose();
                _process = null;
                CloseLifetimeJob();
                throw;
            }
        }
        finally { _lifecycle.Release(); }
    }

    public async Task<string?> PingAsync() => await SendCommandCoreAsync("PING", 350);

    public async Task SetPausedAsync(bool paused)
    {
        string command = paused ? "PAUSE" : "RESUME";
        string? response = await SendCommandCoreAsync(command, 700);
        if (response is null || !response.StartsWith("OK", StringComparison.Ordinal))
            throw new IOException("Не удалось передать команду Input Router. Возможно, процесс уже остановлен.");
    }

    public async Task StopAsync()
    {
        await _lifecycle.WaitAsync();
        try
        {
            if (_disposed) return;
            if (_process is { HasExited: false })
            {
                try { await SendCommandCoreAsync("STOP", 500); } catch { }
                try { await _process.WaitForExitAsync().WaitAsync(TimeSpan.FromMilliseconds(1200)); }
                catch
                {
                    try { if (!_process.HasExited) _process.Kill(entireProcessTree: true); } catch { }
                    try { await _process.WaitForExitAsync().WaitAsync(TimeSpan.FromMilliseconds(1200)); } catch { }
                }
            }
            _process?.Dispose();
            _process = null;
            // Closing a Job Object configured with KILL_ON_JOB_CLOSE is the final safety net.
            CloseLifetimeJob();
        }
        finally { _lifecycle.Release(); }
    }

    private async Task<string?> SendCommandCoreAsync(string command, int connectTimeoutMs)
    {
        await _pipeGate.WaitAsync();
        try
        {
            using var pipe = new NamedPipeClientStream(
                ".", PipeName, PipeDirection.InOut, PipeOptions.Asynchronous);

            using (var connectTimeout = new CancellationTokenSource(connectTimeoutMs))
            {
                try
                {
                    await pipe.ConnectAsync(connectTimeout.Token);
                }
                catch (Exception ex)
                {
                    WriteControlDiagnostic($"CONNECT {command}: {ex.GetType().Name}: {ex.Message}");
                    return null;
                }
            }

            pipe.ReadMode = PipeTransmissionMode.Byte;
            using var responseTimeout = new CancellationTokenSource(TimeSpan.FromMilliseconds(1200));
            using var writer = new StreamWriter(pipe, Encoding.ASCII, 256, leaveOpen: true)
            {
                AutoFlush = true,
                NewLine = "\n"
            };
            using var reader = new StreamReader(
                pipe, Encoding.ASCII, detectEncodingFromByteOrderMarks: false, 256, leaveOpen: true);

            try
            {
                await writer.WriteLineAsync(command.AsMemory(), responseTimeout.Token);
                await writer.FlushAsync(responseTimeout.Token);
                string? response = await reader.ReadLineAsync(responseTimeout.Token);
                if (response is null)
                    WriteControlDiagnostic($"READ {command}: server closed the pipe without a response.");
                return response;
            }
            catch (Exception ex)
            {
                WriteControlDiagnostic($"EXCHANGE {command}: {ex.GetType().Name}: {ex.Message}");
                return null;
            }
        }
        catch (Exception ex)
        {
            WriteControlDiagnostic($"PIPE {command}: {ex.GetType().Name}: {ex.Message}");
            return null;
        }
        finally { _pipeGate.Release(); }
    }

    private static void WriteControlDiagnostic(string message)
    {
        try
        {
            string line = $"{DateTimeOffset.Now:O} {message}{Environment.NewLine}";
            File.AppendAllText(ControlLogPath, line, Encoding.UTF8);
        }
        catch { }
    }

    private void CreateLifetimeJob()
    {
        CloseLifetimeJob();
        _jobHandle = CreateJobObject(IntPtr.Zero, null);
        if (_jobHandle == IntPtr.Zero)
            throw new Win32Exception(Marshal.GetLastWin32Error(), "Не удалось создать Windows Job Object для Input Router.");

        var limits = new JobObjectExtendedLimitInformation();
        limits.BasicLimitInformation.LimitFlags = JobObjectLimitKillOnJobClose;
        if (!SetInformationJobObject(_jobHandle, JobObjectInfoClassExtendedLimitInformation, ref limits,
                (uint)Marshal.SizeOf<JobObjectExtendedLimitInformation>()))
        {
            int error = Marshal.GetLastWin32Error();
            CloseLifetimeJob();
            throw new Win32Exception(error, "Не удалось включить автоматическое завершение Input Router вместе с лаунчером.");
        }
    }

    private void CloseLifetimeJob()
    {
        if (_jobHandle != IntPtr.Zero)
        {
            CloseHandle(_jobHandle);
            _jobHandle = IntPtr.Zero;
        }
    }

    private void ThrowIfDisposed()
    {
        if (_disposed) throw new ObjectDisposedException(nameof(InputRouterService));
    }

    public void Dispose()
    {
        if (_disposed) return;
        try { StopAsync().GetAwaiter().GetResult(); } catch { }
        _disposed = true;
        CloseLifetimeJob();
        _lifecycle.Dispose();
        _pipeGate.Dispose();
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct JobObjectBasicLimitInformation
    {
        public long PerProcessUserTimeLimit;
        public long PerJobUserTimeLimit;
        public uint LimitFlags;
        public UIntPtr MinimumWorkingSetSize;
        public UIntPtr MaximumWorkingSetSize;
        public uint ActiveProcessLimit;
        public UIntPtr Affinity;
        public uint PriorityClass;
        public uint SchedulingClass;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct IoCounters
    {
        public ulong ReadOperationCount;
        public ulong WriteOperationCount;
        public ulong OtherOperationCount;
        public ulong ReadTransferCount;
        public ulong WriteTransferCount;
        public ulong OtherTransferCount;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct JobObjectExtendedLimitInformation
    {
        public JobObjectBasicLimitInformation BasicLimitInformation;
        public IoCounters IoInfo;
        public UIntPtr ProcessMemoryLimit;
        public UIntPtr JobMemoryLimit;
        public UIntPtr PeakProcessMemoryUsed;
        public UIntPtr PeakJobMemoryUsed;
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr CreateJobObject(IntPtr lpJobAttributes, string? lpName);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetInformationJobObject(IntPtr hJob, int jobObjectInfoClass,
        ref JobObjectExtendedLimitInformation lpJobObjectInfo, uint cbJobObjectInfoLength);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool AssignProcessToJobObject(IntPtr hJob, IntPtr hProcess);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr hObject);
}
