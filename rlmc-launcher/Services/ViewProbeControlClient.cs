using System.IO;
using System.IO.Pipes;
using System.Text;

namespace RLMCLauncher.Services;

/// <summary>Request/response client for RLMCViewProbe's private local named-pipe control channel.</summary>
public static class ViewProbeControlClient
{
    private const string PipeName = "RLMCViewProbeControl";
    private const string PipeServer = ".";

    public static Task<string> StartSetupAsync(CancellationToken cancellationToken = default)
        => SendAsync("START_SETUP", cancellationToken);

    public static Task<string> SyncCenterAsync(CancellationToken cancellationToken = default)
        => SendAsync("SYNC_CENTER", cancellationToken);

    public static Task<string> GetStatusAsync(CancellationToken cancellationToken = default)
        => SendAsync("GET_STATUS", cancellationToken);

    public static Task<string> ReloadBalanceAsync(CancellationToken cancellationToken = default)
        => SendAsync("BALANCE_RELOAD", cancellationToken);
    public static Task<string> CameraHideSyncAsync(CancellationToken cancellationToken = default)
        => SendAsync("CAMERA_HIDE_SYNC", cancellationToken);
    public static Task<string> CameraRestoreAsync(CancellationToken cancellationToken = default)
        => SendAsync("CAMERA_RESTORE", cancellationToken);

    private static async Task<string> SendAsync(string command, CancellationToken cancellationToken)
    {
        await using var pipe = new NamedPipeClientStream(PipeServer, PipeName, PipeDirection.InOut, PipeOptions.Asynchronous);
        try
        {
            await pipe.ConnectAsync(2500, cancellationToken).ConfigureAwait(false);
        }
        catch (TimeoutException)
        {
            throw new InvalidOperationException("RLMC View Probe не отвечает. Проверь, что Rocket League запущена без EAC, BakkesMod загружен и RLMCViewProbe.dll установлен и активен.");
        }
        catch (IOException ex)
        {
            throw new InvalidOperationException("Не удалось подключиться к RLMC View Probe. Проверь загрузку плагина BakkesMod.", ex);
        }

        using var reader = new StreamReader(pipe, Encoding.UTF8, false, 1024, leaveOpen: true);
        using var writer = new StreamWriter(pipe, new UTF8Encoding(false), 1024, leaveOpen: true) { AutoFlush = true, NewLine = "\n" };
        await writer.WriteLineAsync(command.AsMemory(), cancellationToken).ConfigureAwait(false);
        string? response = await reader.ReadLineAsync(cancellationToken).ConfigureAwait(false);
        if (string.IsNullOrWhiteSpace(response))
            throw new InvalidOperationException("View Probe закрыл управляющий канал, не вернув ответ.");
        if (!response.StartsWith("OK|", StringComparison.Ordinal))
            throw new InvalidOperationException("View Probe отклонил команду: " + response);
        return response;
    }
}
