using System.ComponentModel;
using System.Globalization;
using System.Runtime.CompilerServices;
using RLMCLauncher.Services;

namespace RLMCLauncher.Models;

public sealed record BalanceDefinition(
    string Key, string Title, string Description, string Group,
    double Minimum, double Maximum, double Default, double Step, string Unit = "");

public sealed class BalanceSetting : INotifyPropertyChanged
{
    private double _value;
    private string _inputValue = string.Empty;
    public BalanceDefinition Definition { get; }
    public string Key => Definition.Key;
    public string Title => LauncherLocalization.Translate(Definition.Title, LauncherLocalization.CurrentLanguage);
    public string Description => LauncherLocalization.Translate(Definition.Description, LauncherLocalization.CurrentLanguage);
    public double Minimum => Definition.Minimum;
    public double Maximum => Definition.Maximum;
    public double Step => Definition.Step;
    public double LargeStep => Math.Max(Step, (Maximum - Minimum) / 10.0);
    public string Unit => LauncherLocalization.Translate(Definition.Unit, LauncherLocalization.CurrentLanguage);
    public string MinimumLabel => Minimum.ToString("0.###", CultureInfo.CurrentCulture);
    public string MaximumLabel => Maximum.ToString("0.###", CultureInfo.CurrentCulture);

    public string InputValue
    {
        get => _inputValue;
        set
        {
            if (_inputValue == value) return;
            _inputValue = value;
            OnPropertyChanged();
        }
    }

    public bool CommitInputValue(string? text)
    {
        string candidate = text?.Trim() ?? string.Empty;
        if (!double.TryParse(candidate, NumberStyles.Float, CultureInfo.CurrentCulture, out double parsed) &&
            !double.TryParse(candidate, NumberStyles.Float, CultureInfo.InvariantCulture, out parsed))
        {
            InputValue = FormatInputValue(Value);
            return false;
        }

        if (!double.IsFinite(parsed))
        {
            InputValue = FormatInputValue(Value);
            return false;
        }

        Value = Math.Clamp(parsed, Minimum, Maximum);
        InputValue = FormatInputValue(Value);
        return true;
    }

    private static string FormatInputValue(double value) => value.ToString("0.###", CultureInfo.CurrentCulture);

    public double Value
    {
        get => _value;
        set
        {
            double clamped = Math.Clamp(value, Minimum, Maximum);
            if (Math.Abs(_value - clamped) < 0.0000001) return;
            _value = clamped;
            _inputValue = FormatInputValue(_value);
            OnPropertyChanged();
            OnPropertyChanged(nameof(InputValue));
            OnPropertyChanged(nameof(DisplayValue));
            OnPropertyChanged(nameof(QualitativeValue));
        }
    }

    public string DisplayValue
    {
        get
        {
            string number = Value.ToString(Step < 0.01 ? "0.000" : Step < 1 ? "0.00" : "0", CultureInfo.InvariantCulture);
            string unit = Unit;
            return string.IsNullOrEmpty(unit) ? number : $"{number} {unit}";
        }
    }

    public string QualitativeValue
    {
        get
        {
            double normalized = (Value - Minimum) / Math.Max(0.000001, Maximum - Minimum);
            string value = Key switch
            {
                "vehicle_damage_scale" => normalized < .2 ? "Очень низкий урон" : normalized < .45 ? "Низкий урон" : normalized < .7 ? "Высокий урон" : "Очень высокий урон",
                "vehicle_damage_max_per_hit" => normalized < .35 ? "Мягкий предел" : normalized < .7 ? "Средний предел" : "Высокий предел",
                "water_damping" or "lava_damping" => normalized < .33 ? "Сильное замедление" : normalized < .72 ? "Умеренное замедление" : "Слабое замедление",
                "mob_impact_damage_per_speed" or "mob_impact_damage_max" => normalized < .25 ? "Низкий урон" : normalized < .65 ? "Средний урон" : "Высокий урон",
                _ when Definition.Unit == "RL/s" => normalized < .33 ? "Низкое значение" : normalized < .72 ? "Среднее значение" : "Высокое значение",
                _ => normalized < .33 ? "Низкое значение" : normalized < .72 ? "Среднее значение" : "Высокое значение"
            };
            return LauncherLocalization.Translate(value, LauncherLocalization.CurrentLanguage);
        }
    }

    public BalanceSetting(BalanceDefinition definition, double value)
    {
        Definition = definition;
        _value = Math.Clamp(value, definition.Minimum, definition.Maximum);
        _inputValue = FormatInputValue(_value);
    }

    public void Reset() => Value = Definition.Default;
    public event PropertyChangedEventHandler? PropertyChanged;
    private void OnPropertyChanged([CallerMemberName] string? propertyName = null) =>
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
}

public sealed class BalanceGroup
{
    private readonly string _title;
    public string Title => LauncherLocalization.Translate(_title, LauncherLocalization.CurrentLanguage);
    public IReadOnlyList<BalanceSetting> Settings { get; }
    public BalanceGroup(string title, IReadOnlyList<BalanceSetting> settings)
    {
        _title = title;
        Settings = settings;
    }
}
