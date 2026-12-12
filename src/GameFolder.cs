namespace HacBrewPackLz;

/// <summary>A game laid out in folders, as extracting leaves it: exefs with main.npdm and control with control.nacp, and romfs, logo, htmldoc and
/// legalinfo when it has them. It's built into an NSP the same way the Switch app builds one.</summary>
internal sealed class GameFolder
{
    public required string Path { get; init; }
    public required string Name { get; init; }
    public required ulong TitleId { get; init; }
    public required uint Version { get; init; }
    /// <summary>The version the game shows, such as 1.0.2, from its control data. Null if it shows none.</summary>
    public string? DisplayVersion { get; init; }
    public required long Bytes { get; init; }
    public byte[]? Icon { get; init; }

    /// <summary>v34：解包出的 DLC 文件夹（只有 data/，没有 exefs/control），元数据靠文件夹名里的 TID 恢复。</summary>
    public bool IsDlc { get; init; }

    /// <summary>v34：DLC 所属本体的 TID，用于整合打包时按 TID 配对；本体文件夹为其自身 TID。</summary>
    public ulong ApplicationId { get; init; }

    public static bool IsOne(string folder) =>
        File.Exists(System.IO.Path.Combine(folder, "exefs", "main.npdm")) && File.Exists(System.IO.Path.Combine(folder, "control", "control.nacp")) &&
        !File.Exists(System.IO.Path.Combine(folder, NotFinished));

    /// <summary>v34：解包出的 DLC 文件夹：有 data/ 内容、文件夹名带 16 位十六进制 TID，且不是本体文件夹或半成品。</summary>
    public static bool IsDlcOne(string folder)
    {
        if (File.Exists(System.IO.Path.Combine(folder, NotFinished)) || IsOne(folder))
            return false;
        if (!Directory.Exists(System.IO.Path.Combine(folder, "data")))
            return false;
        return TitleIdFromName(folder) is not null;
    }

    /// <summary>v34：从文件夹名解析 16 位十六进制 TID（大小写不敏感），取最后出现的一个。</summary>
    public static ulong? TitleIdFromName(string folder)
    {
        string last = System.IO.Path.GetFileName(folder.TrimEnd(System.IO.Path.DirectorySeparatorChar, System.IO.Path.AltDirectorySeparatorChar));
        var span = last.AsSpan();
        for (int i = span.Length - 16; i >= 0; i--)
        {
            bool hex = true;
            for (int j = 0; j < 16; j++)
            {
                char c = span[i + j];
                if (!Uri.IsHexDigit(c)) { hex = false; break; }
            }
            if (!hex)
                continue;
            // 前后不能是十六进制字符，避免从更长的十六进制串里截一段。
            if (i > 0 && Uri.IsHexDigit(span[i - 1])) continue;
            if (i + 16 < span.Length && Uri.IsHexDigit(span[i + 16])) continue;
            if (ulong.TryParse(span.Slice(i, 16), System.Globalization.NumberStyles.HexNumber,
                    System.Globalization.CultureInfo.InvariantCulture, out ulong tid) && tid != 0)
                return tid;
        }
        return null;
    }

    /// <summary>v34：Switch 规则——DLC 的本体 TID 为把 DLC TID 的低 13 位清零。</summary>
    public static ulong BaseOf(ulong dlcTitleId) => dlcTitleId & ~0x1FFFUL;

    /// <summary>
    /// What extracting puts in a game's folder first and takes away once all of it is out, the same on every version. While it's there, the
    /// folder's only part of a game, even with the exefs and control folders out already, which make it look like one: it's never listed, and
    /// extracting the game again clears it away first. A power cut or a crash part of the way through leaves it there.
    /// </summary>
    public const string NotFinished = "Not finished extracting.txt";

    public const string NotFinishedText = "hacBrewPackLZ was extracting a game into this folder and didn't finish. It isn't listed as a game. Extracting the game again starts afresh, or delete this folder.";

    public static GameFolder Open(string folder)
    {
        folder = System.IO.Path.GetFullPath(folder);
        // v34：解包出的 DLC 文件夹没有 npdm/nacp，靠文件夹名恢复 TID 与本体关联。
        if (IsDlcOne(folder))
        {
            ulong dlcTid = TitleIdFromName(folder)!.Value;
            long dlcBytes = RomFsBuilder.FolderBytes(System.IO.Path.Combine(folder, "data"));
            return new GameFolder
            {
                Path = folder, Name = System.IO.Path.GetFileName(folder), TitleId = dlcTid, Version = 0,
                Bytes = dlcBytes, Icon = IconIn(System.IO.Path.Combine(folder, "control")),
                IsDlc = true, ApplicationId = BaseOf(dlcTid), DisplayVersion = null,
            };
        }
        Npdm.Load(System.IO.Path.Combine(folder, "exefs", "main.npdm"), 0, null, out ulong titleId);
        string control = System.IO.Path.Combine(folder, "control");
        var nacp = File.ReadAllBytes(System.IO.Path.Combine(control, "control.nacp"));
        if (nacp.Length < Nacp.Size)
            throw new ToolException($"'{System.IO.Path.Combine(control, "control.nacp")}' is too small to be a NACP");
        string name = Nacp.Titles(nacp).Select(t => t.Name).FirstOrDefault(n => n.Length > 0) ?? System.IO.Path.GetFileName(folder);

        // Extracting leaves the version in the folder's name, and a game had better not come back older than it was.
        uint version = 0;
        string last = System.IO.Path.GetFileName(folder);
        int tag = last.LastIndexOf("[v", StringComparison.Ordinal);
        if (tag >= 0)
        {
            int end = last.IndexOf(']', tag);
            if (end > tag && uint.TryParse(last.AsSpan(tag + 2, end - tag - 2), out uint found))
                version = found;
        }

        // Counted as building it goes through it, links to folders and all, a link back to a folder it's in said as building it says it.
        long bytes = Parts(folder).Sum(RomFsBuilder.FolderBytes);
        return new GameFolder
        {
            Path = folder, Name = name, TitleId = titleId, Version = version, Bytes = bytes, Icon = IconIn(control),
            DisplayVersion = Nacp.DisplayVersion(nacp) is { Length: > 0 } shown ? shown : null,
            IsDlc = false, ApplicationId = titleId,
        };
    }

    /// <summary>The folders that go into the NSP.</summary>
    private static IEnumerable<string> Parts(string folder) =>
        new[] { "exefs", "romfs", "logo", "control", "htmldoc", "legalinfo" }.Select(p => System.IO.Path.Combine(folder, p)).Where(Directory.Exists);

    /// <summary>The icon in a control folder, or what the control NCA's RomFS holds: the English one if there is one, which most games have.</summary>
    public static byte[]? IconIn(string control)
    {
        try
        {
            string english = System.IO.Path.Combine(control, "icon_AmericanEnglish.dat");
            string? path = File.Exists(english) ? english : Directory.EnumerateFiles(control, "icon_*.dat").FirstOrDefault();
            return path is null ? null : File.ReadAllBytes(path);
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return null;
        }
    }

    /// <summary>The options to build it with: what's chosen for compression and where NSPs go, and everything about the folders from the folder.</summary>
    public Options BuildOptions(Options chosen)
    {
        string Part(string name) => System.IO.Path.Combine(Path, name);
        string? Optional(string name) => Directory.Exists(Part(name)) ? Part(name) : null;
        chosen.ExefsDir = Part("exefs");
        chosen.RomfsDir = Part("romfs");
        chosen.LogoDir = Part("logo");
        chosen.ControlDir = Part("control");
        chosen.HtmlDocDir = Optional("htmldoc");
        chosen.LegalInfoDir = Optional("legalinfo");
        chosen.NoRomfs = !Directory.Exists(chosen.RomfsDir);
        chosen.NoLogo = !Directory.Exists(chosen.LogoDir);
        chosen.TitleId = 0;
        chosen.TitleName = null;
        chosen.TitlePublisher = null;
        chosen.NoPatchNacpLogo = false;
        chosen.TitleVersion = Version;
        string directory = chosen.NspDirSet ? chosen.NspDir : System.IO.Path.GetDirectoryName(Path)!;
        // Beside the folder, where the game it was extracted from may well be, under this very name.
        chosen.OutputPath = LocalNames.FreePath(System.IO.Path.Combine(directory, FileNames.ForGame(Name, TitleId, Version, 0, chosen.Compress, chosen.Name, DisplayVersion)));
        return chosen;
    }

    /// <summary>Game folders in a folder and the folders in it, though not inside a game folder, which can hold anything.</summary>
    public static List<string> FindIn(string root, CancellationToken token = default)
    {
        var found = new List<string>();
        var pending = new Stack<string>();
        pending.Push(root);
        while (pending.Count > 0)
        {
            // A whole drive can take a while, and being asked to stop shouldn't have to wait for the end of it.
            token.ThrowIfCancellationRequested();
            string folder = pending.Pop();
            // v34：本体文件夹与解包出的 DLC 文件夹都作为游戏文件夹列出；DLC 文件夹含 data/ 与 TID 名。
            if (IsOne(folder) || IsDlcOne(folder))
            {
                found.Add(folder);
                continue;
            }
            try
            {
                foreach (var child in new DirectoryInfo(folder).EnumerateDirectories())
                {
                    // A link back up would go round forever. What's been saved from inside games is a few of their parts, never a game, and
                    // could pass for one or end up mixed into an extraction of one.
                    if (!child.Attributes.HasFlag(FileAttributes.ReparsePoint) && !string.Equals(child.Name, GameInside.FilesFromGames, StringComparison.OrdinalIgnoreCase))
                        pending.Push(child.FullName);
                }
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
            }
        }
        found.Sort(StringComparer.OrdinalIgnoreCase);
        return found;
    }
}
