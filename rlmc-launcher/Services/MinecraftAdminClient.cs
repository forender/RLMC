using System.IO;
using System.Net.Sockets;
using System.Text;

namespace RLMCLauncher.Services;

public static class MinecraftAdminClient
{
    public static async Task<string> SendAsync(string command, CancellationToken cancellationToken = default)
    {
        using var client = new TcpClient();
        try { await client.ConnectAsync("127.0.0.1", 31418, cancellationToken).ConfigureAwait(false); }
        catch (SocketException ex) { throw new InvalidOperationException("Minecraft-сервер RLMC не отвечает. Убедись, что мир открыт и на сервере установлен Fabric-мод RLMC 0.3.97 или новее.", ex); }
        await using var stream = client.GetStream();
        using var reader = new StreamReader(stream, Encoding.UTF8, false, 1024, leaveOpen:true);
        using var writer = new StreamWriter(stream, new UTF8Encoding(false), 1024, leaveOpen:true) { AutoFlush=true, NewLine="\n" };
        await writer.WriteLineAsync(command.AsMemory(), cancellationToken).ConfigureAwait(false);
        var response = await reader.ReadLineAsync(cancellationToken).ConfigureAwait(false);
        if (response is null || !response.StartsWith("OK|", StringComparison.Ordinal))
            throw new InvalidOperationException("Minecraft-сервер отклонил команду: " + (response ?? "нет ответа"));
        return response;
    }
}
