using System.Globalization;
using System.IO;
using System.Reflection;
using System.Text;
using RLMCLauncher.Models;

namespace RLMCLauncher.Services;

public static class BalanceConfiguration
{
    public static string DefaultPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
        "bakkesmod", "bakkesmod", "data", "rlmc-balance.ini");

    public static IReadOnlyList<BalanceDefinition> Definitions { get; } = new[]
    {
        new BalanceDefinition("vehicle_damage_scale", "Урон Rocket League машине", "Множитель урона автомобилю от огня, ударов Стива, стрел и взрывов.", "vehicle", .05, 3.0, .65, .05),
        new BalanceDefinition("vehicle_damage_max_per_hit", "Максимальный урон за событие", "Жёсткий предел потери HP за одно событие. Максимум ограничен 20 HP.", "vehicle", 1, 20, 20, 1, "HP"),

        new BalanceDefinition("water_damping", "Замедление в воде", "Множитель скорости за физический тик. Чем ближе к 1, тем слабее замедление.", "liquids", .80, 1.0, .975, .001),
        new BalanceDefinition("lava_damping", "Замедление в лаве", "Множитель скорости за физический тик. Чем ниже значение, тем сильнее замедление.", "liquids", .70, 1.0, .925, .001),
        new BalanceDefinition("car_water_min_speed", "Порог скорости машины в воде", "Ниже этой горизонтальной скорости замедление не применяется.", "liquids", 0, 5000, 300, 25, "RL/s"),
        new BalanceDefinition("car_lava_min_speed", "Порог скорости машины в лаве", "Ниже этой горизонтальной скорости замедление не применяется.", "liquids", 0, 5000, 200, 25, "RL/s"),
        new BalanceDefinition("ball_water_min_speed", "Порог скорости мяча в воде", "Минимальная горизонтальная скорость мяча для замедления.", "liquids", 0, 5000, 450, 25, "RL/s"),
        new BalanceDefinition("ball_lava_min_speed", "Порог скорости мяча в лаве", "Минимальная горизонтальная скорость мяча для замедления.", "liquids", 0, 5000, 300, 25, "RL/s"),
        new BalanceDefinition("car_water_max_speed", "Ограничение скорости машины в воде", "Максимальная горизонтальная скорость машины при контакте с водой.", "liquids", 100, 6000, 1800, 25, "RL/s"),
        new BalanceDefinition("car_lava_max_speed", "Ограничение скорости машины в лаве", "Максимальная горизонтальная скорость машины при контакте с лавой.", "liquids", 100, 6000, 1100, 25, "RL/s"),
        new BalanceDefinition("ball_water_max_speed", "Ограничение скорости мяча в воде", "Максимальная горизонтальная скорость мяча при контакте с водой.", "liquids", 100, 6000, 1800, 25, "RL/s"),
        new BalanceDefinition("ball_lava_max_speed", "Ограничение скорости мяча в лаве", "Максимальная горизонтальная скорость мяча при контакте с лавой.", "liquids", 100, 6000, 1100, 25, "RL/s"),

        new BalanceDefinition("mob_impact_damage_per_speed", "Урон сущностям от скорости", "Коэффициент урона машине по мобам и игрокам за скорость столкновения.", "mobs", 0, .25, .009, .001),
        new BalanceDefinition("mob_impact_damage_max", "Максимальный урон сущности", "Потолок урона одному мобу или игроку за одно столкновение.", "mobs", 0, 100, 20, 1, "HP"),

        new BalanceDefinition("melee_car_knockback_base", "Базовый толчок машины от удара Стива", "Начальное изменение скорости машины при ближней атаке.", "melee", 0, 8000, 450, 25, "RL/s"),
        new BalanceDefinition("melee_car_knockback_per_level", "Толчок машины за уровень отбрасывания", "Дополнительное изменение скорости за уровень зачарования.", "melee", 0, 8000, 650, 25, "RL/s"),
        new BalanceDefinition("melee_car_knockback_max", "Максимальный толчок машины от удара", "Верхний предел изменения скорости машины.", "melee", 0, 10000, 3500, 50, "RL/s"),
        new BalanceDefinition("melee_ball_knockback_base", "Базовый толчок мяча от удара Стива", "Начальное изменение скорости мяча при ближней атаке.", "melee", 0, 8000, 750, 25, "RL/s"),
        new BalanceDefinition("melee_ball_knockback_per_damage", "Толчок мяча за урон оружия", "Дополнительный толчок мяча в зависимости от урона оружия.", "melee", 0, 8000, 360, 25, "RL/s"),
        new BalanceDefinition("melee_ball_knockback_per_level", "Толчок мяча за уровень отбрасывания", "Дополнительный толчок мяча за уровень зачарования.", "melee", 0, 8000, 1250, 25, "RL/s"),
        new BalanceDefinition("melee_ball_knockback_max", "Максимальный толчок мяча от удара", "Верхний предел изменения скорости мяча.", "melee", 0, 10000, 5000, 50, "RL/s"),

        new BalanceDefinition("arrow_ball_knockback_base", "Базовый толчок мяча от стрелы", "Начальное изменение скорости мяча при попадании стрелы.", "arrows", 0, 8000, 1200, 25, "RL/s"),
        new BalanceDefinition("arrow_ball_knockback_per_damage", "Толчок мяча за урон стрелы", "Дополнительный толчок мяча на единицу урона стрелы.", "arrows", 0, 8000, 350, 25, "RL/s"),
        new BalanceDefinition("arrow_ball_knockback_max", "Максимальный толчок мяча от стрелы", "Верхний предел изменения скорости мяча.", "arrows", 0, 10000, 3500, 50, "RL/s"),
        new BalanceDefinition("arrow_car_knockback_base", "Базовый толчок машины от стрелы", "Начальное изменение скорости машины при попадании стрелы.", "arrows", 0, 8000, 350, 25, "RL/s"),
        new BalanceDefinition("arrow_car_knockback_per_damage", "Толчок машины за урон стрелы", "Дополнительный толчок машины на единицу урона стрелы.", "arrows", 0, 8000, 30, 5, "RL/s"),
        new BalanceDefinition("arrow_car_knockback_max", "Максимальный толчок машины от стрелы", "Верхний предел изменения скорости машины.", "arrows", 0, 10000, 2000, 50, "RL/s"),

        new BalanceDefinition("kickoff_lock_ticks", "Заморозка Стива на старте раунда", "Длительность блокировки движения. 20 тиков ≈ 1 секунда.", "match", 1, 120, 60, 1, "тиков")
    };

    public static Dictionary<string, double> ReadValues(string path)
    {
        EnsureFile(path);
        var result = new Dictionary<string, double>(StringComparer.Ordinal);
        foreach (var line in File.ReadLines(path))
        {
            string content = StripComment(line);
            int equals = content.IndexOf('=');
            if (equals < 0) continue;
            string key = content[..equals].Trim();
            string value = content[(equals + 1)..].Trim();
            if (key.Length == 0) continue;
            if (double.TryParse(value, NumberStyles.Float, CultureInfo.InvariantCulture, out double number) && double.IsFinite(number))
                result[key] = number;
        }
        return result;
    }

    public static void EnsureFile(string path)
    {
        string fullPath = Path.GetFullPath(path);
        string directory = Path.GetDirectoryName(fullPath)!;
        Directory.CreateDirectory(directory);
        if (!File.Exists(fullPath))
        {
            using Stream? defaults = Assembly.GetExecutingAssembly()
                .GetManifestResourceStream("RLMCLauncher.Resources.BalanceDefaults.ini");
            if (defaults is not null)
            {
                using var destination = new FileStream(fullPath, FileMode.CreateNew, FileAccess.Write, FileShare.None);
                defaults.CopyTo(destination);
            }
            else
            {
                File.WriteAllText(fullPath, BuildDefaults(), new UTF8Encoding(false));
            }
        }
    }

    public static void Save(string path, IReadOnlyCollection<BalanceSetting> settings)
    {
        EnsureFile(path);
        string[] lines = File.ReadAllLines(path);
        var values = settings.ToDictionary(x => x.Key, x => x.Value.ToString("0.###", CultureInfo.InvariantCulture), StringComparer.Ordinal);
        var found = new HashSet<string>(StringComparer.Ordinal);
        var output = new List<string>(lines.Length + values.Count + 2);

        foreach (string line in lines)
        {
            int equals = line.IndexOf('=');
            if (equals < 0)
            {
                output.Add(line);
                continue;
            }
            string key = line[..equals].Trim();
            if (!values.TryGetValue(key, out string? newValue))
            {
                output.Add(line);
                continue;
            }
            output.Add(ReplaceValuePreservingComment(line, equals, newValue));
            found.Add(key);
        }

        var missing = values.Where(pair => !found.Contains(pair.Key)).ToArray();
        if (missing.Length > 0)
        {
            if (output.Count > 0 && output[^1].Length > 0) output.Add(string.Empty);
            output.Add("# RLMC Launcher managed values");
            foreach (var pair in missing) output.Add($"{pair.Key}={pair.Value}");
        }

        string fullPath = Path.GetFullPath(path);
        string temp = fullPath + ".rlmc.tmp";
        File.WriteAllLines(temp, output, new UTF8Encoding(false));
        if (File.Exists(fullPath))
        {
            try { File.Replace(temp, fullPath, fullPath + ".bak", ignoreMetadataErrors: true); }
            catch { File.Copy(temp, fullPath, overwrite: true); File.Delete(temp); }
        }
        else File.Move(temp, fullPath);
    }

    private static string ReplaceValuePreservingComment(string line, int equals, string newValue)
    {
        string head = line[..(equals + 1)];
        string tail = line[(equals + 1)..];
        int commentAt = tail.IndexOfAny(new[] { '#', ';' });
        string numericPart = commentAt >= 0 ? tail[..commentAt] : tail;
        string comment = commentAt >= 0 ? tail[commentAt..] : string.Empty;
        int leading = numericPart.Length - numericPart.TrimStart().Length;
        int trailing = numericPart.Length - numericPart.TrimEnd().Length;
        string leftSpace = numericPart[..leading];
        string rightSpace = trailing > 0 ? numericPart[^trailing..] : string.Empty;
        return head + leftSpace + newValue + rightSpace + comment;
    }

    private static string StripComment(string line)
    {
        int marker = line.IndexOfAny(new[] { '#', ';' });
        return marker >= 0 ? line[..marker] : line;
    }

    private static string BuildDefaults() =>
        "# RLMC gameplay balance. Speeds use Rocket League units per second.\n" +
        string.Join("\n", Definitions.Select(d => $"{d.Key}={d.Default.ToString("0.###", CultureInfo.InvariantCulture)}")) + "\n";
}
