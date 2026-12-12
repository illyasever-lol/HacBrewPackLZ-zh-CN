using System.Security.Cryptography;

namespace HacBrewPackLz;

/// <summary>Builds an NSP from folders.</summary>
internal sealed class Builder
{
    private readonly Options _options;
    private readonly NcaWriter _writer;

    private NspWriter _nsp = null!;

    public string? OutputPath { get; private set; }

    public Builder(Options options, Keyset keyset)
    {
        _options = options;
        int generationIndex = options.KeyGeneration - 1;
        var keyAreaKey = keyset.TryKeyAreaKeyApplication(generationIndex)
            ?? throw new ToolException($"key_area_key_application_{generationIndex:x2} (for keygeneration {options.KeyGeneration}) is not present in the keyset file");
        _writer = new NcaWriter(keyset.HeaderKey, keyAreaKey, options.KeyAreaKey, options.KeyGeneration, options.SdkVersion);
    }

    public int Run()
    {
        using RSA? signer = _options.NoSignNcaSig2 ? null : RSA.Create(2048);
        byte[]? modulus = signer?.ExportParameters(false).Modulus;

        var npdm = Npdm.Load(Path.Combine(_options.ExefsDir, "main.npdm"), _options.TitleId, modulus, out ulong titleId);
        var nacp = Nacp.Load(Path.Combine(_options.ControlDir, "control.nacp"), _options.TitleId, _options.TitleName,
            _options.TitlePublisher, !_options.NoPatchNacpLogo);
        CheckDirectories(_options);

        string nspPath = _options.OutputPath ?? Path.Combine(_options.NspDir, $"{titleId:x16}.nsp");
        string nspDir = Path.GetDirectoryName(Path.GetFullPath(nspPath))!;
        Directory.CreateDirectory(nspDir);
        RoomCheck.ForBuild(_options, nspDir);

        int contentCount = 2 + (_options.HtmlDocDir is null ? 0 : 1) + (_options.LegalInfoDir is null ? 0 : 1);

        Ui.Info($"Title ID: {titleId:x16}");
        CompressionSummary? summary = null;
        var records = new List<ContentRecord>();
        using (_nsp = new NspWriter(nspPath, contentCount))
        {
            records.Add(new ContentRecord(WriteProgramNca(titleId, npdm, signer, ref summary), Cnmt.ContentTypeProgram));
            records.Add(new ContentRecord(WriteRomFsNca("Control", NcaContentType.Control, _options.ControlDir, titleId, ControlFiles(nacp)), Cnmt.ContentTypeControl));
            if (_options.HtmlDocDir is { } html)
                records.Add(new ContentRecord(WriteRomFsNca("HtmlDoc", NcaContentType.Manual, html, titleId, null), Cnmt.ContentTypeHtmlDocument));
            if (_options.LegalInfoDir is { } legal)
                records.Add(new ContentRecord(WriteRomFsNca("LegalInfo", NcaContentType.Manual, legal, titleId, null), Cnmt.ContentTypeLegalInformation));

            uint requiredSystemVersion = _options.RequiredSystemVersion ?? (summary is null ? 0 : Options.CompressionMinSystemVersion);
            var cnmt = Cnmt.Build(titleId, _options.TitleVersion ?? 0, requiredSystemVersion, records);
            WriteMetaNca(titleId, cnmt);

            _nsp.Finish();
            if (_options.KeepNcaDir)
                _nsp.ExportNcas(_options.NcaDir);
        }

        OutputPath = nspPath;
        PrintSummary(titleId, nspPath, summary);
        return 0;
    }

    private NcaInfo WriteProgramNca(ulong titleId, byte[] npdm, RSA? signer, ref CompressionSummary? summary)
    {
        var sections = new NcaSection?[3];

        Ui.Detail("正在计算 ExeFS 哈希");
        sections[0] = NcaSections.Pfs0(BuildPfs0(_options.ExefsDir, new Dictionary<string, byte[]> { ["main.npdm"] = npdm }),
            NcaSections.ExefsHashBlockSize, !_options.Plaintext);

        if (!_options.NoLogo)
            sections[2] = NcaSections.Pfs0(BuildPfs0(_options.LogoDir, null), NcaSections.LogoHashBlockSize, encrypted: false);

        if (_options.NoRomfs)
            return _nsp.WriteNca(_writer, "Program", NcaContentType.Program, titleId, sections, signer);

        var image = RomFsBuilder.Build(_options.RomfsDir);
        if (!_options.Compress)
        {
            var hashing = new ProgressReporter("正在计算 RomFS 哈希", image.Length);
            sections[1] = NcaSections.RomFs(image, !_options.Plaintext, hashing);
            hashing.Done();
            return _nsp.WriteNca(_writer, "Program", NcaContentType.Program, titleId, sections, signer);
        }

        var builder = _nsp.BeginNca(_writer);
        builder.Add(0, sections[0]!);
        var progress = new ProgressReporter("正在压缩 RomFS", image.Length, showOutputSize: true);
        var compressed = builder.AddCompressed(1, image, _options.BlockSize, _options.Level, _options.Threads, !_options.Plaintext, progress);
        progress.Done();
        if (sections[2] is { } logo)
            builder.Add(2, logo);

        summary = new CompressionSummary(compressed.VirtualSize, compressed.DataSize, compressed.Lz4Blocks, compressed.StoredBlocks, compressed.EntryCount, compressed.SharedBytes);
        return _nsp.EndNca(builder, NcaContentType.Program, titleId, signer);
    }

    /// <summary>What the control folder's files are built with: the name and icons patched in, and without the mark of a copy it was extracted
    /// from, which would say what that copy was made at. The Switch builds it the same way.</summary>
    public static Dictionary<string, byte[]?> ControlFiles(byte[] nacp) => new() { ["control.nacp"] = nacp, [CopyMark.FileName] = null };

    private NcaInfo WriteRomFsNca(string label, NcaContentType type, string directory, ulong titleId, IReadOnlyDictionary<string, byte[]?>? replacements)
    {
        var sections = new NcaSection?[] { NcaSections.RomFs(RomFsBuilder.Build(directory, replacements), !_options.Plaintext, null) };
        return _nsp.WriteNca(_writer, label, type, titleId, sections, null);
    }

    private void WriteMetaNca(ulong titleId, byte[] cnmt)
    {
        var pfs0 = Pfs0Builder.Build([(Cnmt.FileName(titleId), new BytesSource(cnmt))]);
        var sections = new NcaSection?[] { NcaSections.Pfs0(pfs0, NcaSections.MetaHashBlockSize, !_options.Plaintext) };
        _nsp.WriteNca(_writer, "Meta", NcaContentType.Meta, titleId, sections, null, ".cnmt.nca");
    }

    public static ConcatSource BuildPfs0(string directory, IReadOnlyDictionary<string, byte[]>? replacements)
    {
        var files = new DirectoryInfo(directory).EnumerateFiles()
            .OrderBy(f => f.Name, StringComparer.OrdinalIgnoreCase)
            .Select(f => (f.Name, replacements is not null && replacements.TryGetValue(f.Name, out var data)
                ? (DataSource)new BytesSource(data)
                : new FileSource(f.FullName, f.Length)));
        return Pfs0Builder.Build(files);
    }

    public static void CheckDirectories(Options options)
    {
        if (!options.NoRomfs && !Directory.Exists(options.RomfsDir))
            throw new ToolException($"RomFS directory '{options.RomfsDir}' not found (use --romfsdir or --noromfs)");
        if (!options.NoLogo && !Directory.Exists(options.LogoDir))
            throw new ToolException($"Logo directory '{options.LogoDir}' not found (use --logodir or --nologo)");
        foreach (var dir in new[] { options.HtmlDocDir, options.LegalInfoDir })
        {
            if (dir is not null && !Directory.Exists(dir))
                throw new ToolException($"Directory '{dir}' not found");
        }
    }

    /// <summary>v34：一个解包出的 DLC 文件夹，元数据靠文件夹名恢复。</summary>
    public readonly record struct DlcInput(string DataDir, ulong TitleId, ulong BaseId);

    /// <summary>v34：把本体文件夹与若干 DLC 文件夹打成一个 NSP（整合打包）。每个标题各写一份 CNMT，
    /// DLC 只写 Data NCA + AddOnContent CNMT，本体照常写 Program/Control + Application CNMT。</summary>
    public string RunWithDlcs(IReadOnlyList<DlcInput> dlcs, string outputPath)
    {
        using RSA? signer = _options.NoSignNcaSig2 ? null : RSA.Create(2048);
        var npdm = Npdm.Load(Path.Combine(_options.ExefsDir, "main.npdm"), _options.TitleId, signer?.ExportParameters(false).Modulus, out ulong titleId);
        var nacp = Nacp.Load(Path.Combine(_options.ControlDir, "control.nacp"), _options.TitleId, _options.TitleName,
            _options.TitlePublisher, !_options.NoPatchNacpLogo);
        CheckDirectories(_options);
        string nspPath = outputPath;
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(nspPath))!);
        // v34：本体固定 Program + Control，HtmlDoc/LegalInfo 按需，每个 DLC 各有 1 个 Data NCA。
        int contentCount = 2 + (_options.HtmlDocDir is null ? 0 : 1) + (_options.LegalInfoDir is null ? 0 : 1) + dlcs.Count;
        int titleCount = 1 + dlcs.Count;
        using (_nsp = new NspWriter(nspPath, contentCount, titleCount))
        {
            var records = new List<ContentRecord>();
            CompressionSummary? summary = null;
            records.Add(new ContentRecord(WriteProgramNca(titleId, npdm, signer, ref summary), Cnmt.ContentTypeProgram));
            records.Add(new ContentRecord(WriteRomFsNca("Control", NcaContentType.Control, _options.ControlDir, titleId, ControlFiles(nacp)), Cnmt.ContentTypeControl));
            if (_options.HtmlDocDir is { } html)
                records.Add(new ContentRecord(WriteRomFsNca("HtmlDoc", NcaContentType.Manual, html, titleId, null), Cnmt.ContentTypeHtmlDocument));
            if (_options.LegalInfoDir is { } legal)
                records.Add(new ContentRecord(WriteRomFsNca("LegalInfo", NcaContentType.Manual, legal, titleId, null), Cnmt.ContentTypeLegalInformation));
            uint required = _options.RequiredSystemVersion ?? (summary is null ? 0 : Options.CompressionMinSystemVersion);
            WriteMeta(titleId, Cnmt.Build(titleId, _options.TitleVersion ?? 0, required, records));
            // 每个 DLC：Data NCA + AddOnContent CNMT。
            foreach (var dlc in dlcs)
                WriteDlc(dlc);
            _nsp.Finish();
        }
        OutputPath = nspPath;
        PrintSummary(titleId, nspPath, null);
        return nspPath;
    }

    /// <summary>v34：把解包出的 DLC 文件夹单独打包成一个 DLC NSP。</summary>
    public string RunDlcOnly(DlcInput dlc, string outputPath)
    {
        using RSA? signer = _options.NoSignNcaSig2 ? null : RSA.Create(2048);
        string nspPath = outputPath;
        Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(nspPath))!);
        using (_nsp = new NspWriter(nspPath, 1, 1))
        {
            WriteDlc(dlc);
            _nsp.Finish();
        }
        OutputPath = nspPath;
        Ui.Info($"已创建 DLC NSP：{nspPath}（{ProgressReporter.Format(new FileInfo(nspPath).Length)}）");
        return nspPath;
    }

    /// <summary>v34：写一个 DLC 的 Data NCA 与 AddOnContent CNMT。</summary>
    private void WriteDlc(DlcInput dlc)
    {
        var sections = new NcaSection?[] { NcaSections.RomFs(RomFsBuilder.Build(dlc.DataDir), !_options.Plaintext, null) };
        var data = _nsp.WriteNca(_writer, "Data", NcaContentType.Data, dlc.TitleId, sections, null);
        var records = new List<ContentRecord> { new(data, Cnmt.ContentTypeData) };
        WriteMeta(dlc.TitleId, Cnmt.BuildAddOn(dlc.TitleId, dlc.BaseId, records));
    }

    private void WriteMeta(ulong titleId, byte[] cnmt)
    {
        var pfs0 = Pfs0Builder.Build([(Cnmt.FileName(titleId, cnmt[0x0C]), new BytesSource(cnmt))]);
        var sections = new NcaSection?[] { NcaSections.Pfs0(pfs0, NcaSections.MetaHashBlockSize, !_options.Plaintext) };
        _nsp.WriteNca(_writer, "Meta", NcaContentType.Meta, titleId, sections, null, ".cnmt.nca");
    }

    private void PrintSummary(ulong titleId, string nspPath, CompressionSummary? summary)
    {
        Ui.Info("");
        Ui.Heading("摘要");
        Ui.Info("");
        Ui.Info($"Title ID: {titleId:x16}");
        uint sdk = _options.SdkVersion;
        Ui.Info($"SDK 版本：{(sdk >> 24) & 0xFF}.{(sdk >> 16) & 0xFF}.{(sdk >> 8) & 0xFF}.{sdk & 0xFF}");
        Ui.Info($"区段加密方式：{(_options.Plaintext ? "不加密" : "常规加密")}");
        Ui.Info($"密钥世代：{_options.KeyGeneration}");
        Ui.Info($"密钥区密钥 2：{Convert.ToHexString(_options.KeyAreaKey)}");
        Ui.Info($"Program NCA 的 RomFS 区段：{(_options.NoRomfs ? "无" : summary is null ? "有（未压缩）" : "有（LZ4 压缩）")}");
        Ui.Info($"Program NCA 的 Logo 区段：{(_options.NoLogo ? "无" : "有")}");
        Ui.Info($"HtmlDoc NCA：{(_options.HtmlDocDir is null ? "无" : "有")}");
        Ui.Info($"LegalInfo NCA：{(_options.LegalInfoDir is null ? "无" : "有")}");
        if (summary is { } s)
        {
            Ui.Info($"RomFS 大小：{ProgressReporter.Format(s.VirtualSize)}");
            Ui.Info($"RomFS 压缩为：{ProgressReporter.Format(s.DataSize)}（{s.DataSize * 100.0 / s.VirtualSize:0.0}%，节省 {ProgressReporter.Format(Math.Max(s.VirtualSize - s.DataSize, 0))}）");
            Ui.Info($"RomFS 块：{s.Lz4Blocks} 个 LZ4，{s.StoredBlocks} 个原样存储（{s.EntryCount} 个表项，块大小 {ProgressReporter.Format(_options.BlockSize)}，级别 {_options.Level}）");
            if (s.SharedBytes > 0)
                Ui.Info($"RomFS 中的重复数据：{ProgressReporter.Format(s.SharedBytes)}，只存一份");
        }
        Ui.Info($"已创建 NSP：{nspPath}（{ProgressReporter.Format(new FileInfo(nspPath).Length)}）");
    }

    private sealed record CompressionSummary(long VirtualSize, long DataSize, long Lz4Blocks, long StoredBlocks, int EntryCount, long SharedBytes);
}
