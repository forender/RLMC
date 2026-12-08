using System.IO;
using System.Reflection;
using System.Security.Cryptography;

namespace RLMCLauncher.Services;

/// <summary>Extracts the native Input Router embedded in the single-file launcher.
/// The only distributed file remains RLMCLauncher.exe; the native child executable
/// is placed in a versioned per-user cache so Process.Start can run it normally.
/// </summary>
public static class RouterBinary
{
    private const string ResourceName = "RLMCLauncher.Resources.RLMCInputRouter.exe";

    public static string EnsureExtracted()
    {
        using Stream resource = Assembly.GetExecutingAssembly().GetManifestResourceStream(ResourceName)
            ?? throw new FileNotFoundException(
                "В этот RLMCLauncher.exe не встроен Input Router. Пересобери приложение через build_windows.bat.",
                ResourceName);

        using var buffer = new MemoryStream();
        resource.CopyTo(buffer);
        byte[] payload = buffer.ToArray();
        if (payload.Length < 64 * 1024)
            throw new InvalidDataException("Встроенный RLMCInputRouter.exe имеет подозрительно маленький размер.");

        string hash = Convert.ToHexString(SHA256.HashData(payload))[..16].ToLowerInvariant();
        string directory = Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "RLMC", "Launcher", "Router", hash);
        Directory.CreateDirectory(directory);

        string destination = Path.Combine(directory, "RLMCInputRouter.exe");
        if (File.Exists(destination) && new FileInfo(destination).Length == payload.Length)
            return destination;

        string temporary = destination + "." + Environment.ProcessId + ".tmp";
        try
        {
            File.WriteAllBytes(temporary, payload);
            File.Move(temporary, destination, overwrite: true);
        }
        finally
        {
            try { if (File.Exists(temporary)) File.Delete(temporary); } catch { }
        }

        return destination;
    }
}
