using System.IO;
using System.Text.Json;

namespace RLMCLauncher.Models;

public sealed class LauncherPreferences
{
    public bool AutoStartInputRouter { get; set; } = true;
    public string Language { get; set; } = "en";
    public string PauseHotkeyKey { get; set; } = "F8";
    public int PauseHotkeyModifiers { get; set; } = 3; // Ctrl + Shift
    public bool HasOpenedBefore { get; set; }
    public int InstallCurrentStep { get; set; }
    public int InstallStepVersion { get; set; }
    public string MinecraftInstallRoute { get; set; } = string.Empty;
    public string? RocketLeagueBinPath { get; set; }
    public string? BakkesPluginsPath { get; set; }
    public bool InstallCompleted { get; set; }
    public bool InputRouterWarningAcknowledged { get; set; }

    public static string SettingsPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
        "RLMC", "launcher-settings.json");

    // Keep the UI language in a dedicated per-user file so unrelated settings migrations
    // or a damaged preferences JSON cannot silently reset the selected language.
    public static string LanguagePath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "RLMC", "Launcher", "language.txt");

    public static LauncherPreferences Load()
    {
        try
        {
            var settings = File.Exists(SettingsPath)
                ? JsonSerializer.Deserialize<LauncherPreferences>(File.ReadAllText(SettingsPath)) ?? new LauncherPreferences()
                : new LauncherPreferences();
            if (settings.PauseHotkeyModifiers is < 0 or > 7) settings.PauseHotkeyModifiers = 3;
            if (string.IsNullOrWhiteSpace(settings.PauseHotkeyKey)) settings.PauseHotkeyKey = "F8";
            settings.Language = ReadSavedLanguage() ?? NormalizeLanguage(settings.Language);
            return settings;
        }
        catch
        {
            var fallback = new LauncherPreferences();
            fallback.Language = ReadSavedLanguage() ?? "en";
            return fallback;
        }
    }

    public void Save()
    {
        // Commit the language first so it survives even if another preference cannot be written.
        SaveLanguage(Language);
        WriteAtomically(SettingsPath, JsonSerializer.Serialize(this, new JsonSerializerOptions { WriteIndented = true }));
    }

    private static readonly HashSet<string> SupportedLanguages = new(StringComparer.OrdinalIgnoreCase)
        { "ru", "en", "es", "de", "fr", "pt-BR" };

    public static string NormalizeLanguage(string? language)
    {
        string candidate = (language ?? "en").Trim();
        return SupportedLanguages.Contains(candidate) ? SupportedLanguages.First(x => x.Equals(candidate, StringComparison.OrdinalIgnoreCase)) : "en";
    }

    public static string? ReadSavedLanguage()
    {
        try
        {
            if (!File.Exists(LanguagePath)) return null;
            string value = File.ReadAllText(LanguagePath).Trim();
            return SupportedLanguages.Contains(value) ? NormalizeLanguage(value) : null;
        }
        catch { return null; }
    }

    public static void SaveLanguage(string? language)
        => WriteAtomically(LanguagePath, NormalizeLanguage(language) + Environment.NewLine);

    private static void WriteAtomically(string path, string contents)
    {
        string directory = Path.GetDirectoryName(path)!;
        Directory.CreateDirectory(directory);
        string temp = path + ".tmp";
        using (var stream = new FileStream(temp, FileMode.Create, FileAccess.Write, FileShare.None))
        using (var writer = new StreamWriter(stream))
        {
            writer.Write(contents);
            writer.Flush();
            stream.Flush(flushToDisk: true);
        }

        if (File.Exists(path))
        {
            try { File.Replace(temp, path, null, ignoreMetadataErrors: true); }
            catch (PlatformNotSupportedException) { File.Copy(temp, path, overwrite: true); File.Delete(temp); }
            catch (IOException) { File.Copy(temp, path, overwrite: true); File.Delete(temp); }
        }
        else File.Move(temp, path);
    }
}
