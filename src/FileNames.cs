namespace HacBrewPackLz;

/// <summary>Which parts a game's file name has after the game's name. All of them to begin with, the version as its number. Readable puts the
/// version the game shows in place of the number, while Version is on.</summary>
internal readonly record struct NameParts(bool TitleId = true, bool Version = true, bool DlcCount = true, bool Lz4 = true, bool Readable = false);

/// <summary>What a game's new file is called: its name, then each part that's ticked, in brackets. The Switch names them the same way
/// (fileNameForGame).</summary>
internal static class FileNames
{
    /// <summary>How the version goes in a name, as Settings and --versioninname give it: Readable is the one the game shows, Number the one
    /// the console counts.</summary>
    public static readonly string[] VersionChoices = ["可读", "数字", "关闭"];

    /// <summary>These parts with the version as one of <see cref="VersionChoices"/>, in any case. Null for anything else.</summary>
    public static NameParts? WithVersion(NameParts parts, string choice) => choice.ToLowerInvariant() switch
    {
        "readable" => parts with { Version = true, Readable = true },
        "number" => parts with { Version = true, Readable = false },
        "off" => parts with { Version = false, Readable = false },
        _ => null,
    };

    /// <param name="shownVersion">The version the game shows, such as 1.0.2, for Readable. Without one, the number goes in.</param>
    public static string ForGame(string gameName, ulong titleId, uint version, int dlcCount, bool compressed, NameParts parts, string? shownVersion = null)
    {
        string readable = parts.Readable ? ReadableVersion(shownVersion) : "";
        string brackets = (parts.TitleId ? $"[{titleId:X16}]" : "") + (!parts.Version ? "" : readable.Length > 0 ? $"[v{readable}]" : $"[v{version}]")
            + (parts.DlcCount && dlcCount > 0 ? $"[{dlcCount}DLC]" : "") + (parts.Lz4 && compressed ? "[LZ4]" : "");
        string name = LocalNames.ForOutputName(gameName);
        // Windows takes Con.nsp for a device, and ".nsp" is no name at all, so such a name has the title ID whatever's ticked.
        if (brackets.Length == 0 && (name.Length == 0 || LocalNames.IsDeviceName(name)))
            brackets = $"[{titleId:X16}]";
        return string.Join(" ", new[] { name, brackets }.Where(s => s.Length > 0)) + ".nsp";
    }

    /// <summary>The version a game shows, as it goes in a name: plain letters, digits and marks only, without what a file name can't hold or
    /// brackets, without spaces or dots at its ends, and without a "v" of its own before a digit, as the name gives it one. Empty when nothing's
    /// left, and the number goes in then. The Switch does the same (readableVersion), so both name a copy alike.</summary>
    public static string ReadableVersion(string? shown)
    {
        if (shown is null)
            return "";
        var kept = new System.Text.StringBuilder();
        foreach (char c in shown)
        {
            if (c >= ' ' && c <= '~' && "\\/:*?\"<>|[]".IndexOf(c) < 0)
                kept.Append(c);
        }
        string version = kept.ToString().Trim(' ', '.');
        if (version.Length > 1 && (version[0] is 'v' or 'V') && char.IsAsciiDigit(version[1]))
            version = version[1..];
        return version;
    }
}
