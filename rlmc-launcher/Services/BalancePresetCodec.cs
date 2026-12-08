using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using RLMCLauncher.Models;

namespace RLMCLauncher.Services;

/// <summary>Portable, versioned and integrity-checked text representation of RLMC balance settings.</summary>
public static class BalancePresetCodec
{
    private const string Prefix = "RLMCB1-";
    private const int MaxDecodedBytes = 32 * 1024;

    private sealed record PresetDocument(int Version, Dictionary<string, double> Values);

    public static string Export(IEnumerable<BalanceSetting> settings)
    {
        var values = settings.ToDictionary(x => x.Key, x => x.Value, StringComparer.Ordinal);
        var document = new PresetDocument(1, values);
        byte[] json = JsonSerializer.SerializeToUtf8Bytes(document);
        byte[] digest = SHA256.HashData(json);
        using var output = new MemoryStream();
        using (var deflate = new DeflateStream(output, CompressionLevel.Optimal, leaveOpen: true))
        {
            deflate.Write(json, 0, json.Length);
        }
        output.Write(digest, 0, 8);
        return Prefix + Base64UrlEncode(output.ToArray());
    }

    public static IReadOnlyDictionary<string, double> Import(string encoded)
    {
        if (string.IsNullOrWhiteSpace(encoded) || !encoded.StartsWith(Prefix, StringComparison.Ordinal))
            throw new FormatException("Строка не похожа на код RLMC-баланса или версия не поддерживается.");

        string body = encoded[Prefix.Length..].Trim();
        if (body.Length > 64 * 1024) throw new FormatException("Код баланса слишком длинный.");
        byte[] packed;
        try { packed = Base64UrlDecode(body); }
        catch (FormatException) { throw new FormatException("Код баланса повреждён: неверный формат строки."); }
        if (packed.Length < 10 || packed.Length > MaxDecodedBytes)
            throw new FormatException("Код баланса имеет недопустимый размер.");

        byte[] json;
        try
        {
            using var input = new MemoryStream(packed, 0, packed.Length - 8, writable: false);
            using var deflate = new System.IO.Compression.DeflateStream(input, System.IO.Compression.CompressionMode.Decompress);
            using var expanded = new MemoryStream();
            byte[] buffer = new byte[4096];
            int read;
            while ((read = deflate.Read(buffer, 0, buffer.Length)) > 0)
            {
                if (expanded.Length + read > MaxDecodedBytes)
                    throw new FormatException("Код баланса слишком большой.");
                expanded.Write(buffer, 0, read);
            }
            json = expanded.ToArray();
        }
        catch (InvalidDataException) { throw new FormatException("Не удалось распаковать код баланса: строка повреждена."); }

        byte[] expected = SHA256.HashData(json);
        if (!CryptographicOperations.FixedTimeEquals(expected.AsSpan(0, 8), packed.AsSpan(packed.Length - 8, 8)))
            throw new FormatException("Контрольная сумма не совпадает: код баланса повреждён или изменён.");

        PresetDocument? document;
        try { document = JsonSerializer.Deserialize<PresetDocument>(json); }
        catch (JsonException) { throw new FormatException("В коде баланса отсутствуют корректные данные."); }
        if (document is null || document.Version != 1 || document.Values is null)
            throw new FormatException("Версия или структура кода баланса не поддерживается.");

        var definitions = BalanceConfiguration.Definitions.ToDictionary(x => x.Key, StringComparer.Ordinal);
        if (document.Values.Count != definitions.Count || document.Values.Keys.Any(key => !definitions.ContainsKey(key)))
            throw new FormatException("Набор параметров не совпадает с этой версией RLMC Launcher.");

        foreach (var definition in definitions.Values)
        {
            if (!document.Values.TryGetValue(definition.Key, out double value) || !double.IsFinite(value))
                throw new FormatException($"В коде отсутствует корректное значение «{definition.Key}».");
            if (value < definition.Minimum || value > definition.Maximum)
                throw new FormatException($"Значение «{definition.Key}» выходит за допустимый диапазон {definition.Minimum}–{definition.Maximum}.");
        }
        return document.Values;
    }

    private static string Base64UrlEncode(byte[] bytes) =>
        Convert.ToBase64String(bytes).TrimEnd('=').Replace('+', '-').Replace('/', '_');

    private static byte[] Base64UrlDecode(string value)
    {
        string base64 = value.Replace('-', '+').Replace('_', '/');
        base64 += new string('=', (4 - base64.Length % 4) % 4);
        return Convert.FromBase64String(base64);
    }
}
