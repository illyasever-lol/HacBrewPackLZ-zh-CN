// Checks the list the GUI, the home screen and Android share against itself, rather than against what someone thought to write down.
// Settings get changed, games ticked, analyzed and compressed, in an order that comes from a seed, and after each step:
//   - a fresh session, with the same files and settings, has to show the same list, as anything else is something the running one
//     didn't keep up with;
//   - what a row says it comes to is checked against what converting it really comes to;
//   - what's asked about games, such as their gaining nothing, is checked against what their rows say;
//   - a job shows only its games, with what came of each, and going back to the list from it puts what it compressed under Done.
//
//   session_check <prod.keys> <work folder> <seed> <steps> <game files or folders>...
//
// It uses its own settings, in the work folder, and only writes there.
namespace HacBrewPackLz;

internal sealed class QuietSink : IUiSink
{
    public TimeSpan ProgressInterval => TimeSpan.FromSeconds(1);
    public void Message(UiLevel level, string text) { }
    public void Progress(ProgressSnapshot snapshot) { }
    public void ProgressDone(string label, TimeSpan elapsed) { }
}

internal static class Program
{
    private static int s_failures;
    private static int s_passes;
    private static string s_work = "";
    private static string[] s_inputs = [];
    private static Keyset? s_keyset;
    private static readonly Dictionary<string, long> s_realSizes = [];
    /// <summary>What of it was found held again while compressing, which no estimate knows of.</summary>
    private static readonly Dictionary<string, long> s_foundSizes = [];
    /// <summary>What's said before a job makes a game one with its update, and what a line says when an update needs the original game, as
    /// the Switch says them (app_test's originalNeeded) in the PC's words.</summary>
    private const string OriginalNote = "A later update may need the original game: keep its file.";
    private const string OriginalNextStep = "Needs the original game: add its file.";

    private static void Report(string name, bool ok, string detail = "")
    {
        if (ok)
        {
            s_passes++;
            Console.WriteLine($"PASS  {name}");
        }
        else
        {
            s_failures++;
            Console.WriteLine($"FAIL  {name}  {detail}");
        }
    }

    private static int Main(string[] args)
    {
        if (args.Length == 1 && args[0] == "versions")
            return CheckVersions();
        if (args.Length == 1 && args[0] == "plain")
            return CheckPlainReasons();
        if (args.Length == 3 && args[0] == "names")
            return CheckNames(Path.GetFullPath(args[1]), Path.GetFullPath(args[2]));
        if (args.Length == 3 && args[0] == "answers")
            return CheckAnswers(Path.GetFullPath(args[1]), Path.GetFullPath(args[2]));
        if (args.Length < 5)
        {
            Console.WriteLine("session_check <prod.keys> <work folder> <seed> <steps> <game files or folders>...");
            return 2;
        }
        string keys = Path.GetFullPath(args[0]);
        s_work = Path.GetFullPath(args[1]);
        int seed = int.Parse(args[2]);
        int steps = int.Parse(args[3]);
        s_inputs = args[4..].Select(Path.GetFullPath).ToArray();
        if (Directory.Exists(s_work))
            Directory.Delete(s_work, true);
        Directory.CreateDirectory(s_work);
        string settings = Path.Combine(s_work, "settings.txt");
        Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", settings);
        // Nowhere to send reports, so the checker never reaches the real report service.
        Environment.SetEnvironmentVariable("HACBREWPACKLZ_REPORT_SITE", "none");

        var random = new Random(seed);
        string[] minimums = ["Off", "5%", "10%"];
        var lines = new List<string> { "welcomed=1", $"--keyset={keys}", "--noautoupdate=1", $"--nspdir={Path.Combine(s_work, "out")}", $"--outdir={Path.Combine(s_work, "extracted")}",
            $"--minsaving={minimums[random.Next(3)]}" };
        if (random.Next(2) == 0)
            lines.Add("--nocompress=1");
        if (random.Next(2) == 0)
            lines.Add("--showcompressed=1");
        // A thorough analysis, as it is to begin with, reads every game in full after its first look, or quick, only the first look.
        if (random.Next(2) == 0)
            lines.Add("--measure=0");
        File.WriteAllLines(settings, lines);
        s_keyset = Keyset.Load(keys);
        CheckDlcInGameFile(keys, settings);
        CheckCompressedAgain(keys, settings);
        CheckOriginalNeeded(keys);
        CheckNameTicks(keys, settings);
        CheckRename(keys, settings);
        CheckTicksStayYours(keys, settings);

        var session = new Session();
        Ui.Sink = session;
        session.AddInputs(s_inputs);
        WaitUntilIdle(session);
        Console.WriteLine($"Seed {seed}, starting with {Describe(session)}");
        CheckFailingJob(session);
        CheckEveryEstimate(session);
        CheckUnusableAlone(session);
        int jobs = 0;
        // Each game as it was after the step before, while the list's ticks were the person's.
        Dictionary<string, TitleRow>? held = null;
        for (int i = 1; i <= steps; i++)
        {
            s_ticksTouched = false;
            s_touched.Clear();
            string did = Step(session, random, ref jobs);
            WaitUntilIdle(session);
            bool compressingNow = session.Settings.Get("--nocompress") != "1";
            foreach (var row in Everything(session).Where(r => r.IsDone(BatchMode.Convert)))
            {
                s_made.Add(row.Key);
                if (compressingNow)
                    s_compressed.Add(row.Key);
            }
            string step = $"step {i} ({did}; {Describe(session)})";
            Console.WriteLine(step);
            var running = session.Snapshot();
            if (running.ShowingJob)
            {
                CheckJob(running, step);
                // Half the time the next step is taken from what the job came to, as on the screen anything can be pressed there too.
                if (random.Next(2) == 0)
                {
                    session.BackToList();
                    CheckBack(session, running.Rows, step);
                    running = session.Snapshot();
                }
            }
            var all = Everything(session);
            if (held is not null && !s_ticksTouched)
                CheckHeld(held, all, step);
            held = session.Snapshot().TicksYours ? all.ToDictionary(r => r.Key) : null;
            if (!running.ShowingJob)
                Compare(running, all, Fresh(session, running), step);
            CheckViews(session, step);
            CheckAsked(session, step);
            CheckSizes(session, running, step);
            Ui.Sink = session;
        }
        session.Dispose();
        Console.WriteLine($"{s_passes} passed, {s_failures} failed");
        return s_failures > 0 ? 1 : 0;
    }

    /// <summary>A test version comes after the test versions before it and before its release, which comes after every one of them.</summary>
    /// <summary>What a failed game's line under its name says, in a few plain words worked out from the failure (Help.PlainReason), for failures
    /// as testers' logs and the tests have had them: the same as the Switch's (app_test's plainReasons), with the info button where it says.</summary>
    /// <summary>
    /// What the PC answers the Switch about a game folder it shares: a first look, and measured when the Switch asks for that, so the Switch
    /// doesn't read all of it across the network itself. A folder under 1 GB, as the Switch lists it, is measured exactly, with no margin.
    ///   session_check answers &lt;prod.keys&gt; &lt;game folder&gt;
    /// </summary>
    private static int CheckAnswers(string keys, string folder)
    {
        Ui.Sink = new QuietSink();
        var answers = new SendAnswers(inside => inside == "game" ? folder : null, () => Keyset.Load(keys));
        var options = new Options();
        string[] Ask(bool measure)
        {
            // As the Switch asks: level, block size, compressing, the game, and 1 to have it measured, then where the game is.
            string request = $"{options.Level}\t{options.BlockSize}\t1\t0{(measure ? "\t1" : "")}\ngame";
            var clock = System.Diagnostics.Stopwatch.StartNew();
            var answer = answers.Estimate(request);
            while (!answer.Ready && clock.Elapsed < TimeSpan.FromMinutes(5))
            {
                Thread.Sleep(100);
                answer = answers.Estimate(request);
            }
            return answer.Done ? System.Text.Encoding.UTF8.GetString(answer.Data).Split(' ') : [];
        }
        var first = Ask(false);
        Report("a game folder's first look is answered, and says it isn't measured", first.Length >= 7 && first[6] == "0", string.Join(' ', first));
        var measured = Ask(true);
        Report("asked for it measured, the PC measures it rather than leave it to the Switch", measured.Length >= 7 && measured[6] == "1", string.Join(' ', measured));
        Report("exactly, as it's under 1 GB: with no margin", measured.Length >= 7 && measured[2] == "0", string.Join(' ', measured));
        Console.WriteLine($"{s_passes} passed, {s_failures} failed");
        return s_failures > 0 ? 1 : 0;
    }

    private static int CheckPlainReasons()
    {
        (string failure, string said)[] seen =
        [
            ("f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0x12e0000. The file is damaged. Dump or download it again, " +
             "and check that an update is for this game's version.", "Damaged: dump or download it again."),
            ("8d5340a7ab803fef0a84f3cb8da468fb.nca section 1: hash check failed at offset 0x20c96c000. The file is damaged, or this update doesn't belong " +
             "to this base game. If the game was compressed with an earlier update in it before version 1.5, or its developer compressed it, the " +
             "original game is needed for this update.", "Damaged, or the update is for a different copy: check both."),
            // Which of the two it is, where an update laid over its game fails its hash check (NcaFile.WhyMismatch).
            ("f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0x18c000. The game's data there doesn't match its own hashes, " +
             "so the game is damaged. Dump or download the game again.", "The game is damaged: dump or download it again."),
            ("f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0x1344000. The update's own data there doesn't match its " +
             "hashes, so the update is damaged. Download the update again.", "The update is damaged: download it again."),
            // An update whose table leaves part of its section out.
            ("f110b369185b0cf03a501931939e5dd1.nca: offset 0x0 isn't covered by the update's table", "The update is damaged: download it again."),
            ("f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0xd4000. The game's data there is whole, but this update was " +
             "made for a different copy of the game. This one is v65536, not the original. Give the original game, or the earlier update's file too.",
             "The update is for a different copy of the game: use the original game."),
            ("f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0xd4000. The game's data there is whole, but this update was " +
             "made for a different copy of the game. This one is the original. Get the update made for this one.",
             "The update is for a different copy of the game: get the update for this one."),
            // A game smaller than the one the update was made for.
            ("f110b369185b0cf03a501931939e5dd1.nca section 1: this update reads the game's data up to 0x2eec30, past where it ends, so the update " +
             "was made for a different copy of the game. This one is v65536, not the original. Give the original game, or the earlier update's file too.",
             "The update is for a different copy of the game: use the original game."),
            ("'update.nsp' (v65536) can't be made part of the compressed game in 'Game.nsp': f110b369185b0cf03a501931939e5dd1.nca section 1: hash check " +
             "failed at offset 0x10000. The game's data there doesn't match its own hashes, so the game is damaged. Dump or download the game again.",
             "The game is damaged: dump or download it again."),
            ("Program: the update needs a part of the original game that the cut-down game doesn't have", OriginalNextStep),
            ("Program: the update needs a part of the original game that the compressed game doesn't have", OriginalNextStep),
            ("Program: the update needs a part of the original game that the repacked game doesn't have", OriginalNextStep),
            ("Program: the update needs a part of the original game that the compressed copy doesn't have", OriginalNextStep),
            ("Couldn't create 'sdmc:/config/hacBrewPackLZ/analysis.txt' (2001-0123)", "The SD card stopped answering. Open the app again."),
            ("Couldn't create 'sdmc:/switch/hacBrewPackLZ/journal/journal.new' (2001-0106)", "The SD card was busy. Try again."),
            ("'Game.nsp' isn't a readable NCA3. Your keys may not be your console's, or may be damaged: dump them again with Lockpick_RCM.", "Your keys can't open this game."),
            ("key_area_key_application_10 is not in the keyset. Update the Switch's system version, then dump your keys again with Lockpick_RCM.", "Your keys are too old for this game."),
            ("0100A00019C1A000 needs a title key, and its ticket isn't there", "This game's ticket is missing."),
            ("There is not enough space on the disk.", "There isn't enough free space."),
            ("There isn't enough room on 'D:\\Games': the new copy came to more than expected, and 64.00 MB has to stay free there. Nothing was changed",
             "There isn't enough free space."),
            ("Couldn't tell how much room is left on the SD card (2002-3005), so nothing more was written. Nothing was changed",
             "The console didn't say how much room is left. Try again."),
            ("There isn't enough free memory to decode this file: it needs 2.00 GB", "There isn't enough memory."),
            ("'Game.nsp' is cut short: a partition lies outside the file", "Damaged: dump or download it again."),
            ("Its DLC 0100ABCD12341001 in 'dlc.nsp': f110b369185b0cf03a501931939e5dd1.nca section 0: hash check failed at offset 0x10000. The file is damaged",
             "A DLC is damaged: get it again, or turn off Game and DLC in one file."),
            ("Its DLC 0100ABCD12341001 in 'dlc.nsp': 0100ABCD12341001 needs a title key, and its ticket isn't there", "This game's ticket is missing."),
            ("Its DLC 0100ABCD12341001 in 'dlc.nsp': Couldn't read 'sdmc:/games/dlc.nsp' (2002-2001)", "The SD card couldn't be reached. Check it's in properly."),
            ("Cannot create 'E:\\\\out\\\\settings.txt' because a file or directory with the same name already exists.", "Something went wrong. The info button says what."),
            ("Couldn't open 'sdmc:/games/Game.nsp' (2002-0001)", "A file it needed isn't there any more."),
            ("Couldn't delete 'sdmc:/games/Game.nsp' (2002-0007)", "A file it needed was in use. Try again."),
            ("Couldn't write to 'sdmc:/switch/hacBrewPackLZ/x.nsp': the card may be full (2002-0030)", "There isn't enough free space."),
            ("Couldn't mount the new copy (2002-1004)", "This game's ticket is missing."),
            ("Couldn't read 'sdmc:/games/Game.nsp' (2002-2001)", "The SD card couldn't be reached. Check it's in properly."),
            ("Couldn't read the game card's game (2002-2520)", "The game card couldn't be read. Check it's in properly."),
            ("Couldn't open a game's record (2002-3201)", "There isn't enough memory."),
            ("Couldn't write the new copy (2002-3501)", "The console's own storage couldn't be reached. Restart it."),
            ("Couldn't read 'sdmc:/games/Game.nsp' (2002-4687)", "The SD card's file system is damaged. Check it on a PC."),
            ("Couldn't read the installed game (2002-4517)", "Damaged: dump or download it again."),
            ("Couldn't rename 'sdmc:/games/a.nsp' (2002-0002)", "Another file has that name already. Try again."),
            // What renaming a file on the PC can meet (Session.Rename), after its own words, with the system's message after them.
            ("'Copy.nsp' couldn't be renamed to 'Game [v0][LZ4].nsp', as another program has it open: The process cannot access the file because it is being used by another process.",
             "It's open in another program. Close it, then try again."),
            ("'Copy.nsp' couldn't be renamed to 'Game [v0][LZ4].nsp', as changing it isn't allowed: Access to the path is denied.",
             "Changing it isn't allowed. Check it isn't read-only."),
            ("'Copy.nsp' couldn't be renamed to 'Game [v0][LZ4].nsp', as another file has that name: Cannot create a file when that file already exists.",
             "Another file has that name already. Try again."),
            ("'Copy.nsp' couldn't be renamed to 'Game [v0][LZ4].nsp', as its new name is too long: The specified file name or path is too long.",
             "The new name is too long there. Turn a part off under File names."),
            ("'Copy.nsp' couldn't be renamed to 'Game [v0][LZ4].nsp', as it isn't there any more: Could not find file 'Copy.nsp'.",
             "A file it needed isn't there any more."),
            ("'Copy.nsp' couldn't be renamed to 'Game [v0][LZ4].nsp': The network name cannot be found.", "It couldn't be renamed. The info button says what."),
            ("This console can't start compressed games yet, so nothing was changed. It needs sigpatches, and system version 12.0.0 or newer. The firmware reads /random.bin differently from what was written, so the original stays", "This console can't start compressed games yet."),
            ("This console can't start compressed games yet, so nothing was changed. It needs sigpatches, and system version 12.0.0 or newer. Couldn't mount the test copy (2002-4604)", "This console can't start compressed games yet."),
            ("This console's firmware won't read compressed games, so nothing was changed. It needs firmware 12.0.0 or newer and sigpatches. Couldn't mount the test copy (2002-4604)", "This console can't start compressed games yet."),
        ];
        foreach (var (failure, said) in seen)
        {
            string got = Help.PlainReason(failure, "The info button says what.");
            Report($"\"{failure[..Math.Min(50, failure.Length)]}...\" says \"{said}\"", got == said, $"says \"{got}\"");
        }
        // A DLC that stops its game's file makes the game one that can't be used only when what stopped it says so: damage, the keys or its
        // ticket. A disk that stops giving it may go another way next time. As cantBeUsed on the Switch (app_test's plain words).
        (string failure, bool cant)[] dlcFailures =
        [
            ("Its DLC 0100ABCD12341001 in 'dlc.nsp': Program section 0: hash check failed at offset 0x10000. The file is damaged", true),
            ("Its DLC 0100ABCD12341001 in 'dlc.nsp': 0100ABCD12341001 needs a title key, and its ticket isn't there", true),
            ("Its DLC 0100ABCD12341001 in 'dlc.nsp': The specified network name is no longer available.", false),
            ("Its DLC 0100ABCD12341001 in 'dlc.nsp': The process cannot access the file because another process has locked a portion of the file.", false),
        ];
        foreach (var (failure, cant) in dlcFailures)
            Report($"a DLC that stopped its game's file with \"{failure[(failure.IndexOf("': ", StringComparison.Ordinal) + 3)..]}\" {(cant ? "can't be used" : "may go another way")}",
                Help.CantBeUsed(failure) == cant);
        // A game whose update needs the original game can't be done as it is, so it loses its tick, whatever its line says.
        foreach (var (failure, said) in seen.Where(s => s.said == OriginalNextStep))
            Report($"\"{failure[..Math.Min(50, failure.Length)]}...\" can't be used as it is", Help.CantBeUsed(failure));
        CheckSendingWhileShown();
        CheckCopyMarks();
        CheckFileNames();
        Console.WriteLine($"{s_passes} passed, {s_failures} failed");
        return s_failures > 0 ? 1 : 0;
    }

    /// <summary>A game's file name has the parts that are ticked, the same on the Switch (app_test's NAMES), and the options show what the
    /// ticks make of a name.</summary>
    private static void CheckFileNames()
    {
        var all = new NameParts(true, true, true, true);
        string Name(NameParts parts, int dlc = 3, bool compressed = true) => FileNames.ForGame("Horizon Chase Turbo", 0x01009EA00B714000, 1572864, dlc, compressed, parts);
        (string said, string got, string wanted)[] cases =
        [
            ("with every part", Name(all), "Horizon Chase Turbo [01009EA00B714000][v1572864][3DLC][LZ4].nsp"),
            ("without the title ID", Name(all with { TitleId = false }), "Horizon Chase Turbo [v1572864][3DLC][LZ4].nsp"),
            ("without the version", Name(all with { Version = false }), "Horizon Chase Turbo [01009EA00B714000][3DLC][LZ4].nsp"),
            ("without how many DLC", Name(all with { DlcCount = false }), "Horizon Chase Turbo [01009EA00B714000][v1572864][LZ4].nsp"),
            ("without [LZ4]", Name(all with { Lz4 = false }), "Horizon Chase Turbo [01009EA00B714000][v1572864][3DLC].nsp"),
            ("with none of them", Name(new NameParts(false, false, false, false)), "Horizon Chase Turbo.nsp"),
            ("with no DLC", Name(all, dlc: 0), "Horizon Chase Turbo [01009EA00B714000][v1572864][LZ4].nsp"),
            ("not compressed", Name(all, compressed: false), "Horizon Chase Turbo [01009EA00B714000][v1572864][3DLC].nsp"),
            ("with only how many DLC, and no DLC", Name(new NameParts(false, false, true, false), dlc: 0), "Horizon Chase Turbo.nsp"),
            // Windows takes a name like Con.nsp for a device, and ".nsp" is no name at all, so those get the title ID.
            ("for a game called Con, with none of them", FileNames.ForGame("Con", 0x01009EA00B714000, 0, 3, true, new NameParts(false, false, false, false)), "Con [01009EA00B714000].nsp"),
            ("for a game called lpt9, with only parts that don't apply", FileNames.ForGame("lpt9", 0x01009EA00B714000, 0, 0, false, new NameParts(false, false, true, true)), "lpt9 [01009EA00B714000].nsp"),
            ("for a game called Console, with none of them", FileNames.ForGame("Console", 0x01009EA00B714000, 0, 3, true, new NameParts(false, false, false, false)), "Console.nsp"),
            ("for a game whose name is nothing once cleaned, with none of them", FileNames.ForGame(" ... ", 0x01009EA00B714000, 0, 3, true, new NameParts(false, false, false, false)), "[01009EA00B714000].nsp"),
        ];
        foreach (var (said, got, wanted) in cases)
            Report($"a file name {said}: {wanted}", got == wanted, got);

        // The version as the game shows it, Readable, in place of its number, cleaned the same as on the Switch (app_test's NAMES has the same
        // cases), and the number when nothing's left of it.
        var readable = all with { Readable = true };
        string Shown(string version, NameParts parts) => FileNames.ForGame("DAVE THE DIVER", 0x010097F018538000, 3080192, 6, true, parts, version);
        (string said, string got, string wanted)[] shownCases =
        [
            ("with the version as the game shows it", Shown("1.0.6.1267", readable), "DAVE THE DIVER [010097F018538000][v1.0.6.1267][6DLC][LZ4].nsp"),
            ("as the number, with the version as a number", Shown("1.0.6.1267", all), "DAVE THE DIVER [010097F018538000][v3080192][6DLC][LZ4].nsp"),
            ("with no version, Readable and the version off", Shown("1.0.6.1267", readable with { Version = false }), "DAVE THE DIVER [010097F018538000][6DLC][LZ4].nsp"),
            ("Readable, with no version shown", Shown("", readable), "DAVE THE DIVER [010097F018538000][v3080192][6DLC][LZ4].nsp"),
            ("Readable, with only dots and spaces shown", Shown(" .. ", readable), "DAVE THE DIVER [010097F018538000][v3080192][6DLC][LZ4].nsp"),
            ("Readable, with a v of its own and dots and spaces at its ends", Shown(" v1.2. ", readable), "DAVE THE DIVER [010097F018538000][v1.2][6DLC][LZ4].nsp"),
            ("Readable, with what a file name can't hold", Shown("1/2:3?*", readable), "DAVE THE DIVER [010097F018538000][v123][6DLC][LZ4].nsp"),
            ("Readable, with brackets and a note", Shown("[1.0] (A)", readable), "DAVE THE DIVER [010097F018538000][v1.0 (A)][6DLC][LZ4].nsp"),
            ("Readable, with a word first", Shown("Ver 2", readable), "DAVE THE DIVER [010097F018538000][vVer 2][6DLC][LZ4].nsp"),
            ("Readable, with a letter that isn't plain", Shown("é1.0", readable), "DAVE THE DIVER [010097F018538000][v1.0][6DLC][LZ4].nsp"),
        ];
        foreach (var (said, got, wanted) in shownCases)
            Report($"a file name {said}: {wanted}", got == wanted, got);
        bool refused = false;
        try { Options.Parse(["--versioninname", "Latest"]); }
        catch (ToolException) { refused = true; }
        Report("the command line chooses the version, in any case, --noversioninname is Off, and anything else is turned down",
            Options.Parse(["--versioninname", "readable"]).Name == readable && Options.Parse(["--versioninname", "Number"]).Name == all
            && Options.Parse(["--versioninname", "OFF"]).Name == all with { Version = false } && Options.Parse(["--noversioninname"]).Name == all with { Version = false }
            && refused, $"{Options.Parse(["--versioninname", "readable"]).Name}");
        Report("the command line ticks a part off", Options.Parse(["--nodlccountinname", "--nolz4inname"]).Name == all with { DlcCount = false, Lz4 = false }
            && Options.Parse([]).Name == all, $"{Options.Parse(["--nodlccountinname", "--nolz4inname"]).Name}");

        var settings = new Settings();
        var lz4 = OptionCatalog.AllOptions.First(o => o.Flag == "--nolz4inname");
        string before = settings.HelpOf(lz4);
        settings.Set("--nolz4inname", "1");
        string after = settings.HelpOf(lz4);
        Report("the options say what a name is like, as it's ticked",
            before == "Whether new and renamed files' names have it.\nLike: DAVE THE DIVER [010097F018538000][v3080192][6DLC][LZ4].nsp"
            && after.EndsWith("\nLike: DAVE THE DIVER [010097F018538000][v3080192][6DLC].nsp", StringComparison.Ordinal)
            && settings.HelpOf(OptionCatalog.AllOptions.First(o => o.Flag == "--verify")) == OptionCatalog.AllOptions.First(o => o.Flag == "--verify").Help,
            $"{before} / {after}");
        Report("and the screens put them under File names", OptionCatalog.GeneralGroups.Any(g => g.Title == "File names"
            && g.Options.Select(o => o.Label).SequenceEqual(["Title ID", "Version", "How many DLC", "[LZ4]"])));

        // Version is a choice of Readable, Number and Off, as on the Switch, starting on Number, and its help says which is which.
        var version = OptionCatalog.AllOptions.First(o => o.Flag == "--versioninname");
        var choosing = new Settings();
        string asNumber = choosing.HelpOf(version);
        choosing.Set("--versioninname", "Readable");
        string asReadable = choosing.HelpOf(version);
        Report("Version is a choice of Readable, Number and Off, starting on Number, and its example follows it",
            version.Kind == OptionKind.Choice && version.Choices.SequenceEqual(["Readable", "Number", "Off"]) && version.Default == "Number"
            && asNumber == "Readable is the version the game shows. Number is the one the console counts, for tools that read it from names.\nLike: DAVE THE DIVER [010097F018538000][v3080192][6DLC][LZ4].nsp"
            && asReadable.EndsWith("\nLike: DAVE THE DIVER [010097F018538000][v1.0.6.1267][6DLC][LZ4].nsp", StringComparison.Ordinal),
            $"{asNumber} / {asReadable}");

        // A settings file from before, with the version turned off, still has it off.
        string? kept = Environment.GetEnvironmentVariable("HACBREWPACKLZ_SETTINGS");
        string old = Path.Combine(Path.GetTempPath(), $"hbplz-old-settings-{Environment.ProcessId}.txt");
        File.WriteAllText(old, "--noversioninname=1\n--nolz4inname=1\n");
        Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", old);
        try
        {
            var loaded = Settings.Load();
            Report("a settings file from before, with the version off, reads as Off", loaded.Get("--versioninname") == "Off" && loaded.Get("--nolz4inname") == "1",
                $"{loaded.Get("--versioninname")}");
        }
        finally
        {
            Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", kept);
            File.Delete(old);
        }
    }

    private static void CheckCopyMarks()
    {
        var opts = new Options();
        byte[] Ascii(string t) => System.Text.Encoding.ASCII.GetBytes(t);
        string text = System.Text.Encoding.ASCII.GetString(new CopyMark("1.5.2", 1000, 0x0100ABCD12340000, 9, 65536).ToBytes());
        Report("a mark keeps its first three lines as 1.5.1 wrote them",
            text.StartsWith("hacBrewPackLZ copy 1\nmade by 1.5.2\noriginal 1000\n", StringComparison.Ordinal) && text.EndsWith("for 0100ABCD12340000 level 9 block 65536\n", StringComparison.Ordinal), text);
        var read = CopyMark.Parse(Ascii(text));
        Report("a mark reads back with its game, level and block size", read is { TitleId: 0x0100ABCD12340000, Level: 9, BlockSize: 65536, OriginalBytes: 1000 }, $"{read}");
        var old = CopyMark.Parse(Ascii("hacBrewPackLZ copy 1\nmade by 1.5.1\noriginal 1000\n"));
        Report("a 1.5.1 mark reads, its game unknown", old is { TitleId: 0, OriginalBytes: 1000 }, $"{old}");
        var broken = CopyMark.Parse(Ascii("hacBrewPackLZ copy 1\nmade by 1.5.2\noriginal 1000\nfor nonsense level x block\n"));
        Report("a fourth line that doesn't parse leaves its game unknown", broken is { TitleId: 0, OriginalBytes: 1000 }, $"{broken}");
        Report("saves nothing at its own level or lower",
            new CopyMark("1.5.2", 1, 1, 9, 65536).SavesNothingAt(opts) && new CopyMark("1.5.2", 1, 1, 11, 65536).SavesNothingAt(opts)
            && !new CopyMark("1.5.2", 1, 1, 8, 65536).SavesNothingAt(opts) && !new CopyMark("1.5.2", 1, 1, 9, 131072).SavesNothingAt(opts)
            && !new CopyMark("1.5.2", 1, 0, 9, 65536).SavesNothingAt(opts) && !new CopyMark("1.4.3", 1, 1, 9, 65536).SavesNothingAt(opts));
    }

    /// <summary>Holds each line said until it's let go, as the list does while the window has it and is reading how sending is going.</summary>
    private sealed class HoldingSink(ManualResetEventSlim saying, ManualResetEventSlim letGo) : IUiSink
    {
        public TimeSpan ProgressInterval => TimeSpan.FromSeconds(1);
        public void Message(UiLevel level, string text)
        {
            saying.Set();
            letGo.Wait(10000);
        }
        public void Progress(ProgressSnapshot snapshot) { }
        public void ProgressDone(string label, TimeSpan elapsed) { }
    }

    /// <summary>
    /// A line about sending is said with nothing of the watch held. The list takes its own lock to keep a line, and the window holds that lock
    /// while it reads the watch, so a line said from inside the watch's lock left the two waiting on each other for good. Sending a game with
    /// its update, the Windows app froze that way and the Switch heard nothing more from it.
    /// </summary>
    private static void CheckSendingWhileShown()
    {
        var watch = new SendWatch();
        using var saying = new ManualResetEventSlim();
        using var letGo = new ManualResetEventSlim();
        var before = Ui.Sink;
        Ui.Sink = new HoldingSink(saying, letGo);
        try
        {
            var reading = Task.Run(() => watch.Read("game.nsp", 1 << 20, 1 << 30));
            bool said = saying.Wait(5000);
            var shown = Task.Run(() => watch.Snapshot());
            bool answered = shown.Wait(3000);
            letGo.Set();
            bool finished = reading.Wait(5000) && shown.Wait(5000);
            Report("sending: the window reads how it's going while a line about it is being said", said && answered && finished,
                $"said {said}, answered {answered}, finished {finished}");
        }
        finally
        {
            letGo.Set();
            Ui.Sink = before;
        }
    }

    /// <summary>
    /// A file saved where one of that name is never goes over it: it takes " (2)", " (3)" and on, a game folder built beside the game it was
    /// extracted from included. What a copy was saved as, numbered or not, is still known as this tool's.
    /// </summary>
    private static int CheckNames(string gameFolder, string work)
    {
        if (Directory.Exists(work))
            Directory.Delete(work, true);
        Directory.CreateDirectory(work);
        string first = Path.Combine(work, "Game [0100ABCD12340000][v0][LZ4].nsp");
        Report("a name nothing has is used as it is", LocalNames.FreePath(first) == first);
        File.WriteAllText(first, "somebody else's");
        string second = Path.Combine(work, "Game [0100ABCD12340000][v0][LZ4] (2).nsp");
        Report("one that's taken gets (2)", LocalNames.FreePath(first) == second, LocalNames.FreePath(first));
        File.WriteAllText(second, "and another");
        Report("and then (3)", LocalNames.FreePath(first) == Path.Combine(work, "Game [0100ABCD12340000][v0][LZ4] (3).nsp"), LocalNames.FreePath(first));
        Directory.CreateDirectory(Path.Combine(work, "Folder.nsp"));
        Report("a folder of that name counts as taken", LocalNames.FreePath(Path.Combine(work, "Folder.nsp")) == Path.Combine(work, "Folder (2).nsp"));

        // A game folder built where the game it came from is, named the way this names what it makes.
        var folder = GameFolder.Open(gameFolder);
        var options = Options.Parse([]);
        string usual = folder.BuildOptions(options).OutputPath!;
        Report("a game folder's NSP goes beside it", Path.GetDirectoryName(usual) == Path.GetDirectoryName(Path.GetFullPath(gameFolder)), usual);
        bool made = !File.Exists(usual);
        if (made)
            File.WriteAllText(usual, "the game it came from");
        string beside = folder.BuildOptions(Options.Parse([])).OutputPath!;
        Report("and beside the game it came from, under that very name, it takes (2)", beside == Path.Combine(Path.GetDirectoryName(usual)!,
            Path.GetFileNameWithoutExtension(usual) + " (2).nsp"), beside);
        if (made)
        {
            Report("which is left as it was", File.ReadAllText(usual) == "the game it came from");
            File.Delete(usual);
        }
        Directory.Delete(work, true);
        Console.WriteLine($"{s_passes} passed, {s_failures} failed");
        return s_failures > 0 ? 1 : 0;
    }

    private static int CheckVersions()
    {
        (string candidate, string current, bool newer)[] cases =
        [
            ("1.5.0", "1.5.0-test.1", true), ("1.5.0-test.2", "1.5.0-test.1", true), ("1.5.0-test.1", "1.5.0-test.2", false),
            ("1.5.0-test.1", "1.5.0", false), ("1.5.0-test.1", "1.4.3", true), ("1.4.3", "1.5.0-test.1", false), ("1.5.1", "1.5.0", true),
            ("1.5.0", "1.5.0", false), ("1.5.0-test.10", "1.5.0-test.9", true), ("1.5.0-test.x", "1.4.3", false), ("1.5.1-test.1", "1.5.0", true),
        ];
        foreach (var (candidate, current, newer) in cases)
            Report($"{candidate} {(newer ? "comes after" : "doesn't come after")} {current}", Updater.IsNewer(candidate, current) == newer);
        Report("1.5.0-test.3 is a test version, and 1.5.0 isn't", Updater.IsTestVersion("1.5.0-test.3") && !Updater.IsTestVersion("1.5.0"));
        Console.WriteLine($"{s_passes} passed, {s_failures} failed");
        return s_failures > 0 ? 1 : 0;
    }

    private static string Describe(Session session) =>
        $"compression {(session.Settings.Get("--nocompress") == "1" ? "off" : "on")}, minimum {(session.Settings.Get("--minsaving") is { Length: > 0 } m ? m : "default")}, " +
        $"starting on {(session.Settings.Get("--showcompressed") == "1" ? "everything" : "what's to do")}, showing {session.Snapshot().View}";

    private static void WaitUntilIdle(Session session)
    {
        int quiet = 0;
        var started = DateTime.UtcNow;
        while (quiet < 5 && DateTime.UtcNow - started < TimeSpan.FromMinutes(10))
        {
            Thread.Sleep(20);
            quiet = session.Snapshot().Activity == SessionActivity.Idle ? quiet + 1 : 0;
        }
    }

    private static void Set(Session session, string flag, string value)
    {
        session.Settings.Set(flag, value);
        session.Settings.Save();
        session.OptionChanged(flag);
    }

    private static string Step(Session session, Random random, ref int jobs)
    {
        var rows = session.Snapshot().Rows;
        switch (random.Next(14))
        {
            case 13:
            {
                // A part of a file name ticked off or on, or the version chosen another way, then a copy this run made renamed to match: never
                // a file it was given.
                string[] parts = ["--noidinname", "--versioninname", "--nodlccountinname", "--nolz4inname"];
                string flag = parts[random.Next(parts.Length)];
                if (flag == "--versioninname")
                {
                    string now = session.Settings.Get(flag) is { Length: > 0 } chosen ? chosen : "Number";
                    var others = FileNames.VersionChoices.Where(c => c != now).ToArray();
                    Set(session, flag, others[random.Next(others.Length)]);
                }
                else
                {
                    Set(session, flag, session.Settings.Get(flag) == "1" ? "" : "1");
                }
                // Read again, as the next time it opens, so a game compressed this run is its copy rather than its original.
                session.ReloadKeys();
                WaitUntilIdle(session);
                string made = Path.GetFullPath(Path.Combine(s_work, "out")) + Path.DirectorySeparatorChar;
                var ours = session.Snapshot().Rows.Where(r => session.RenamePlan(r.Key) is [var one] && Path.GetFullPath(one.From).StartsWith(made, StringComparison.OrdinalIgnoreCase)).ToList();
                if (ours.Count == 0)
                    return $"{flag} changed, no copy to rename";
                var renaming = ours[random.Next(ours.Count)];
                var (from, to) = session.RenamePlan(renaming.Key)[0];
                bool renamed = session.Rename(renaming.Key);
                WaitUntilIdle(session);
                // Another copy of the same game, such as one repacked from it, can be what the row goes by now, and be offered in turn.
                var after = session.RenamePlan(renaming.Key);
                Report($"renaming {renaming.Name}'s copy gives it the name File names gives it, and it isn't offered again",
                    renamed && File.Exists(to) && !File.Exists(from) && !after.Any(p => LocalNames.PathComparer.Equals(Path.GetFullPath(p.From), Path.GetFullPath(to))),
                    $"renamed {renamed}, {Path.GetFileName(from)} to {Path.GetFileName(to)}, {(File.Exists(to) ? "there" : "not there")}; then {string.Join("; ", after)}");
                return $"{flag} changed, renamed {renaming.Name}'s copy";
            }
            case 10:
                session.BackToList();
                return "back to the list";
            case 11:
                if (jobs >= 6)
                    return "nothing run, enough has been";
                jobs++;
                // Checking reads the ticked games back, and changes nothing about them once the list is gone back to.
                if (random.Next(2) == 0)
                    return session.Check() ? "checked what's ticked for damage" : "nothing to check";
                return session.Extract() ? "extracted what's ticked" : "nothing to extract";
            case 12:
            {
                if (jobs >= 6)
                    return "nothing run, enough has been";
                jobs++;
                // An NSP folder that can't be made, as it would be inside a file, so each game it would write fails, saying why. It's put back
                // once that's done, as nothing else need know.
                string good = session.Settings.Get("--nspdir");
                session.Settings.Set("--nspdir", Path.Combine(s_work, "settings.txt", "out"));
                session.Settings.Save();
                bool started = session.Compress();
                WaitUntilIdle(session);
                session.Settings.Set("--nspdir", good);
                session.Settings.Save();
                int failed = session.Snapshot().Job?.Failed ?? 0;
                return started ? $"compressed what's ticked, where it can't be written, {failed} couldn't be done" : "nothing to compress";
            }
            case 0:
            case 1:
                Set(session, "--nocompress", session.Settings.Get("--nocompress") == "1" ? "" : "1");
                return "compression changed";
            case 2:
            {
                string[] choices = ["Off", "5%", "10%", "20%"];
                string next = choices[random.Next(choices.Length)];
                Set(session, "--minsaving", next);
                return $"minimum saving {next}";
            }
            case 3:
                if (random.Next(2) == 0)
                {
                    Set(session, "--showcompressed", session.Settings.Get("--showcompressed") == "1" ? "" : "1");
                    return "the view the list starts on changed";
                }
                var view = (GamesShown)random.Next(3);
                session.SetView(view);
                return $"showing {view}";
            case 4:
                if (rows.Length == 0)
                    return "nothing to tick";
                var row = rows[random.Next(rows.Length)];
                s_touched.Add(row.Key);
                session.Toggle(row);
                return $"ticked or unticked {row.Name}";
            case 5:
                // Tick all or Untick all, on the games shown, or Worth it only, which hands ticking back to the app.
                switch (random.Next(3))
                {
                    case 0:
                        s_touched.UnionWith(rows.Select(r => r.Key));
                        session.SelectAll(true);
                        return "ticked all";
                    case 1:
                        s_touched.UnionWith(rows.Select(r => r.Key));
                        session.SelectAll(false);
                        return "unticked all";
                    default:
                        s_ticksTouched = true;
                        return session.TickWorthIt() ? "ticked only what's worth it" : "no Worth it only, as compression is off";
                }
            case 6:
            case 7:
                // Analyzing the ticked games again forgets what was known about them, and comes to what a first analysis does.
                if (random.Next(3) == 0)
                    return session.AnalyzeAgain() ? "analyzed the ticked games again" : "nothing ticked to analyze again";
                return session.Analyze() ? "analyzed" : "nothing to analyze";
            default:
            {
                if (jobs >= 6)
                    return "nothing run, enough has been";
                jobs++;
                if (session.TickedWithoutUpdate().Length > 0 && random.Next(2) == 0)
                {
                    s_ticksTouched = true;
                    session.UntickWithoutUpdate();
                }
                // What's ticked and still to do, and nothing else, as on the Switch: a game a first look can't vouch for waits for a thorough
                // analysis to tick it.
                var before = session.Snapshot();
                var ticked = before.ShowingJob ? null : before.Rows.Where(r => r.Selected && !r.IsDone(BatchMode.Convert)).Select(r => r.Key).ToHashSet();
                if (!session.Compress())
                    return "nothing to compress";
                if (ticked is not null && session.Snapshot().Rows.Select(r => r.Key).ToHashSet() is var job)
                    Report("compressing does what's ticked, and nothing else", job.SetEquals(ticked),
                        $"{job.Count} in the job, {ticked.Count} ticked, differing: {string.Join(", ", job.Except(ticked).Concat(ticked.Except(job)).Take(6))}");
                return "compressed what's ticked";
            }
        }
    }

    /// <summary>What would be asked about games with no update, were Compress pressed now, has to be right about them.</summary>
    private static void CheckAsked(Session session, string step)
    {
        foreach (string name in session.TickedWithoutUpdate())
        {
            foreach (var asked in session.Snapshot().Rows.Where(r => r.Name == name && r.Selected && r.Estimate is not null))
            {
                long change = Math.Abs(asked.Estimate!.OutputBytes - asked.InputBytes);
                Report($"{step}: '{name}' would be asked about as gaining nothing, and doesn't change size", change <= Math.Max(asked.InputBytes / 50, 1 << 20),
                    $"it's {asked.InputBytes} bytes and its row says {asked.Estimate.OutputBytes}");
            }
        }
    }

    /// <summary>A folder holding only a file that can't be used, in a session of its own: the list says what's wrong with it, rather than
    /// being empty as if nothing had been found, though such files found in folders are left out of To do.</summary>
    private static void CheckUnusableAlone(Session running)
    {
        string folder = Path.Combine(s_work, "unusable only");
        Directory.CreateDirectory(folder);
        // The start of a real game file, cut short, as a download that stopped part way leaves it.
        using (var whole = File.OpenRead(s_inputs[0]))
        {
            var start = new byte[Math.Min(700_000, whole.Length / 2)];
            whole.ReadExactly(start);
            File.WriteAllBytes(Path.Combine(folder, "Cut Short [0100ABCD00000000][v0].nsp"), start);
        }
        var lone = new Session();
        Ui.Sink = lone;
        lone.AddInputs([folder]);
        WaitUntilIdle(lone);
        // On To do, where such files found in folders are left out, and then back on the view that was saved.
        var before = lone.Snapshot().View;
        lone.SetView(GamesShown.ToDo);
        var shown = lone.Snapshot();
        lone.SetView(before);
        lone.Dispose();
        Ui.Sink = running;
        Ui.Token = CancellationToken.None;
        Report("a folder holding only a file that can't be used says so, rather than showing an empty list",
            shown.Rows.Length == 0 && shown.Issues.Length == 1, $"{shown.Rows.Length} rows, {shown.Issues.Length} issues, on {shown.View}");
    }

    /// <summary>Each NCA in these files whose first section doesn't start at 0x4000, by its type and where it starts, or "" when all of them do.
    /// Eden reads all of a block NSZ's first 0x4000 bytes of an NCA as its header.</summary>
    private static string FirstSectionsElsewhere(string[] files)
    {
        var elsewhere = new List<string>();
        int ncas = 0;
        foreach (string file in files)
        {
            using var archive = new GameArchive(file);
            foreach (var entry in archive.Entries.Where(e => e.Name.EndsWith(".nca", StringComparison.OrdinalIgnoreCase)))
            {
                var header = new byte[NcaWriter.HeaderRegionSize];
                archive.Open(entry).Read(0, header, 0, header.Length);
                NcaCrypto.XtsTransform(s_keyset!.HeaderKey, header, header.Length, encrypt: false);
                long first = Enumerable.Range(0, 4).Select(i => System.Buffers.Binary.BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(0x240 + i * 0x10)) * 0x200L)
                    .Where(start => start > 0).DefaultIfEmpty(-1).Min();
                ncas++;
                if (first != 0x4000)
                    elsewhere.Add($"{(NcaContentType)header[0x205]} at 0x{first:X}");
            }
        }
        return ncas == 0 ? "no NCAs" : string.Join(", ", elsewhere);
    }

    /// <summary>
    /// Game and DLC in one file: on, a game, its update and a DLC with nothing to compress come out as one file holding both titles. Off,
    /// they come out as two. A file made with it on and opened again from its folder is one row, compressed, under Done, with its DLC, and
    /// isn't compressed again. The DLC in it had nothing to compress, so its headers don't say this tool made it. DLC without their game come
    /// out as one file. A copy made without the DLC it's given with is to do, saying so, and doing it makes the game's file again with the DLC,
    /// which opened again is done. Runs in sessions and settings of its own, before anything else.
    /// </summary>
    private static void CheckDlcInGameFile(string keys, string settings)
    {
        string? inputs = Environment.GetEnvironmentVariable("HBP_TEST_DLC_INPUTS");
        if (string.IsNullOrEmpty(inputs))
        {
            Console.WriteLine("skipped: a game's DLC in its file, as HBP_TEST_DLC_INPUTS isn't set");
            return;
        }
        string[] files = new[] { "base.nsp", "update.nsp", "dlc_small.nsp" }.Select(f => Path.Combine(inputs, f)).ToArray();
        string folder = Path.Combine(s_work, "dlc");
        string own = Path.Combine(folder, "settings.txt");
        Directory.CreateDirectory(folder);
        Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", own);
        try
        {
            string[] Made(string name, string[] given, params string[] more)
            {
                string output = Path.Combine(folder, name);
                File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=Off", $"--nspdir={output}", .. more]);
                var session = new Session();
                Ui.Sink = session;
                session.AddInputs(given);
                WaitUntilIdle(session);
                session.Compress();
                WaitUntilIdle(session);
                session.Dispose();
                Ui.Token = CancellationToken.None;
                return Directory.Exists(output) ? Directory.GetFiles(output) : [];
            }
            // What the one file made holds.
            string Holds(string[] made)
            {
                if (made.Length != 1)
                    return $"{made.Length} files";
                using var set = TitleSet.Load(made, s_keyset!);
                return string.Join(", ", set.Jobs.Select(j => j.IsBaseGame ? "the game" : "a DLC").Order());
            }
            var together = Made("together", files);
            Report("Game and DLC in one file on: a game, its update and a DLC with nothing to compress come out as one file holding both titles",
                Holds(together) == "a DLC, the game", Holds(together));
            var apart = Made("apart", files, "--separatedlc=1");
            Report("and off, as two files", apart.Length == 2, string.Join(", ", apart.Select(Path.GetFileName)));

            // A DLC this tool compressed before is a file of its own already. With the setting off it's left as it is, as on the command line,
            // and with it on it goes into the game's file.
            string older = Path.Combine(folder, "older");
            Ui.Sink = new QuietSink();
            using (var set = TitleSet.Load([Path.Combine(inputs, "dlc.nsp")], s_keyset!))
                new TitleConverter(Options.Parse(["--nspdir", older]), s_keyset!).Run(set.Jobs[0], set);
            string[] withOlder = [files[0], files[1], .. Directory.GetFiles(older)];
            var olderApart = Made("older apart", withOlder, "--separatedlc=1");
            Report("off, a DLC this tool compressed before is left as it is, and only the game's file is made",
                Holds(olderApart) == "the game", $"{Holds(olderApart)}: {string.Join(", ", olderApart.Select(Path.GetFileName))}");
            var olderTogether = Made("older together", withOlder);
            Report("and on, it goes into the game's file", Holds(olderTogether) == "a DLC, the game", Holds(olderTogether));

            // Made with the setting on by TitleConverter itself, so this checks the file whatever the list did.
            string copy = Path.Combine(folder, "copy");
            Ui.Sink = new QuietSink();
            using (var set = TitleSet.Load(files, s_keyset!))
            {
                var game = set.Jobs.First(j => j.IsBaseGame);
                new TitleConverter(Options.Parse(["--nspdir", copy]), s_keyset!).Run(game, set, set.Jobs.Where(j => !j.IsBaseGame).ToList());
            }
            string elsewhere = FirstSectionsElsewhere(Directory.GetFiles(copy));
            Report("every NCA in that file starts its first section at 0x4000, as Nintendo's do", elsewhere == "", elsewhere);
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1"]);
            var again = new Session();
            Ui.Sink = again;
            // Opened by its folder: a file added by itself counts as asked for and ready to send, so it would be to do.
            again.AddInputs([copy]);
            WaitUntilIdle(again);
            again.SetView(GamesShown.Done);
            var shown = again.Snapshot();
            again.SetView(GamesShown.Everything);
            bool offered = again.Compress();
            WaitUntilIdle(again);
            again.Dispose();
            Ui.Token = CancellationToken.None;
            var row = shown.Rows.FirstOrDefault();
            Report("that file opened again is one row, compressed, under Done, with its DLC, and isn't compressed again",
                shown.EverythingCount == 1 && shown.DoneCount == 1 && shown.ToDoCount == 0 && row is { IsCompressed: true } && row.Detail.Contains("1 DLC") && !offered,
                $"{shown.EverythingCount} rows, {shown.DoneCount} under Done, {shown.ToDoCount} to do, "
                + $"{(row is null ? "none shown there" : $"\"{row.Detail}\", {(row.IsCompressed ? "" : "not ")}compressed")}, {(offered ? "" : "not ")}compressed again");

            // DLC without their game go together into one file.
            var alone = Made("alone", [Path.Combine(inputs, "dlc.nsp"), files[2]]);
            Report("DLC without their game come out as one file holding both", Holds(alone) == "a DLC, a DLC", Holds(alone));

            // A copy of the game and its update made without DLC, given with a DLC and not the original: it's to do, saying its DLC isn't in its
            // file, and doing it makes the game's file again with the DLC, which opened again is done.
            string bare = Path.Combine(folder, "bare");
            Ui.Sink = new QuietSink();
            using (var set = TitleSet.Load(files[..2], s_keyset!))
                new TitleConverter(Options.Parse(["--nspdir", bare]), s_keyset!).Run(set.Jobs[0], set);
            File.Copy(files[2], Path.Combine(bare, Path.GetFileName(files[2])));
            string remade = Path.Combine(folder, "remade");
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=Off", $"--nspdir={remade}"]);
            var given = new Session();
            Ui.Sink = given;
            // By its folder, as files added by themselves count as asked for, which would put them under To do whatever they are.
            given.AddInputs([bare]);
            WaitUntilIdle(given);
            given.SetView(GamesShown.ToDo);
            var toDo = given.Snapshot().Rows.FirstOrDefault();
            given.SetView(GamesShown.Everything);
            given.Compress();
            WaitUntilIdle(given);
            given.Dispose();
            Ui.Token = CancellationToken.None;
            var once = Directory.Exists(remade) ? Directory.GetFiles(remade) : [];
            Report("a copy given with a DLC not in its file is to do, saying so", toDo is { IsCompressed: false } && toDo.Detail.Contains("1 DLC not in its file"),
                toDo is null ? "nothing to do" : $"\"{toDo.Detail}\"");
            Report("and doing it makes one file holding the game and the DLC", Holds(once) == "a DLC, the game", Holds(once));
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1"]);
            var reopened = new Session();
            Ui.Sink = reopened;
            reopened.AddInputs([remade]);
            WaitUntilIdle(reopened);
            reopened.SetView(GamesShown.Done);
            var done = reopened.Snapshot();
            reopened.Dispose();
            Ui.Token = CancellationToken.None;
            Report("which opened again is under Done", done.DoneCount == 1 && done.ToDoCount == 0, $"{done.DoneCount} under Done, {done.ToDoCount} to do");

            // Analyzed, the copy saves nothing, and the usual rules decide whether it's ticked. Ticked by hand, its file is still made again.
            string byHand = Path.Combine(folder, "by hand");
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=5%", $"--nspdir={byHand}"]);
            var judged = new Session();
            Ui.Sink = judged;
            judged.AddInputs([bare]);
            WaitUntilIdle(judged);
            judged.Analyze();
            WaitUntilIdle(judged);
            var analyzed = Everything(judged).FirstOrDefault();
            judged.SetView(GamesShown.ToDo);
            bool toDoAfter = judged.Snapshot().Rows.Length == 1;
            judged.SetView(GamesShown.Everything);
            Console.WriteLine($"analyzed, the copy's row says \"{analyzed?.DetailWithEstimate}\", {(analyzed?.Selected == true ? "ticked" : "not ticked")}, under {(toDoAfter ? "To do" : "Done")}");
            Report("analyzed, the copy's row has a figure and isn't counted as compressed", analyzed is { IsCompressed: false, Estimate: not null },
                analyzed is null ? "no row" : $"\"{analyzed.DetailWithEstimate}\"");
            // Made again only to hold its DLC, it saves nothing, which its row says as the Switch's does.
            Report("and its row says there's nothing to gain", analyzed?.BelowMinimum == "nothing to gain: it's already as small as it gets",
                analyzed is null ? "no row" : $"\"{analyzed.BelowMinimum}\"");
            if (analyzed is { Selected: false })
                judged.Toggle(analyzed);
            judged.Compress();
            WaitUntilIdle(judged);
            judged.Dispose();
            Ui.Token = CancellationToken.None;
            var ticked = Directory.Exists(byHand) ? Directory.GetFiles(byHand) : [];
            Report("and ticked by hand, it makes one file holding the game and the DLC", Holds(ticked) == "a DLC, the game", Holds(ticked));

            // What the PC answers a Switch asking what compressing these files comes to, at level 9 with 64 KB blocks.
            ulong application;
            using (var set = TitleSet.Load([files[0]], s_keyset!))
                application = set.Jobs[0].ApplicationId;
            string[] Answered(string[] given)
            {
                var answers = new SendAnswers(inside => int.TryParse(inside, out int i) && i < given.Length ? given[i] : null, () => s_keyset!);
                string request = $"9\t65536\t1\t{application:X16}\n" + string.Join("\n", given.Select((_, i) => i.ToString()));
                var answer = answers.Estimate(request);
                for (var clock = System.Diagnostics.Stopwatch.StartNew(); !answer.Ready && clock.Elapsed < TimeSpan.FromMinutes(5); answer = answers.Estimate(request))
                    Thread.Sleep(100);
                return answer.Done ? System.Text.Encoding.UTF8.GetString(answer.Data).Split(' ') : [];
            }
            TitleRow? AnalyzedRow(string given, params string[] more)
            {
                File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=Off", $"--nspdir={Path.Combine(folder, "analyzed out")}", .. more]);
                var session = new Session();
                Ui.Sink = session;
                session.AddInputs([given]);
                WaitUntilIdle(session);
                session.Analyze();
                WaitUntilIdle(session);
                var row = Everything(session).FirstOrDefault();
                session.Dispose();
                Ui.Token = CancellationToken.None;
                return row;
            }
            DetailsLine? CompressedBefore(TitleRow? r) => r is null ? null
                : GameDetails.Sections(r, null, null, true).SelectMany(s => s.Lines).FirstOrDefault(l => l.Label == "Compressed before");
            string Told(TitleRow? r) => r is null ? "no row"
                : $"\"{r.DetailWithEstimate}\", {(r.IsCompressed ? "" : "not ")}compressed, {(r.Estimate is { WasCompressed: true } ? "" : "not ")}compressed before, game data {r.Estimate?.RomFsBytes}";

            // A game nobody compressed, with a DLC that has nothing to compress: nothing says it was compressed before, on its row, in Details or
            // to the Switch.
            string plainDir = Path.Combine(folder, "plain with a small DLC");
            Directory.CreateDirectory(plainDir);
            foreach (string each in new[] { files[0], files[2] })
                File.Copy(each, Path.Combine(plainDir, Path.GetFileName(each)));
            var plainRow = AnalyzedRow(plainDir);
            var plainAnswer = Answered(Directory.GetFiles(plainDir));
            Report("a game nobody compressed, with a DLC that has nothing to compress, isn't said to be compressed before, on its row, in Details or to the Switch",
                plainRow is { Estimate: { WasCompressed: false, ByMakers: false } } && !plainRow.DetailWithEstimate.Contains(TitleRow.SmallerAgain) && CompressedBefore(plainRow) is null
                && plainAnswer.Length >= 11 && plainAnswer[10] == "0",
                $"{Told(plainRow)}; Details {CompressedBefore(plainRow)}; answer {string.Join(' ', plainAnswer)}");

            // The current copy given with a DLC that has game data to compress, not in its file: its file is only made again to hold the DLC, so the
            // game is kept as it is, isn't read, and nothing says it's smaller if compressed again, as on the Switch. Only the DLC is analyzed.
            string keptDir = Path.Combine(folder, "kept for its DLC");
            Directory.CreateDirectory(keptDir);
            foreach (string each in Directory.GetFiles(bare).Where(f => Path.GetFileName(f) != Path.GetFileName(files[2])).Append(Path.Combine(inputs, "dlc.nsp")))
                File.Copy(each, Path.Combine(keptDir, Path.GetFileName(each)));
            long dlcData;
            using (var set = TitleSet.Load([Path.Combine(inputs, "dlc.nsp")], s_keyset!))
                dlcData = Analyzer.Estimate(set.Jobs[0], new Options()).RomFsBytes;
            var heldForDlc = AnalyzedRow(keptDir);
            var keptAnswer = Answered(Directory.GetFiles(keptDir));
            Report("a current copy made again only to hold its DLC keeps its game as it is, unread, and isn't said to be smaller if compressed again",
                heldForDlc is { IsCompressed: false, Estimate: { WasCompressed: false } } && heldForDlc.Estimate.RomFsBytes == dlcData && !heldForDlc.DetailWithEstimate.Contains(TitleRow.SmallerAgain)
                && keptAnswer.Length >= 11 && keptAnswer[10] == "0" && keptAnswer[3] == dlcData.ToString(),
                $"{Told(heldForDlc)}, the DLC's game data {dlcData}; answer {string.Join(' ', keptAnswer)}");

            // This tool's copy holding its game and a DLC that compressing made smaller: its row says how much smaller the two are together, as
            // Details and the Switch do. It used to count only the game, because only the game's copy mark says what it came to before.
            string bothDir = Path.Combine(folder, "copy with a DLC made smaller");
            Ui.Sink = new QuietSink();
            using (var set = TitleSet.Load([files[0], Path.Combine(inputs, "dlc.nsp")], s_keyset!))
            {
                var game = set.Jobs.First(j => j.IsBaseGame);
                new TitleConverter(Options.Parse(["--nspdir", bothDir]), s_keyset!).Run(game, set, set.Jobs.Where(j => !j.IsBaseGame).ToList());
            }
            long gameFreed, dlcFreed;
            using (var set = TitleSet.Load(Directory.GetFiles(bothDir), s_keyset!))
            {
                gameFreed = Analyzer.Freed(set.Jobs.First(j => j.IsBaseGame), new Options());
                dlcFreed = Analyzer.Freed(set.Jobs.First(j => !j.IsBaseGame), new Options());
            }
            var bothRow = AnalyzedRow(bothDir);
            Report("this tool's copy holding a DLC compressing made smaller says on its row how much smaller both are, as Details and the Switch do",
                gameFreed > 0 && dlcFreed > 0 && bothRow is { IsCompressed: true } && bothRow.Smaller == gameFreed + dlcFreed
                && bothRow.Detail.Contains($"compressed, {ProgressReporter.Format(gameFreed + dlcFreed)} smaller"),
                $"{Told(bothRow)}; row says {bothRow?.Smaller}, the game {gameFreed} and its DLC {dlcFreed}");

            // Turned off, Game and DLC in one file lets the copy be done, as its DLC would get a file of its own, and turned on again it's to do.
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", $"--nspdir={Path.Combine(folder, "flip")}"]);
            var flip = new Session();
            Ui.Sink = flip;
            flip.AddInputs([bare]);
            WaitUntilIdle(flip);
            var on = Everything(flip).FirstOrDefault();
            Set(flip, "--separatedlc", "1");
            WaitUntilIdle(flip);
            var off = Everything(flip).FirstOrDefault();
            Set(flip, "--separatedlc", "");
            WaitUntilIdle(flip);
            var back = Everything(flip).FirstOrDefault();
            flip.Dispose();
            Ui.Token = CancellationToken.None;
            string Said(TitleRow? r) => r is null ? "no row" : $"\"{r.Detail}\", {(r.IsCompressed ? "" : "not ")}compressed, {(r.Selected ? "" : "not ")}ticked";
            Report("turning Game and DLC in one file off makes the copy compressed, and on again it's to do with its DLC not in its file",
                on is { IsCompressed: false } && off is { IsCompressed: true } && back is { IsCompressed: false } && back.Detail.Contains("1 DLC not in its file"),
                $"{Said(on)}; off {Said(off)}; on again {Said(back)}");

            // On, the same copy given with its original and its DLC in a file of its own, as 1.5.0 left them, is kept, saying its DLC isn't in
            // its file. Analyzed, making it again saves nothing, so it's under Done and not ticked.
            string loose = Path.Combine(folder, "loose");
            Directory.CreateDirectory(loose);
            foreach (string each in Directory.GetFiles(bare).Concat(files[..2]))
                File.Copy(each, Path.Combine(loose, Path.GetFileName(each)));
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=5%", $"--nspdir={Path.Combine(folder, "loose out")}"]);
            var kept = new Session();
            Ui.Sink = kept;
            kept.AddInputs([loose]);
            WaitUntilIdle(kept);
            kept.Analyze();
            WaitUntilIdle(kept);
            kept.SetView(GamesShown.Done);
            var keptShown = kept.Snapshot();
            kept.Dispose();
            Ui.Token = CancellationToken.None;
            var keptRow = keptShown.Rows.FirstOrDefault();
            Report("on, a copy given with its original and its DLC in a file of its own is kept, under Done and not ticked, saying its DLC isn't in its file",
                keptShown.DoneCount == 1 && keptRow is { Selected: false } && keptRow.Detail.Contains("1 DLC not in its file") && !keptRow.Files.Any(f => Path.GetFileName(f) == "base.nsp"),
                keptRow is null ? $"{keptShown.DoneCount} under Done" : $"{Said(keptRow)}: {string.Join(", ", keptRow.Files.Select(Path.GetFileName))}");

            // Off, the copy given with this tool's file of one DLC and the merged original, where the other DLC is: that DLC has no file of its
            // own, so the row is to do and ticked, analyzed with a minimum saving, and doing it makes that DLC a file. Opened again with that
            // file, it's done.
            string mergedIn = Path.Combine(folder, "merged apart"), mergedOut = Path.Combine(folder, "merged apart out");
            Directory.CreateDirectory(mergedIn);
            foreach (string each in Directory.GetFiles(bare).Where(f => Path.GetFileName(f) != Path.GetFileName(files[2])).Concat(Directory.GetFiles(older)).Append(Path.Combine(inputs, "merged.nsp")))
                File.Copy(each, Path.Combine(mergedIn, Path.GetFileName(each)));
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=5%", "--separatedlc=1", $"--nspdir={mergedOut}"]);
            TitleRow? ApartRow(string[] given, out SessionSnapshot shown, out bool offered)
            {
                var session = new Session();
                Ui.Sink = session;
                session.AddInputs(given);
                WaitUntilIdle(session);
                session.Analyze();
                WaitUntilIdle(session);
                session.SetView(GamesShown.ToDo);
                shown = session.Snapshot();
                session.SetView(GamesShown.Everything);
                var row = Everything(session).FirstOrDefault();
                offered = session.Compress();
                WaitUntilIdle(session);
                session.Dispose();
                Ui.Token = CancellationToken.None;
                return row;
            }
            var apart1 = ApartRow([mergedIn], out var apartShown, out _);
            var apartMade = Directory.Exists(mergedOut) ? Directory.GetFiles(mergedOut) : [];
            Report("off, a copy whose other DLC is only inside its merged original is to do and ticked, analyzed",
                apartShown.ToDoCount == 1 && apart1 is { IsCompressed: false, Selected: true }, $"{apartShown.ToDoCount} to do, {Said(apart1)}");
            Report("and doing it makes a file of that DLC", Holds(apartMade) == "a DLC", Holds(apartMade));
            // Given the same files: the new file is found in the NSP folder, as it would be opened again.
            var apart2 = ApartRow([mergedIn], out var apartAgain, out bool apartOffered);
            int outFiles = Directory.Exists(mergedOut) ? Directory.GetFiles(mergedOut).Length : 0;
            Report("which opened again with that file is done, and nothing new is made",
                apartAgain.ToDoCount == 0 && apart2 is { IsCompressed: true } && !apartOffered && outFiles == apartMade.Length,
                $"{apartAgain.ToDoCount} to do, {Said(apart2)}, {(apartOffered ? "" : "not ")}compressed again, {outFiles} files");

            // A copy is this app's by what's in it: renamed to anything, it's still found in the NSP folder.
            string[] renamed = [];
            if (apartMade.Length == 1)
            {
                string mine = Path.Combine(mergedOut, "my game.nsp");
                File.Move(apartMade[0], mine);
                renamed = [mine];
            }
            var apart3 = ApartRow([mergedIn], out var apartRenamed, out bool renamedOffered);
            Report("a copy renamed to anything in the NSP folder is still this app's copy of its game",
                renamed.Length == 1 && apartRenamed.ToDoCount == 0 && apart3 is { IsCompressed: true } && !renamedOffered, $"{apartRenamed.ToDoCount} to do, {Said(apart3)}");
            // A file named with [LZ4] that this app didn't make is no copy.
            string decoyDir = Path.Combine(folder, "decoy");
            Directory.CreateDirectory(decoyDir);
            string decoy = Path.Combine(decoyDir, "merged [LZ4].nsp");
            File.Copy(Path.Combine(inputs, "merged.nsp"), decoy, true);
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=5%", "--separatedlc=1", $"--nspdir={decoyDir}"]);
            var apart4 = ApartRow([mergedIn], out var apartDecoy, out _);
            Report("a file named with [LZ4] that this app didn't make isn't taken for a copy",
                apartDecoy.ToDoCount == 1 && apart4 is { IsCompressed: false } && !apart4.Files.Any(f => Path.GetDirectoryName(f) == decoyDir), $"{apartDecoy.ToDoCount} to do, {Said(apart4)}");

            // Off, an older copy whose other DLC is only inside its merged original: compressing only gives that DLC a file of its own, so the game
            // is kept as it is, and nothing says it's smaller if compressed again, as on the Switch.
            string olderGame = Path.Combine(folder, "older game");
            Ui.Sink = new QuietSink();
            Environment.SetEnvironmentVariable("HBP_TEST_MADE_BY", "1.4.3");
            try
            {
                using var set = TitleSet.Load(files[..2], s_keyset!);
                new TitleConverter(Options.Parse(["--nspdir", olderGame]), s_keyset!).Run(set.Jobs[0], set);
            }
            finally
            {
                Environment.SetEnvironmentVariable("HBP_TEST_MADE_BY", null);
            }
            string olderGameApart = Path.Combine(folder, "older merged apart");
            Directory.CreateDirectory(olderGameApart);
            foreach (string each in Directory.GetFiles(olderGame).Concat(Directory.GetFiles(older)).Append(Path.Combine(inputs, "merged.nsp")))
                File.Copy(each, Path.Combine(olderGameApart, Path.GetFileName(each)));
            var olderApartRow = AnalyzedRow(olderGameApart, "--separatedlc=1");
            Report("off, an older copy that only gives its other DLC a file of its own keeps its game as it is, and isn't said to be smaller if compressed again",
                olderApartRow is { DlcWithoutFile: true, Estimate.RomFsBytes: 0 } && !olderApartRow.DetailWithEstimate.Contains(TitleRow.SmallerAgain), Told(olderApartRow));

            // A file where NSPs go that another program holds open for itself alone can't be told from a copy that's there: compressing says so
            // and writes nothing. One held open for reading only is read like any other and paired by what's in it.
            string heldDir = Path.Combine(folder, "held");
            Directory.CreateDirectory(heldDir);
            string held = Path.Combine(heldDir, "someone has this open.nsp");
            File.Copy(Path.Combine(inputs, "merged.nsp"), held, true);
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=Off", "--separatedlc=1", $"--nspdir={heldDir}"]);
            SessionSnapshot heldShown;
            int heldMade;
            using (var hold = new FileStream(held, FileMode.Open, FileAccess.Read, FileShare.None))
            {
                var holding = new Session();
                Ui.Sink = holding;
                holding.AddInputs([mergedIn]);
                WaitUntilIdle(holding);
                holding.SetView(GamesShown.Everything);
                holding.Compress();
                WaitUntilIdle(holding);
                heldShown = holding.Snapshot();
                holding.Dispose();
                Ui.Token = CancellationToken.None;
                heldMade = Directory.GetFiles(heldDir).Length;
            }
            Report("a file where NSPs go that another program holds open for itself stops compressing before anything is written, and the message names it",
                heldMade == 1 && heldShown.Summary is { } said && said.Contains("someone has this open.nsp") && said.Contains("open in another program"),
                $"{heldMade} files, \"{heldShown.Summary}\"");
            string shared = Path.Combine(folder, "shared");
            Directory.CreateDirectory(shared);
            File.Copy(apartMade.Length == 1 ? Path.Combine(mergedOut, "my game.nsp") : held, Path.Combine(shared, "read only.nsp"), true);
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=5%", "--separatedlc=1", $"--nspdir={shared}"]);
            TitleRow? sharedRow;
            SessionSnapshot sharedShown;
            using (var reading = new FileStream(Path.Combine(shared, "read only.nsp"), FileMode.Open, FileAccess.Read, FileShare.Read))
                sharedRow = ApartRow([mergedIn], out sharedShown, out _);
            Report("and one held open for reading only is read and paired by what's in it",
                sharedShown.ToDoCount == 0 && sharedRow is { IsCompressed: true } && !sharedShown.Issues.Any(i => i.Paths.Any(p => p.EndsWith("read only.nsp"))),
                $"{sharedShown.ToDoCount} to do, {Said(sharedRow)}, {sharedShown.Issues.Length} issues");

            // Closed, Compress pressed again goes ahead, with nothing else done first. The file is read before anything's written: here it's this
            // app's copy of one of the two games, which isn't made again, and the other game is made.
            string retryIn = Path.Combine(folder, "retry"), retryOut = Path.Combine(folder, "retry out");
            Directory.CreateDirectory(retryIn);
            File.Copy(files[0], Path.Combine(retryIn, Path.GetFileName(files[0])));
            string? otherGame = s_inputs.FirstOrDefault(f => Path.GetFileName(f).StartsWith("Shared Pieces Test", StringComparison.Ordinal) && f.Contains("[BASE]"));
            Report("the checker's inputs have Shared Pieces Test's base game", otherGame is not null);
            if (otherGame is not null)
                File.Copy(otherGame, Path.Combine(retryIn, Path.GetFileName(otherGame)));
            Ui.Sink = new QuietSink();
            string heldCopy = Path.Combine(retryOut, "someone has this open.nsp");
            using (var set = TitleSet.Load([files[0]], s_keyset!))
                File.Move(new TitleConverter(Options.Parse(["--nspdir", retryOut]), s_keyset!).Run(set.Jobs[0], set).path, heldCopy);
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=Off", $"--nspdir={retryOut}"]);
            var retrying = new Session();
            Ui.Sink = retrying;
            string? refused;
            int whileHeld;
            using (new FileStream(heldCopy, FileMode.Open, FileAccess.Read, FileShare.None))
            {
                retrying.AddInputs([retryIn]);
                WaitUntilIdle(retrying);
                retrying.SetView(GamesShown.Everything);
                retrying.Compress();
                WaitUntilIdle(retrying);
                refused = retrying.Snapshot().Summary;
                whileHeld = Directory.GetFiles(retryOut).Length;
            }
            retrying.BackToList();
            bool retried = retrying.Compress();
            WaitUntilIdle(retrying);
            string? after = retrying.Snapshot().Summary;
            retrying.Dispose();
            Ui.Token = CancellationToken.None;
            var retryMade = Directory.GetFiles(retryOut).Select(Path.GetFileName).ToArray();
            Report("held, compressing is refused and writes nothing; closed, Compress pressed again goes ahead, and the game the file is a copy of isn't made again",
                whileHeld == 1 && refused?.Contains("open in another program") == true && retried && retryMade.Length == 2 && after?.Contains("open in another program") == false,
                $"while held: {whileHeld} files, \"{refused}\"; then {(retried ? "" : "not ")}started, {string.Join(", ", retryMade)}, \"{after}\"");

            // DLC without their game that have nothing to compress go into one file as they are, and opened again with it, they're done.
            string small2 = Path.Combine(inputs, "dlc_small2.nsp");
            Report("the DLC inputs have make_patch_test.py's dlc_small2.nsp", File.Exists(small2), small2);
            if (File.Exists(small2))
            {
                string tiny = Path.Combine(folder, "tiny"), tinyOut = Path.Combine(folder, "tiny out");
                Directory.CreateDirectory(tiny);
                File.Copy(files[2], Path.Combine(tiny, Path.GetFileName(files[2])));
                File.Copy(small2, Path.Combine(tiny, Path.GetFileName(small2)));
                File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=Off", $"--nspdir={tinyOut}"]);
                var tinyFirst = new Session();
                Ui.Sink = tinyFirst;
                tinyFirst.AddInputs([tiny]);
                WaitUntilIdle(tinyFirst);
                tinyFirst.Compress();
                WaitUntilIdle(tinyFirst);
                tinyFirst.Dispose();
                Ui.Token = CancellationToken.None;
                var tinyMade = Directory.Exists(tinyOut) ? Directory.GetFiles(tinyOut) : [];
                Report("DLC without their game and with nothing to compress come out as one file holding both", Holds(tinyMade) == "a DLC, a DLC", Holds(tinyMade));
                var tinyAgain = new Session();
                Ui.Sink = tinyAgain;
                tinyAgain.AddInputs([tiny]);
                WaitUntilIdle(tinyAgain);
                tinyAgain.SetView(GamesShown.Done);
                var tinyShown = tinyAgain.Snapshot();
                tinyAgain.SetView(GamesShown.Everything);
                bool tinyOffered = tinyAgain.Compress();
                WaitUntilIdle(tinyAgain);
                tinyAgain.Dispose();
                Ui.Token = CancellationToken.None;
                Report("and opened again with that file, they're under Done and not made again",
                    tinyShown.DoneCount == 1 && tinyShown.ToDoCount == 0 && !tinyOffered && Directory.GetFiles(tinyOut).Length == 1,
                    $"{tinyShown.DoneCount} under Done, {tinyShown.ToDoCount} to do, {(tinyOffered ? "" : "not ")}compressed again, {Directory.GetFiles(tinyOut).Length} files");
            }
        }
        finally
        {
            Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", settings);
        }
    }

    /// <summary>
    /// Every compressed game is analyzed for what making it again would save, apart from this tool's copy whose mark says it was made the way it
    /// would be made now. A copy an older version made, at a lower level and smaller blocks, is analyzed and goes by the minimum saving like
    /// any game. One made at the level chosen is done without being read, and analyzed once a higher level is chosen. One its developer or
    /// another tool compressed is listed with what it saves and the note about its updates, and is only made again ticked by hand. Several
    /// older copies that save nothing come out under Done, each with a figure. Runs in sessions and settings of its own.
    /// </summary>
    /// <summary>A tick under File names reaches what converting goes by, and changes nothing else: what a job compressed stays done, the job's
    /// view stays, and nothing is to do again, as on the Switch.</summary>
    private static void CheckNameTicks(string keys, string settings)
    {
        var ticked = new Settings();
        ticked.Set("--noidinname", "1");
        Report("a name tick reaches what converting goes by", !ticked.ToOptions(OptionUse.Convert).Name.TitleId && new Settings().ToOptions(OptionUse.Convert).Name.TitleId);

        string? inputs = Environment.GetEnvironmentVariable("HBP_TEST_DLC_INPUTS");
        if (string.IsNullOrEmpty(inputs))
        {
            Console.WriteLine("skipped: a name tick after a job, as HBP_TEST_DLC_INPUTS isn't set");
            return;
        }
        string folder = Path.Combine(s_work, "name ticks");
        string own = Path.Combine(folder, "settings.txt");
        Directory.CreateDirectory(folder);
        Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", own);
        try
        {
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", $"--nspdir={Path.Combine(folder, "out")}", "--minsaving=Off"]);
            var session = new Session();
            Ui.Sink = session;
            session.AddInputs([Path.Combine(inputs, "base.nsp")]);
            WaitUntilIdle(session);
            session.SelectAll(true);
            session.Compress();
            WaitUntilIdle(session);
            // Read from the job's view as it's shown, as choosing another view would leave it.
            var made = session.Snapshot();
            bool madeIt = made.ShowingJob && made.Rows.Length == 1 && made.Rows.All(r => r.IsDone(BatchMode.Convert));
            session.Settings.Set("--noidinname", "1");
            session.Settings.Save();
            session.OptionChanged("--noidinname");
            WaitUntilIdle(session);
            var after = session.Snapshot();
            Report("a name tick after a job leaves its view, and what it compressed is still done",
                madeIt && after.ShowingJob && after.Rows.Length == 1 && after.Rows.All(r => r.IsDone(BatchMode.Convert) && r.OutputPath is not null),
                $"compressed {madeIt}, view {after.ShowingJob}, " + string.Join("; ", after.Rows.Select(r => $"{r.Name} {r.State} {r.OutputPath ?? "no output"}")));
            session.Dispose();
            Ui.Token = CancellationToken.None;
        }
        finally
        {
            Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", settings);
        }
    }

    /// <summary>
    /// Ticks stay yours, as on the Switch (app_test's ticks blocks). Once a game is ticked or unticked by hand, the app adds no tick and takes
    /// none away, whatever analyzing finds or the minimum saving says, and every tick counts as yours: a ticked game found not worth it stays in
    /// To do, and compressing does it whatever it saves. A game still waiting for its first look then only has a placeholder tick, which that
    /// look decides before the list holds it, and the same goes for a game that turns up afterwards. Analyzing again leaves the ticks as they
    /// are. A game found damaged loses its tick, and one that failed for another reason keeps it. Runs in sessions and settings of its own, on
    /// copies of the games in a folder, so the minimum can put them under Done.
    /// </summary>
    private static void CheckTicksStayYours(string keys, string settings)
    {
        string folder = Path.Combine(s_work, "ticks");
        string games = Path.Combine(folder, "games");
        string own = Path.Combine(folder, "settings.txt");
        Directory.CreateDirectory(games);
        foreach (string input in s_inputs.Where(File.Exists))
            File.Copy(input, Path.Combine(games, Path.GetFileName(input)), true);
        Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", own);
        try
        {
            Session Open(string[] inputs, params string[] lines)
            {
                File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", $"--nspdir={Path.Combine(folder, "out")}", .. lines]);
                var session = new Session();
                Ui.Sink = session;
                session.AddInputs(inputs);
                WaitUntilIdle(session);
                return session;
            }
            void Close(Session session)
            {
                session.Dispose();
                Ui.Token = CancellationToken.None;
            }
            Dictionary<string, bool> Ticks(Session session) => Everything(session).ToDictionary(r => r.Key, r => r.Selected);
            string Changed(Session session, Dictionary<string, bool> was)
            {
                var now = Everything(session);
                var changed = now.Where(r => was.TryGetValue(r.Key, out bool ticked) && ticked != r.Selected)
                    .Select(r => $"{r.Name} {(r.Selected ? "ticked" : "unticked")} ({r.DetailWithEstimate})").ToList();
                return changed.Count == 0 && now.Length == was.Count ? "" : $"{now.Length} rows for {was.Count}; " + string.Join("; ", changed);
            }

            // Measured, then a game unticked and ticked again by hand, as the owner did on the Switch.
            var held = Open([games], "--minsaving=Off");
            held.Analyze();
            WaitUntilIdle(held);
            var before = Ticks(held);
            var a = held.Snapshot().Rows.FirstOrDefault(r => r.Selected && !r.IsCompressed);
            if (a is null)
            {
                Report("ticks stay yours: a game is ticked once analyzed", false, string.Join("; ", Everything(held).Select(r => $"{r.Name} {r.DetailWithEstimate}")));
                Close(held);
                return;
            }
            // Everything's been read in full, so ticking stops nothing being ticked by itself, and the note isn't due.
            bool heldNote = held.Toggle(a) | held.Toggle(a);
            Report("ticks stay yours: once every game is measured, ticking one says nothing about the rest", !heldNote);
            Set(held, "--minsaving", "50%");
            WaitUntilIdle(held);
            var under = Everything(held).Where(r => r.Key != a.Key && before.GetValueOrDefault(r.Key) && r.BelowMinimum is not null && !r.NotSure).ToList();
            Report("ticks stay yours: games ticked and then found under the minimum, to try it on", under.Count > 0,
                string.Join("; ", Everything(held).Select(r => $"{r.Name} {(r.Selected ? "ticked" : "unticked")} {r.DetailWithEstimate}")));
            string taken = Changed(held, before);
            Report("ticks stay yours: once you've ticked a game, raising the minimum takes no tick away", taken.Length == 0, taken);
            held.SetView(GamesShown.ToDo);
            var toDo = held.Snapshot().Rows.Select(r => r.Key).ToHashSet();
            Report("and a ticked game it puts under the minimum stays in To do", under.All(r => toDo.Contains(r.Key)),
                string.Join(", ", under.Where(r => !toDo.Contains(r.Key)).Select(r => r.Name)));
            held.AnalyzeAgain();
            WaitUntilIdle(held);
            string again = Changed(held, before);
            Report("ticks stay yours: analyzing them again leaves the ticks as they are", again.Length == 0, again);
            // Where nothing can be written, every ticked game is tried, whatever it saves, and fails, keeping its tick to be tried again.
            held.Settings.Set("--nspdir", Path.Combine(own, "out"));
            held.Settings.Save();
            bool started = held.Compress();
            WaitUntilIdle(held);
            held.Settings.Set("--nspdir", Path.Combine(folder, "out"));
            held.Settings.Save();
            var job = held.Snapshot();
            var notTried = under.Where(u => !job.Rows.Any(r => r.Key == u.Key && r.State == RowState.Failed)).Select(u => u.Name)
                .Concat(job.Rows.Where(r => r.State == RowState.Ready).Select(r => $"{r.Name} left out ({r.LeftOut})")).ToList();
            Report("ticks stay yours: compressing does each ticked game whatever it saves", started && job.ShowingJob && notTried.Count == 0,
                $"started {started}; " + string.Join(", ", notTried));
            held.BackToList();
            string failed = Changed(held, before);
            Report("and a game that couldn't be written keeps its tick, to be tried again", failed.Length == 0, failed);
            Close(held);

            // Unticked before anything's analyzed: the rest only have placeholder ticks, and their first look decides them. Then the list holds
            // them, so lowering the minimum ticks none of them. Quick, so only the first looks.
            var placed = Open([games], "--minsaving=50%", "--measure=0");
            var waiting = Everything(placed);
            var b = waiting.FirstOrDefault(r => r.Selected);
            if (b is null)
            {
                Report("ticks stay yours: a game is ticked before it's analyzed", false, string.Join("; ", waiting.Select(r => r.Name)));
                Close(placed);
                return;
            }
            // Quick, the others' first looks decide their ticks, which unticking this one doesn't change, so the note isn't due.
            bool placedNote = placed.Toggle(b);
            Report("ticks stay yours: unticking a game with Quick analysis, before anything's analyzed, says nothing", !placedNote);
            placed.Analyze();
            WaitUntilIdle(placed);
            var looked = Everything(placed).Where(r => r.Key != b.Key && r.Estimate is not null).ToList();
            var decided = looked.Where(r => r.Selected != (r.BelowMinimum is null && !r.NotSure && r.AgainNote != TitleRow.UpdatesNeedOriginal && !r.IsCompressed)).ToList();
            var unticked = looked.Where(r => !r.Selected && waiting.Any(w => w.Key == r.Key && w.Selected)).ToList();
            Report("ticks stay yours: a game waiting for its first look when another is unticked is ticked as that look says",
                decided.Count == 0 && unticked.Count > 0, $"{unticked.Count} unticked by it; not as it says: " + string.Join(", ", decided.Select(r => r.Name)));
            var decidedTicks = Ticks(placed);
            Set(placed, "--minsaving", "Off");
            WaitUntilIdle(placed);
            string added = Changed(placed, decidedTicks);
            Report("ticks stay yours: and once decided, lowering the minimum ticks none of them", added.Length == 0, added);
            Close(placed);

            // The note is due once, the first time a tick stops a game being ticked by itself: here games a first look couldn't vouch for, with a
            // thorough analysis still to read them in full. Worth it only then ticks what's worth it, as the app does, and hands ticking back.
            var noted = Open([games], "--minsaving=50%", "--measure=0");
            noted.Analyze();
            WaitUntilIdle(noted);
            Set(noted, "--measure", "");
            var app = Ticks(noted);
            bool waitingToBeRead = Everything(noted).Any(r => !r.Selected && r.NotSure && r.Estimate is { Measured: false });
            var c = noted.Snapshot().Rows.First();
            bool first = noted.Toggle(c);
            bool second = noted.Toggle(c);
            var yours = noted.Snapshot();
            Report("ticks stay yours: the note is due the first time a tick stops a game being ticked by itself, and only then",
                waitingToBeRead && first && !second && yours.TicksYours && yours.WorthItChanges,
                $"a game waiting {waitingToBeRead}, first {first}, second {second}, yours {yours.TicksYours}, Worth it only changes something {yours.WorthItChanges}");
            bool handed = noted.TickWorthIt();
            string worth = Changed(noted, app);
            var handedBack = noted.Snapshot();
            Report("ticks stay yours: Worth it only ticks what the app would, and hands ticking back", handed && worth.Length == 0 && !handedBack.TicksYours
                && !handedBack.WorthItChanges, $"done {handed}, yours {handedBack.TicksYours}, changes something {handedBack.WorthItChanges}; {worth}");
            // Ticking by hand again stops the same games being ticked by itself, but the note has been said since the program opened.
            bool againNote = noted.Toggle(c);
            Report("ticks stay yours: the note isn't due a second time, after Worth it only and a tick by hand again",
                !againNote && Everything(noted).Any(r => !r.Selected && r.NotSure && r.Estimate is { Measured: false }));
            Set(noted, "--nocompress", "1");
            noted.Toggle(c);
            var off = noted.Snapshot();
            Report("ticks stay yours: with compression off there's no Worth it only", !noted.TickWorthIt() && off.TicksYours && !off.WorthItChanges);
            Close(noted);

            // Untick all while games a first look couldn't vouch for are still to be read in full stops them being ticked by itself, so the note
            // is due, as on the Switch.
            var unticking = Open([games], "--minsaving=50%", "--measure=0");
            unticking.Analyze();
            WaitUntilIdle(unticking);
            Set(unticking, "--measure", "");
            bool notSureLeft = Everything(unticking).Any(r => r.NotSure && r.Estimate is { Measured: false });
            unticking.SetView(GamesShown.Everything);
            bool untickNote = unticking.SelectAll(false);
            Report("ticks stay yours: Untick all while games are still to be read in full says so", notSureLeft && untickNote, $"waiting {notSureLeft}, note {untickNote}");
            Close(unticking);

            // With Thorough analysis, a tick before anything's analyzed holds the games still waiting for their first look: one that comes back
            // not sure stays unticked once it's read in full, so the note is due.
            var early = Open([games], "--minsaving=50%");
            bool earlyNote = early.Toggle(early.Snapshot().Rows.First());
            Report("ticks stay yours: with Thorough analysis, a tick before anything's analyzed says so", earlyNote);
            Close(early);

            // A game that turns up once the list is yours comes in unticked, and stays so, though its first look finds it worth it: here, one taken
            // off the list and put back. It's analyzed all the same, and Worth it only ticks it.
            var arriving = Open([games], "--minsaving=Off", "--measure=0");
            arriving.Analyze();
            WaitUntilIdle(arriving);
            var worthIt = Everything(arriving).Where(r => r.Selected && r.Estimate is not null && !r.IsCompressed).ToList();
            if (worthIt.Count < 2)
            {
                Report("ticks stay yours: two games are ticked once analyzed, to try one turning up later on", false, string.Join("; ", Everything(arriving).Select(r => $"{r.Name} {r.DetailWithEstimate}")));
                Close(arriving);
                return;
            }
            var late = worthIt[1];
            arriving.Toggle(worthIt[0]);
            var ticksThen = Ticks(arriving);
            arriving.Remove(late);
            WaitUntilIdle(arriving);
            arriving.AddInputs([games]);
            WaitUntilIdle(arriving);
            var turnedUp = Everything(arriving).FirstOrDefault(r => r.Key == late.Key);
            string Line(TitleRow? row) => row is null ? "not there" : $"{(row.Selected ? "ticked" : "unticked")}, {(row.Yours ? "" : "not ")}held, {row.DetailWithEstimate}";
            Report("ticks stay yours: a game that turns up once the list is yours comes in unticked", turnedUp is { Selected: false, Yours: true }, Line(turnedUp));
            arriving.Analyze();
            WaitUntilIdle(arriving);
            turnedUp = Everything(arriving).FirstOrDefault(r => r.Key == late.Key);
            ticksThen[late.Key] = false;
            string others = Changed(arriving, ticksThen);
            Report("ticks stay yours: and once analyzed, it says what it saves, and it and the rest stay as they were",
                turnedUp is { Selected: false, Estimate: not null, BelowMinimum: null, NotSure: false } && others.Length == 0, $"{Line(turnedUp)}; {others}");
            arriving.TickWorthIt();
            turnedUp = Everything(arriving).FirstOrDefault(r => r.Key == late.Key);
            Report("ticks stay yours: and Worth it only ticks it", turnedUp is { Selected: true }, Line(turnedUp));
            Close(arriving);

            // A list emptied by taking its games off one at a time hands ticking back, as Remove all does, so the games added next are ticked
            // as on a fresh list. So does one emptied by removing the ticked games.
            var emptied = Open([games], "--minsaving=Off", "--measure=0");
            emptied.Analyze();
            WaitUntilIdle(emptied);
            var asOpened = Ticks(emptied);
            emptied.Toggle(emptied.Snapshot().Rows.First());
            bool wasYours = emptied.Snapshot().TicksYours;
            // Another copy of a game taken off comes onto the list in its place, so it's taken off too.
            for (int i = 0; i < 40 && Everything(emptied) is [var row, ..]; i++)
            {
                emptied.Remove(row);
                WaitUntilIdle(emptied);
                if (Everything(emptied).Length > 0 && !emptied.Snapshot().TicksYours)
                    wasYours = false;
            }
            bool handedBackEmpty = !emptied.Snapshot().TicksYours && Everything(emptied).Length == 0;
            emptied.AddInputs([games]);
            WaitUntilIdle(emptied);
            emptied.Analyze();
            WaitUntilIdle(emptied);
            string asFresh = Changed(emptied, asOpened);
            var stillHeld = Everything(emptied).Where(r => r.Yours || r.ChosenByHand).Select(r => r.Name).ToList();
            Report("ticks stay yours: a list emptied one game at a time hands ticking back, and the games added next are ticked as on a fresh list",
                wasYours && handedBackEmpty && asFresh.Length == 0 && stillHeld.Count == 0,
                $"yours {wasYours}, handed back {handedBackEmpty}; {asFresh}; held: {string.Join(", ", stillHeld)}");
            emptied.Toggle(emptied.Snapshot().Rows.First());
            emptied.SetView(GamesShown.Everything);
            for (int i = 0; i < 5 && emptied.Snapshot().EverythingCount > 0; i++)
            {
                emptied.SelectAll(true);
                emptied.RemoveTicked();
                WaitUntilIdle(emptied);
            }
            var afterTicked = emptied.Snapshot();
            Report("ticks stay yours: and so does a list emptied by removing the ticked games", !afterTicked.TicksYours && afterTicked.EverythingCount == 0,
                $"yours {afterTicked.TicksYours}, {afterTicked.EverythingCount} left");
            Close(emptied);

            // Its files gone, as when a drive is taken out or a PC stops sharing, the list is empty, but you didn't empty it, so it's still yours.
            // When the files come back, so do their games, each ticked as it was: one unticked by hand, one that turned up later, unticked, and
            // the rest as the app ticked them before the list became yours.
            string vanishing = Path.Combine(folder, "vanishing"), aside = Path.Combine(folder, "vanishing aside");
            Directory.CreateDirectory(vanishing);
            Directory.CreateDirectory(aside);
            foreach (string input in s_inputs.Where(File.Exists))
                File.Copy(input, Path.Combine(vanishing, Path.GetFileName(input)), true);
            var vanish = Open([vanishing], "--minsaving=Off", "--measure=0");
            vanish.Analyze();
            WaitUntilIdle(vanish);
            var mine = vanish.Snapshot().Rows.FirstOrDefault(r => r.Selected);
            TitleRow? lateOne = null;
            if (mine is not null)
            {
                vanish.Toggle(mine);
                lateOne = vanish.Snapshot().Rows.FirstOrDefault(r => r.Selected && r.Key != mine.Key);
            }
            if (lateOne is not null)
            {
                vanish.Remove(lateOne);
                WaitUntilIdle(vanish);
                vanish.AddInputs([vanishing]);
                WaitUntilIdle(vanish);
            }
            var lateBefore = Everything(vanish).FirstOrDefault(r => r.Key == lateOne?.Key);
            var appTicks = Ticks(vanish);
            void MoveAll(string from, string to)
            {
                foreach (string file in Directory.GetFiles(from))
                    File.Move(file, Path.Combine(to, Path.GetFileName(file)), true);
                vanish.ReloadKeys();
                WaitUntilIdle(vanish);
            }
            MoveAll(vanishing, aside);
            var whileGone = vanish.Snapshot();
            MoveAll(aside, vanishing);
            vanish.Analyze();
            WaitUntilIdle(vanish);
            string cameBack = Changed(vanish, appTicks);
            var back = Everything(vanish).FirstOrDefault(r => r.Key == mine?.Key);
            var lateBack = Everything(vanish).FirstOrDefault(r => r.Key == lateOne?.Key);
            Report("ticks stay yours: a list whose files have gone is still yours, and when they come back, every tick is as it was",
                mine is not null && lateBefore is { Selected: false } && whileGone is { EverythingCount: 0, TicksYours: true } && cameBack.Length == 0
                && back is { Selected: false, ChosenByHand: true } && lateBack is { Selected: false } && vanish.Snapshot().TicksYours,
                $"{whileGone.EverythingCount} listed while gone, yours {whileGone.TicksYours}; {cameBack}; {(back is null ? "not back" : $"{back.Name} {(back.Selected ? "ticked" : "unticked")}, by hand {back.ChosenByHand}")}; "
                + $"{(lateBack is null ? $"the late one not back ({lateOne?.Name ?? "none"})" : $"{lateBack.Name} {(lateBack.Selected ? "ticked" : "unticked")}")}; yours {vanish.Snapshot().TicksYours}");
            Close(vanish);

            // Emptied one game at a time with a damaged file still on it, which isn't a game, it's still the person who emptied it, so it hands
            // ticking back.
            string withDamaged = Path.Combine(folder, "with a damaged file");
            Directory.CreateDirectory(withDamaged);
            File.Copy(s_inputs[0], Path.Combine(withDamaged, Path.GetFileName(s_inputs[0])), true);
            File.WriteAllBytes(Path.Combine(withDamaged, "Not A Game [0100ABCD00000000][v0].nsp"), new byte[64 << 10]);
            var lone = Open([withDamaged], "--minsaving=Off", "--measure=0");
            lone.Analyze();
            WaitUntilIdle(lone);
            if (lone.Snapshot().Rows.FirstOrDefault() is { } loneFirst)
                lone.Toggle(loneFirst);
            bool loneYours = lone.Snapshot().TicksYours;
            for (int i = 0; i < 10 && Everything(lone) is [var row, ..]; i++)
            {
                lone.Remove(row);
                WaitUntilIdle(lone);
            }
            var loneLeft = lone.Snapshot();
            Report("ticks stay yours: and so does one emptied with a damaged file still on it",
                loneYours && loneLeft is { EverythingCount: 0, TicksYours: false } && loneLeft.Issues.Length > 0,
                $"yours at first {loneYours}, {loneLeft.EverythingCount} left, {loneLeft.Issues.Length} issues, yours {loneLeft.TicksYours}");
            Close(lone);

            // And one emptied after a game under 1 MB on it was hidden, once the list was yours: that game is only hidden, as on the Switch. It's
            // made from a game's folder with its data taken out, under a title ID of its own.
            string withSmall = Path.Combine(folder, "with a small game");
            Directory.CreateDirectory(withSmall);
            string sharedBase = s_inputs.FirstOrDefault(p => Path.GetFileName(p).StartsWith("Shared Pieces Test") && p.Contains("[BASE]")) ?? s_inputs[0];
            File.Copy(sharedBase, Path.Combine(withSmall, Path.GetFileName(sharedBase)), true);
            Ui.Sink = new QuietSink();
            string smallFrom;
            using (var set = TitleSet.Load([sharedBase], s_keyset!))
                smallFrom = new TitleExtractor(Options.Parse(["--outdir", Path.Combine(folder, "small extracted")])).Run(set.Jobs[0], set).path;
            foreach (string data in Directory.GetFiles(Path.Combine(smallFrom, "romfs"), "*.bin", SearchOption.AllDirectories))
                File.Delete(data);
            var smallBuild = GameFolder.Open(smallFrom).BuildOptions(Options.Parse([]));
            smallBuild.TitleId = 0x0100ABCD12370000;
            smallBuild.TitleName = "Small Forwarder";
            smallBuild.OutputPath = Path.Combine(withSmall, "Small Forwarder.nsp");
            new Builder(smallBuild, s_keyset!).Run();
            long smallBytes = new FileInfo(smallBuild.OutputPath).Length;
            var hiding = Open([withSmall], "--minsaving=Off", "--measure=0", "--hidesmall=0");
            int shownFirst = Everything(hiding).Length;
            if (Everything(hiding).FirstOrDefault(r => r.Name != "Small Forwarder") is { } bigger)
                hiding.Toggle(bigger);
            bool hidingYours = hiding.Snapshot().TicksYours;
            Set(hiding, "--hidesmall", "1");
            WaitUntilIdle(hiding);
            int shownHidden = Everything(hiding).Length;
            for (int i = 0; i < 10 && Everything(hiding) is [var row, ..]; i++)
            {
                hiding.Remove(row);
                WaitUntilIdle(hiding);
            }
            var hidingLeft = hiding.Snapshot();
            Report("ticks stay yours: and so does one emptied after a game under 1 MB on it was hidden",
                smallBytes < 1 << 20 && shownFirst == 2 && hidingYours && shownHidden == 1 && hidingLeft is { EverythingCount: 0, TicksYours: false },
                $"the small game {smallBytes} bytes, {shownFirst} listed, {shownHidden} once it's hidden, yours at first {hidingYours}; {hidingLeft.EverythingCount} left, yours {hidingLeft.TicksYours}");
            Close(hiding);

            // A game whose row is this tool's copy in the NSP folder, with its original on a drive that's taken out: the list is still yours, and
            // when the drive is back, so is the game's tick.
            string originals = Path.Combine(folder, "originals"), originalsAside = Path.Combine(folder, "originals aside"), copyFolder = Path.Combine(folder, "copies");
            Directory.CreateDirectory(originals);
            Directory.CreateDirectory(originalsAside);
            Directory.CreateDirectory(copyFolder);
            string repeatsBase = s_inputs.FirstOrDefault(p => Path.GetFileName(p).StartsWith("Repeats Test") && p.Contains("[BASE]")) ?? s_inputs[0];
            string original = Path.Combine(originals, Path.GetFileName(repeatsBase));
            File.Copy(repeatsBase, original, true);
            var copied = Open([originals], "--minsaving=Off", "--measure=0", $"--nspdir={copyFolder}");
            if (copied.Snapshot().Rows.FirstOrDefault(r => !r.Selected) is { } notTickedYet)
                copied.Toggle(notTickedYet);
            copied.Compress();
            WaitUntilIdle(copied);
            copied.BackToList();
            copied.ReloadKeys();
            WaitUntilIdle(copied);
            var copyRow = Everything(copied).FirstOrDefault();
            if (copyRow is not null)
            {
                copied.Toggle(copyRow);
                copyRow = Everything(copied).FirstOrDefault(r => r.Key == copyRow.Key);
            }
            bool fromCopy = copyRow is not null && copyRow.Files.All(f => f.StartsWith(copyFolder, StringComparison.OrdinalIgnoreCase));
            File.Move(original, Path.Combine(originalsAside, Path.GetFileName(original)), true);
            copied.ReloadKeys();
            WaitUntilIdle(copied);
            var whileOut = copied.Snapshot();
            File.Move(Path.Combine(originalsAside, Path.GetFileName(original)), original, true);
            copied.ReloadKeys();
            WaitUntilIdle(copied);
            var copyBack = Everything(copied).FirstOrDefault(r => r.Key == copyRow?.Key);
            Report("ticks stay yours: a game listed as its copy in the NSP folder keeps the list yours while its original's drive is out, and its tick",
                fromCopy && whileOut is { EverythingCount: 0, TicksYours: true } && copyBack is not null && copyBack.Selected == copyRow!.Selected
                && copyBack.ChosenByHand && copied.Snapshot().TicksYours,
                $"from the copy {fromCopy} ({string.Join(", ", copyRow?.Files.Select(Path.GetFileName) ?? [])}), {whileOut.EverythingCount} listed while out, yours {whileOut.TicksYours}; "
                + $"{(copyBack is null ? "not back" : $"{(copyBack.Selected ? "ticked" : "unticked")}, by hand {copyBack.ChosenByHand}")}, was {(copyRow?.Selected == true ? "ticked" : "unticked")}; yours {copied.Snapshot().TicksYours}");
            Close(copied);

            // A missing file keeps the list yours only while a game is off it for now with its tick held. Emptied after a damaged file on it was
            // deleted, it hands ticking back.
            string withGone = Path.Combine(folder, "with a deleted file");
            Directory.CreateDirectory(withGone);
            File.Copy(sharedBase, Path.Combine(withGone, Path.GetFileName(sharedBase)), true);
            string goneFile = Path.Combine(withGone, "Not A Game Either [0100ABCD00000000][v0].nsp");
            File.WriteAllBytes(goneFile, new byte[64 << 10]);
            var deleting = Open([withGone], "--minsaving=Off", "--measure=0");
            if (Everything(deleting).FirstOrDefault() is { } deletingFirst)
                deleting.Toggle(deletingFirst);
            bool deletingYours = deleting.Snapshot().TicksYours;
            File.Delete(goneFile);
            for (int i = 0; i < 10 && Everything(deleting) is [var row, ..]; i++)
            {
                deleting.Remove(row);
                WaitUntilIdle(deleting);
            }
            var deletingLeft = deleting.Snapshot();
            Report("ticks stay yours: and so does one emptied after a damaged file on it was deleted",
                deletingYours && deletingLeft is { EverythingCount: 0, TicksYours: false },
                $"yours at first {deletingYours}, {deletingLeft.EverythingCount} left, {deletingLeft.Issues.Length} issues, yours {deletingLeft.TicksYours}");
            Close(deleting);

            // And so does one whose only game was removed while its update's drive was out.
            string baseHere = Path.Combine(folder, "base here"), updateThere = Path.Combine(folder, "update there"), updateAside = Path.Combine(folder, "update aside");
            foreach (string each in new[] { baseHere, updateThere, updateAside })
                Directory.CreateDirectory(each);
            string repeatsUpdate = s_inputs.FirstOrDefault(p => Path.GetFileName(p).StartsWith("Repeats Test") && p.Contains("[UPD]")) ?? s_inputs[1];
            File.Copy(repeatsBase, Path.Combine(baseHere, Path.GetFileName(repeatsBase)), true);
            string updateFile = Path.Combine(updateThere, Path.GetFileName(repeatsUpdate));
            File.Copy(repeatsUpdate, updateFile, true);
            var split = Open([baseHere, updateThere], "--minsaving=Off", "--measure=0", $"--nspdir={Path.Combine(folder, "split out")}");
            if (Everything(split).FirstOrDefault() is { } splitFirst)
                split.Toggle(splitFirst);
            bool splitYours = split.Snapshot().TicksYours;
            File.Move(updateFile, Path.Combine(updateAside, Path.GetFileName(updateFile)), true);
            split.ReloadKeys();
            WaitUntilIdle(split);
            int splitRows = Everything(split).Length;
            for (int i = 0; i < 10 && Everything(split) is [var row, ..]; i++)
            {
                split.Remove(row);
                WaitUntilIdle(split);
            }
            var splitLeft = split.Snapshot();
            Report("ticks stay yours: and so does one whose only game was removed while its update's drive was out",
                splitYours && splitRows == 1 && splitLeft is { EverythingCount: 0, TicksYours: false },
                $"yours at first {splitYours}, {splitRows} listed with the update out, {splitLeft.EverythingCount} left, yours {splitLeft.TicksYours}");
            Close(split);

            // A game off the list for now whose "not found" line the person took off is off it for good. Once the rest are removed, the list
            // hands ticking back without keeping that game's tick, though a damaged file is still on it, so added again it comes as on a fresh
            // list, not as unticked by hand.
            string onE = Path.Combine(folder, "on E"), onEAside = Path.Combine(folder, "on E aside"), onD = Path.Combine(folder, "on D");
            foreach (string each in new[] { onE, onEAside, onD })
                Directory.CreateDirectory(each);
            string aFile = Path.Combine(onE, Path.GetFileName(sharedBase));
            File.Copy(sharedBase, aFile, true);
            File.Copy(repeatsBase, Path.Combine(onD, Path.GetFileName(repeatsBase)), true);
            File.WriteAllBytes(Path.Combine(onD, "Bad [0100ABCD00000000][v0].nsp"), new byte[64 << 10]);
            var leftover = Open([onE, onD], "--minsaving=Off", "--measure=0", $"--nspdir={Path.Combine(folder, "leftover out")}");
            var aRow = Everything(leftover).FirstOrDefault(r => r.Files.Any(f => f.StartsWith(onE, StringComparison.OrdinalIgnoreCase)));
            if (aRow is { Selected: false })
                leftover.Toggle(aRow);
            if (aRow is not null)
                leftover.Toggle(Everything(leftover).First(r => r.Key == aRow.Key));
            var aMine = Everything(leftover).FirstOrDefault(r => r.Key == aRow?.Key);
            File.Move(aFile, Path.Combine(onEAside, Path.GetFileName(aFile)), true);
            leftover.ReloadKeys();
            WaitUntilIdle(leftover);
            var aIssue = leftover.Snapshot().Issues.FirstOrDefault(i => i.Paths.Any(p => string.Equals(p, aFile, StringComparison.OrdinalIgnoreCase)));
            if (aIssue is not null)
            {
                leftover.Remove(aIssue);
                WaitUntilIdle(leftover);
            }
            for (int i = 0; i < 10 && Everything(leftover) is [var row, ..]; i++)
            {
                leftover.Remove(row);
                WaitUntilIdle(leftover);
            }
            var leftoverLeft = leftover.Snapshot();
            File.Move(Path.Combine(onEAside, Path.GetFileName(aFile)), aFile, true);
            leftover.AddInputs([aFile]);
            WaitUntilIdle(leftover);
            var aBack = Everything(leftover).FirstOrDefault(r => r.Key == aRow?.Key);
            Report("ticks stay yours: and a game whose missing file was taken off comes back as on a fresh list once the list has handed ticking back",
                aMine is { Selected: false, ChosenByHand: true } && aIssue is not null && leftoverLeft is { EverythingCount: 0, TicksYours: false } && aBack is { ChosenByHand: false },
                $"unticked by hand {aMine is { Selected: false, ChosenByHand: true }}, its line found {aIssue is not null}, {leftoverLeft.EverythingCount} left, yours {leftoverLeft.TicksYours}; "
                + $"{(aBack is null ? "not back" : $"back {(aBack.Selected ? "ticked" : "unticked")}, by hand {aBack.ChosenByHand}")}");
            Close(leftover);

            // A game listed as its copy in the NSP folder, whose original is there but another program has open: it's off the list for now, so
            // the list is still yours and the game keeps the tick given by hand for when it's back.
            string heldOriginals = Path.Combine(folder, "held originals"), heldCopies = Path.Combine(folder, "held copies");
            Directory.CreateDirectory(heldOriginals);
            Directory.CreateDirectory(heldCopies);
            string heldOriginal = Path.Combine(heldOriginals, Path.GetFileName(sharedBase));
            File.Copy(sharedBase, heldOriginal, true);
            var holding = Open([heldOriginals], "--minsaving=Off", "--measure=0", $"--nspdir={heldCopies}");
            if (holding.Snapshot().Rows.FirstOrDefault(r => !r.Selected) is { } holdingUnticked)
                holding.Toggle(holdingUnticked);
            holding.Compress();
            WaitUntilIdle(holding);
            holding.BackToList();
            holding.ReloadKeys();
            WaitUntilIdle(holding);
            var heldRow = Everything(holding).FirstOrDefault();
            if (heldRow is not null)
                holding.Toggle(heldRow);
            heldRow = Everything(holding).FirstOrDefault(r => r.Key == heldRow?.Key);
            bool heldFromCopy = heldRow is not null && heldRow.Files.All(f => f.StartsWith(heldCopies, StringComparison.OrdinalIgnoreCase));
            // Its file is put back as a new one, so this test can open it for itself alone before the list is read again.
            File.Move(heldOriginal, heldOriginal + ".aside", true);
            File.Copy(heldOriginal + ".aside", heldOriginal, true);
            SessionSnapshot whileOpen;
            using (new FileStream(heldOriginal, FileMode.Open, FileAccess.Read, FileShare.None))
            {
                holding.ReloadKeys();
                WaitUntilIdle(holding);
                whileOpen = holding.Snapshot();
            }
            holding.ReloadKeys();
            WaitUntilIdle(holding);
            var heldBack = Everything(holding).FirstOrDefault(r => r.Key == heldRow?.Key);
            Report("ticks stay yours: a game listed as its copy, whose original another program has open, keeps the list yours and its tick given by hand",
                heldFromCopy && whileOpen is { EverythingCount: 0, TicksYours: true } && heldBack is not null && heldBack.Selected == heldRow!.Selected
                && heldBack.ChosenByHand && holding.Snapshot().TicksYours,
                $"from the copy {heldFromCopy}, {whileOpen.EverythingCount} listed while open, yours {whileOpen.TicksYours}; "
                + $"{(heldBack is null ? "not back" : $"back {(heldBack.Selected ? "ticked" : "unticked")}, by hand {heldBack.ChosenByHand}")}, was {(heldRow?.Selected == true ? "ticked" : "unticked")}");
            Close(holding);

            // A game whose "not found" line the person took off doesn't keep an emptied list theirs, though a damaged file beside it is missing too.
            string onF = Path.Combine(folder, "on F"), onFAside = Path.Combine(folder, "on F aside"), onC = Path.Combine(folder, "on C");
            foreach (string each in new[] { onF, onFAside, onC })
                Directory.CreateDirectory(each);
            string fGame = Path.Combine(onF, Path.GetFileName(sharedBase)), fDamaged = Path.Combine(onF, "X [0100ABCD00000000][v0].nsp");
            File.Copy(sharedBase, fGame, true);
            File.WriteAllBytes(fDamaged, new byte[64 << 10]);
            File.Copy(repeatsBase, Path.Combine(onC, Path.GetFileName(repeatsBase)), true);
            var stale = Open([onF, onC], "--minsaving=Off", "--measure=0", $"--nspdir={Path.Combine(folder, "stale out")}");
            if (Everything(stale).FirstOrDefault(r => r.Files.Any(f => f.StartsWith(onC, StringComparison.OrdinalIgnoreCase))) is { } cRow)
                stale.Toggle(cRow);
            foreach (string moving in new[] { fGame, fDamaged })
                File.Move(moving, Path.Combine(onFAside, Path.GetFileName(moving)), true);
            stale.ReloadKeys();
            WaitUntilIdle(stale);
            var fIssue = stale.Snapshot().Issues.FirstOrDefault(i => i.Paths.Any(p => string.Equals(p, fGame, StringComparison.OrdinalIgnoreCase)));
            if (fIssue is not null)
            {
                stale.Remove(fIssue);
                WaitUntilIdle(stale);
            }
            for (int i = 0; i < 10 && Everything(stale) is [var row, ..]; i++)
            {
                stale.Remove(row);
                WaitUntilIdle(stale);
            }
            var staleLeft = stale.Snapshot();
            Report("ticks stay yours: a game whose missing file was taken off doesn't keep an emptied list yours, with a damaged file missing beside it",
                fIssue is not null && staleLeft is { EverythingCount: 0, TicksYours: false },
                $"its line found {fIssue is not null}, {staleLeft.EverythingCount} left, {staleLeft.Issues.Length} issues, yours {staleLeft.TicksYours}");
            Close(stale);

            // Removed one at a time, games listed as their copies go, originals and all, and the emptied list hands ticking back.
            string bothOriginals = Path.Combine(folder, "both originals"), bothCopies = Path.Combine(folder, "both copies");
            Directory.CreateDirectory(bothOriginals);
            Directory.CreateDirectory(bothCopies);
            File.Copy(sharedBase, Path.Combine(bothOriginals, Path.GetFileName(sharedBase)), true);
            File.Copy(repeatsBase, Path.Combine(bothOriginals, Path.GetFileName(repeatsBase)), true);
            var removing = Open([bothOriginals], "--minsaving=Off", "--measure=0", $"--nspdir={bothCopies}");
            foreach (var toTick in removing.Snapshot().Rows.Where(r => !r.Selected).ToList())
                removing.Toggle(toTick);
            removing.Compress();
            WaitUntilIdle(removing);
            removing.BackToList();
            if (Everything(removing).FirstOrDefault() is { } removingFirst)
                removing.Toggle(removingFirst);
            bool removingYours = removing.Snapshot().TicksYours;
            int removed = 0;
            for (int i = 0; i < 6 && Everything(removing) is [var row, ..]; i++)
            {
                removing.Remove(row);
                WaitUntilIdle(removing);
                removed++;
            }
            var removingLeft = removing.Snapshot();
            Report("ticks stay yours: games listed as their copies, removed one at a time, leave the list empty, and it hands ticking back",
                removingYours && removed == 2 && removingLeft is { EverythingCount: 0, TicksYours: false },
                $"yours at first {removingYours}, {removed} removals, {removingLeft.EverythingCount} left, yours {removingLeft.TicksYours}");
            Close(removing);

            // With NSPs saved beside the files they're made from, a folder holding a game and its copy lists both files, and the game is listed
            // as its copy. Removed once, it's off the list, original and all, and removing the rest leaves it empty, handing ticking back. The same
            // with Remove ticked.
            foreach (bool byTick in new[] { false, true })
            {
                string beside = Path.Combine(folder, byTick ? "beside, by tick" : "beside");
                Directory.CreateDirectory(beside);
                File.Copy(sharedBase, Path.Combine(beside, Path.GetFileName(sharedBase)), true);
                File.Copy(repeatsBase, Path.Combine(beside, Path.GetFileName(repeatsBase)), true);
                Ui.Sink = new QuietSink();
                using (var set = TitleSet.Load([Path.Combine(beside, Path.GetFileName(sharedBase))], s_keyset!))
                    new TitleConverter(Options.Parse(["--nspdir", beside]), s_keyset!).Run(set.Jobs[0], set);
                var besideList = Open([beside], "--minsaving=Off", "--measure=0", "--nspdir=");
                var copyListed = Everything(besideList).FirstOrDefault(r => r.Files.Any(f => Path.GetFileName(f) != Path.GetFileName(sharedBase)
                    && f.StartsWith(beside, StringComparison.OrdinalIgnoreCase)) && r.Name.Contains("Shared Pieces"));
                var other = Everything(besideList).FirstOrDefault(r => r.Key != copyListed?.Key);
                // Ticked by hand: only the game listed as its copy for Remove ticked, and the other game either way, to make the ticks yours.
                if (copyListed is not null && byTick)
                {
                    if (copyListed.Selected)
                        besideList.Toggle(copyListed);
                    besideList.Toggle(Everything(besideList).First(r => r.Key == copyListed.Key));
                }
                if (other is not null && (other.Selected || !byTick))
                    besideList.Toggle(Everything(besideList).First(r => r.Key == other.Key));
                bool besideYours = besideList.Snapshot().TicksYours;
                if (byTick)
                    besideList.RemoveTicked();
                else if (copyListed is not null)
                    besideList.Remove(copyListed);
                WaitUntilIdle(besideList);
                bool besideGone = copyListed is not null && Everything(besideList).All(r => r.Key != copyListed.Key);
                for (int i = 0; i < 6 && Everything(besideList) is [var row, ..]; i++)
                {
                    besideList.Remove(row);
                    WaitUntilIdle(besideList);
                }
                var besideLeft = besideList.Snapshot();
                Report($"ticks stay yours: a game listed as its copy beside its original, removed {(byTick ? "with Remove ticked" : "once")}, is off the list, and the emptied list hands ticking back",
                    copyListed is not null && besideYours && besideGone && besideLeft is { EverythingCount: 0, TicksYours: false },
                    $"listed as its copy {copyListed is not null}, yours {besideYours}, gone after one removal {besideGone}; {besideLeft.EverythingCount} left, yours {besideLeft.TicksYours}");
                Close(besideList);
            }

            // A game whose ticket is missing can't be done, so it loses its tick. Once the keys are read again and can open it, here as its ticket
            // is back, it's to do again with the tick it had, which here was the person's.
            string? patchBase = s_inputs.FirstOrDefault(p => Path.GetFileName(p) == "base.nsp");
            string? patchUpdate = s_inputs.FirstOrDefault(p => Path.GetFileName(p) == "update.nsp");
            if (patchBase is not null && patchUpdate is not null)
            {
                string ticketFolder = Path.Combine(folder, "ticket");
                Directory.CreateDirectory(ticketFolder);
                File.Copy(patchBase, Path.Combine(ticketFolder, "base.nsp"), true);
                string noTicket = Path.Combine(ticketFolder, "update.nsp");
                File.WriteAllBytes(noTicket, WithoutTickets(File.ReadAllBytes(patchUpdate)));
                var ticket = Open([ticketFolder], "--minsaving=Off");
                TitleRow? Patched() => Everything(ticket).FirstOrDefault(r => r.Files.Any(f => Path.GetFileName(f) == "update.nsp"));
                // In plain words, as a failure here names the title's rights.
                string Says(TitleRow? row) => row is null ? "no row"
                    : $"{row.State}, {(row.Selected ? "ticked" : "unticked")}, {(row.Failure is { } failure ? Help.PlainReason(failure, null) : "")}";
                if (Patched() is { } patched)
                {
                    ticket.Toggle(patched);
                    ticket.Toggle(patched);
                }
                ticket.Analyze();
                WaitUntilIdle(ticket);
                var lost = Patched();
                Report("ticks stay yours: a ticked game whose ticket is missing loses its tick", lost is { State: RowState.Failed, Selected: false }
                    && Help.PlainReason(lost.Failure ?? "", null) == "This game's ticket is missing.", Says(lost));
                File.Copy(patchUpdate, noTicket, true);
                ticket.ReloadKeys();
                WaitUntilIdle(ticket);
                var reopened = Patched();
                Report("and once the keys are read again and open it, it's ticked and to do again", reopened is { State: RowState.Ready, Selected: true, Failure: null }, Says(reopened));
                ticket.Analyze();
                WaitUntilIdle(ticket);
                reopened = Patched();
                Report("and analyzed, it says what it saves, still ticked", reopened is { State: RowState.Ready, Selected: true, Estimate: not null }, Says(reopened));
                Close(ticket);
            }
            else
            {
                Console.WriteLine("skipped: a game whose ticket is missing, as the patch test's base.nsp and update.nsp aren't among the games");
            }

            // A game found damaged can't be done, so it loses its tick, whoever gave it.
            string damaged = Path.Combine(folder, "damaged", "Damaged.nsp");
            Directory.CreateDirectory(Path.GetDirectoryName(damaged)!);
            File.Copy(s_inputs[0], damaged, true);
            using (var file = File.Open(damaged, FileMode.Open, FileAccess.ReadWrite))
            {
                var noise = new byte[1 << 16];
                new Random(7).NextBytes(noise);
                foreach (double at in new[] { 0.3, 0.5, 0.7 })
                {
                    file.Position = (long)(file.Length * at);
                    file.Write(noise);
                }
            }
            var checking = Open([damaged], "--minsaving=Off");
            bool checkedIt = checking.Check();
            WaitUntilIdle(checking);
            var result = checking.Snapshot().Rows.FirstOrDefault();
            Report("ticks stay yours: a ticked game found damaged loses its tick", checkedIt && result is { State: RowState.Failed, Selected: false }
                && Help.PlainReason(result.Failure ?? "", null).StartsWith("Damaged", StringComparison.Ordinal),
                result is null ? $"checked {checkedIt}, no row" : $"{result.State}, {(result.Selected ? "ticked" : "unticked")}, {result.Failure}");
            // Back on the list, it still says why, and changing a setting doesn't tick it again.
            checking.BackToList();
            Set(checking, "--minsaving", "10%");
            var listed = checking.Snapshot().Rows.FirstOrDefault();
            Report("and back on the list it still says why, and a setting changed doesn't tick it again", listed is { State: RowState.Failed, Selected: false },
                listed is null ? "no row" : $"{listed.State}, {(listed.Selected ? "ticked" : "unticked")}, {listed.Failure}");
            Close(checking);

            // A game ticked by hand whose DLC can't go into its file as the disk it's on stops giving it, as a drive pulled out does, isn't
            // damaged: it keeps its tick for Compress to try again. One whose DLC is found damaged loses it, and Game and DLC in one file turned
            // off, as its row says to, makes it to do again, with its tick back.
            string? patchDlc = s_inputs.FirstOrDefault(p => Path.GetFileName(p) == "dlc.nsp");
            string? dlcBase = s_inputs.FirstOrDefault(p => Path.GetFileName(p) == "base.nsp");
            if (dlcBase is not null && patchDlc is not null)
            {
                var withDlc = Open([dlcBase, patchDlc], "--minsaving=Off", "--measure=0");
                TitleRow? Game() => Everything(withDlc).FirstOrDefault();
                string DlcSaid(TitleRow? row) => row is null ? "no row"
                    : $"{Everything(withDlc).Length} rows; {row.State}, {(row.Selected ? "ticked" : "unticked")}, {(row.Failure is { } failure ? Help.PlainReason(failure, null) : "")}";
                if (Game() is { } given)
                {
                    withDlc.Toggle(given);
                    withDlc.Toggle(Game()!);
                }
                TitleRow? Compressed(string problem)
                {
                    Environment.SetEnvironmentVariable("HACBREWPACKLZ_TEST_PROBLEM", problem);
                    withDlc.Compress();
                    WaitUntilIdle(withDlc);
                    Environment.SetEnvironmentVariable("HACBREWPACKLZ_TEST_PROBLEM", null);
                    withDlc.BackToList();
                    return Game();
                }
                var unreadable = Compressed("dlc unreadable");
                Report("ticks stay yours: a game whose DLC its disk stopped giving keeps its tick", unreadable is { State: RowState.Failed, Selected: true, ChosenByHand: true }
                    && (unreadable.Failure ?? "").StartsWith("Its DLC", StringComparison.Ordinal), DlcSaid(unreadable));
                var damagedDlc = Compressed("dlc damaged");
                Report("and one whose DLC is found damaged loses it, saying to turn off Game and DLC in one file", damagedDlc is { State: RowState.Failed, Selected: false }
                    && Help.PlainReason(damagedDlc.Failure ?? "", null).StartsWith("A DLC is damaged", StringComparison.Ordinal), DlcSaid(damagedDlc));
                Set(withDlc, "--separatedlc", "1");
                WaitUntilIdle(withDlc);
                var apart = Game();
                Report("and with that turned off, it's to do again, with its tick back", apart is { State: RowState.Ready, Selected: true, Failure: null }, DlcSaid(apart));
                Close(withDlc);
            }
            else
            {
                Console.WriteLine("skipped: a game whose DLC fails, as the patch test's base.nsp and dlc.nsp aren't among the games");
            }

            // A game folder ticked on a list that's the person's stays ticked when a newer copy of it is added, which is then the one listed.
            string? folderGame = s_inputs.FirstOrDefault(p => Path.GetFileName(p) == "0100abcd56780000.nsp");
            if (folderGame is not null)
            {
                string folders = Path.Combine(folder, "folders");
                if (Directory.Exists(folders))
                    Directory.Delete(folders, true);
                Directory.CreateDirectory(folders);
                Ui.Sink = new QuietSink();
                string older;
                using (var set = TitleSet.Load([folderGame], s_keyset!))
                    older = new TitleExtractor(Options.Parse(["--outdir", folders])).Run(set.Jobs[0], set).path;
                string newer = Path.Combine(folders, "Newer copy [v65536]");
                foreach (string file in Directory.GetFiles(older, "*", SearchOption.AllDirectories))
                {
                    string to = Path.Combine(newer, Path.GetRelativePath(older, file));
                    Directory.CreateDirectory(Path.GetDirectoryName(to)!);
                    File.Copy(file, to, true);
                }
                var newerCopy = Open([older, dlcBase ?? s_inputs[0]], "--minsaving=Off", "--measure=0");
                TitleRow? FolderRow() => Everything(newerCopy).FirstOrDefault(r => r.IsFolder);
                var other = Everything(newerCopy).FirstOrDefault(r => !r.IsFolder);
                if (other is not null)
                    newerCopy.Toggle(other);
                bool tickedBefore = FolderRow() is { Selected: true } && newerCopy.Snapshot().TicksYours;
                newerCopy.AddInputs([newer]);
                WaitUntilIdle(newerCopy);
                var now = FolderRow();
                Report("ticks stay yours: a game folder ticked on a list that's yours stays ticked once a newer copy of it is the one listed",
                    tickedBefore && now is { Selected: true } && now.Files.Any(f => Path.GetFullPath(f) == Path.GetFullPath(newer)),
                    $"ticked before {tickedBefore}; {(now is null ? "no folder row" : $"{(now.Selected ? "ticked" : "unticked")}, {string.Join(", ", now.Files.Select(Path.GetFileName))}")}");
                Close(newerCopy);
            }

            // A compressed copy without its original is under Done, unticked, and nobody has analyzed it: a setting changed doesn't tick it. Ticked
            // by hand there, analyzing To do again, Untick all on To do and the keys not working for a while all leave its tick alone, and the
            // same goes for a game unticked by hand.
            var repeats = s_inputs.Where(p => Path.GetFileName(p).StartsWith("Repeats Test", StringComparison.Ordinal)).ToArray();
            var shared = s_inputs.Where(p => Path.GetFileName(p).StartsWith("Shared Pieces Test", StringComparison.Ordinal)).ToList();
            if (repeats.Length == 0 || shared.Count == 0)
            {
                Console.WriteLine("skipped: ticks on a compressed copy, as Repeats Test or Shared Pieces Test isn't among the games");
                return;
            }
            string copies = Path.Combine(folder, "copy");
            Directory.CreateDirectory(copies);
            foreach (string file in shared)
                File.Copy(file, Path.Combine(copies, Path.GetFileName(file)), true);
            Ui.Sink = new QuietSink();
            using (var set = TitleSet.Load(repeats, s_keyset!))
                new TitleConverter(Options.Parse(["--nspdir", copies]), s_keyset!).Run(set.Jobs[0], set);
            var copy = Open([copies], "--minsaving=Off", "--measure=0");
            TitleRow? Copy() => Everything(copy).FirstOrDefault(r => r.IsCompressed);
            string Said(TitleRow? row) => row is null ? "no row" : $"{row.Name} {(row.Selected ? "ticked" : "unticked")}, {row.DetailWithEstimate}";
            var game = Everything(copy).FirstOrDefault(r => !r.IsCompressed);
            Set(copy, "--minsaving", "5%");
            Report("ticks stay yours: a setting changed doesn't tick a compressed copy nobody analyzed", game is not null && Copy() is { Selected: false }, Said(Copy()));
            copy.SetView(GamesShown.Done);
            // Ticked by hand, whatever it was.
            if (Copy() is { } compressedCopy)
                copy.Toggle(compressedCopy);
            if (Copy() is { Selected: false } untickedCopy)
                copy.Toggle(untickedCopy);
            copy.Analyze();
            WaitUntilIdle(copy);
            copy.SetView(GamesShown.ToDo);
            bool analyzedAgain = copy.AnalyzeAgain();
            WaitUntilIdle(copy);
            Report("ticks stay yours: analyzing To do again leaves a game ticked under Done as it was", analyzedAgain && Copy() is { Selected: true, Estimate: not null },
                $"analyzed again {analyzedAgain}; {Said(Copy())}");
            copy.SelectAll(false);
            Report("ticks stay yours: Untick all on To do leaves a tick under Done", Copy() is { Selected: true }, Said(Copy()));
            string keysWere = copy.Settings.Get("--keyset");
            copy.Settings.Set("--keyset", Path.Combine(folder, "no such prod.keys"));
            copy.Settings.Save();
            copy.ReloadKeys();
            WaitUntilIdle(copy);
            bool gone = copy.Snapshot() is { KeyProblem: not null, EverythingCount: 0 };
            copy.Settings.Set("--keyset", keysWere);
            copy.Settings.Save();
            copy.ReloadKeys();
            WaitUntilIdle(copy);
            var gameBack = Everything(copy).FirstOrDefault(r => r.Key == game?.Key);
            Report("ticks stay yours: games off the list while the keys don't work come back ticked as they were",
                gone && Copy() is { Selected: true } && gameBack is { Selected: false }, $"gone {gone}; {Said(Copy())}; {Said(gameBack)}");
            Close(copy);
        }
        finally
        {
            Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", settings);
        }
    }

    /// <summary>
    /// Rename the file: this tool's copy gets the name File names gives it, in its own folder, and the list follows it, ticks and all, as a
    /// fresh session shows. One that has that name isn't offered, and neither is an original. A name another file has gets " (2)", and that file
    /// is left as it was. A file that can't be renamed keeps its name, and its row says why. The same as the Switch (app_test's RENAME). Runs in
    /// sessions and settings of its own, on copies it makes.
    /// </summary>
    private static void CheckRename(string keys, string settings)
    {
        string? inputs = Environment.GetEnvironmentVariable("HBP_TEST_DLC_INPUTS");
        if (string.IsNullOrEmpty(inputs))
        {
            Console.WriteLine("skipped: renaming copies, as HBP_TEST_DLC_INPUTS isn't set");
            return;
        }
        string folder = Path.Combine(s_work, "rename");
        string own = Path.Combine(folder, "settings.txt");
        Directory.CreateDirectory(folder);
        Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", own);
        File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=Off"]);
        try
        {
            Session Open(string games)
            {
                var session = new Session();
                Ui.Sink = session;
                session.AddInputs([games]);
                WaitUntilIdle(session);
                session.SetView(GamesShown.Everything);
                return session;
            }
            void Close(Session session)
            {
                session.Dispose();
                Ui.Token = CancellationToken.None;
            }
            // A copy made here, as converting names it, then given a name of someone's choosing.
            string MadeAs(string games, string name)
            {
                Directory.CreateDirectory(games);
                Ui.Sink = new QuietSink();
                string made;
                using (var set = TitleSet.Load([Path.Combine(inputs, "base.nsp")], s_keyset!))
                    made = new TitleConverter(Options.Parse(["--nspdir", games]), s_keyset!).Run(set.Jobs[0], set).path;
                File.Move(made, Path.Combine(games, name));
                return Path.GetFileName(made);
            }
            string Names(string games) => string.Join(", ", Directory.GetFiles(games).Select(Path.GetFileName).Order());

            // An original game isn't offered: it isn't this tool's to rename.
            var original = new Session();
            Ui.Sink = original;
            original.AddInputs([Path.Combine(inputs, "base.nsp")]);
            WaitUntilIdle(original);
            original.SetView(GamesShown.Everything);
            var originalRow = original.Snapshot().Rows.FirstOrDefault();
            Report("an original isn't offered for renaming", originalRow is not null && original.RenamePlan(originalRow.Key).Count == 0 && original.RenamePlan().Count == 0,
                originalRow is null ? "no row" : string.Join("; ", original.RenamePlan(originalRow.Key)));
            Close(original);

            // A copy named by hand: renamed to the name File names gives it, still ticked by hand, and then it isn't offered again. A copy found in
            // a folder starts unticked, so the tick is one that was kept.
            string games = Path.Combine(folder, "games");
            string expected = MadeAs(games, "Copy named by hand.nsp");
            var session = Open(games);
            var row = session.Snapshot().Rows.FirstOrDefault();
            var plan = row is null ? [] : session.RenamePlan(row.Key);
            Report("Rename the file offers a copy the name File names gives it, in its own folder",
                plan.Count == 1 && Path.GetFileName(plan[0].From) == "Copy named by hand.nsp" && plan[0].To == Path.Combine(games, expected),
                string.Join("; ", plan) + $"; expected {expected}");
            // With the options unreadable, a name still has every part, as File names starts.
            session.Settings.Set("--level", "not a level");
            var unread = row is null ? [] : session.RenamePlan(row.Key);
            session.Settings.Set("--level", "");
            Report("with the options unreadable, Rename the file still gives a name with every part", unread.Count == 1 && unread[0].To == Path.Combine(games, expected),
                string.Join("; ", unread) + $"; expected {expected}");
            if (row is not null && !row.Selected)
                session.Toggle(row);
            bool renamed = row is not null && session.Rename(row.Key);
            WaitUntilIdle(session);
            var after = session.Snapshot().Rows.FirstOrDefault(r => r.Key == row?.Key);
            Report("it renames the copy to that name, and the list follows it, ticked as it was",
                renamed && Names(games) == expected && after is { Selected: true } && after.Files.All(f => Path.GetFileName(f) == expected),
                $"renamed {renamed}; {Names(games)}; {(after is null ? "no row" : $"{(after.Selected ? "ticked" : "unticked")}, {string.Join(", ", after.Files.Select(Path.GetFileName))}")}");
            Report("and then it isn't offered again", after is not null && session.RenamePlan(after.Key).Count == 0 && session.RenamePlan().Count == 0,
                after is null ? "no row" : string.Join("; ", session.RenamePlan(after.Key)));
            var shown = session.Snapshot();
            Close(session);
            var fresh = Open(games);
            var again = fresh.Snapshot();
            Close(fresh);
            Report("after renaming, a fresh session shows the same", again.Rows.Length == shown.Rows.Length
                && again.Rows.Zip(shown.Rows).All(p => p.First.Key == p.Second.Key && p.First.Detail == p.Second.Detail && p.First.IsCompressed == p.Second.IsCompressed
                    && p.First.Files.SequenceEqual(p.Second.Files, StringComparer.OrdinalIgnoreCase)),
                string.Join(" | ", shown.Rows.Select(r => $"{r.Name}: {r.Detail}, {string.Join(", ", r.Files.Select(Path.GetFileName))}")) + " / "
                + string.Join(" | ", again.Rows.Select(r => $"{r.Name}: {r.Detail}, {string.Join(", ", r.Files.Select(Path.GetFileName))}")));

            // The name it gets is taken: it gets " (2)", and the file that has it stays as it was. Held open by another program, it can't be
            // renamed: it keeps its name, and its row says why, until it's free.
            string taken = Path.Combine(folder, "taken");
            MadeAs(taken, "Copy named by hand.nsp");
            File.WriteAllText(Path.Combine(taken, expected), "somebody else's file");
            string second = Path.GetFileNameWithoutExtension(expected) + " (2).nsp";
            session = Open(taken);
            row = session.Snapshot().Rows.FirstOrDefault(r => !r.IsFolder);
            plan = row is null ? [] : session.RenamePlan(row.Key);
            Report("a name another file has is offered with (2)", plan.Count == 1 && Path.GetFileName(plan[0].To) == second, string.Join("; ", plan));
            using (File.Open(Path.Combine(taken, "Copy named by hand.nsp"), FileMode.Open, FileAccess.Read, FileShare.Read))
            {
                if (row is not null)
                    session.Rename(row.Key);
                WaitUntilIdle(session);
            }
            var failed = session.Snapshot().Rows.FirstOrDefault(r => r.Key == row?.Key);
            // The list says why in a few plain words, with the error itself behind the info button.
            string plain = failed?.Failure is { } failure ? Help.PlainReason(failure, "The info button says what.") : "";
            Report("a file another program has open can't be renamed: it keeps its name, and its row says to close it and try again",
                File.Exists(Path.Combine(taken, "Copy named by hand.nsp")) && failed is { State: RowState.Failed } && plain == "It's open in another program. Close it, then try again.",
                $"{Names(taken)}; {failed?.State} {failed?.Failure}; says \"{plain}\"");
            bool renamedAgain = row is not null && session.Rename(row.Key);
            WaitUntilIdle(session);
            var done = session.Snapshot().Rows.FirstOrDefault(r => r.Key == row?.Key);
            Report("once it's free, it's renamed with (2), the file that had the name is untouched, and the row no longer says it failed",
                renamedAgain && Names(taken) == string.Join(", ", new[] { expected, second }.Order()) && File.ReadAllText(Path.Combine(taken, expected)) == "somebody else's file"
                && done is { State: not RowState.Failed, Failure: null },
                $"renamed {renamedAgain}; {Names(taken)}; {done?.State} {done?.Failure}");
            Report("and then it isn't offered again", row is not null && session.RenamePlan(row.Key).Count == 0, row is null ? "no row" : string.Join("; ", session.RenamePlan(row.Key)));
            Close(session);

            // A copy in a file of another kind, here an NSZ, keeps its name, as the names File names gives are NSPs'.
            string packed = Path.Combine(folder, "packed");
            MadeAs(packed, "Copy named by hand.nsz");
            session = Open(packed);
            row = session.Snapshot().Rows.FirstOrDefault();
            Report("a copy in an NSZ isn't offered for renaming", row is not null && session.RenamePlan(row.Key).Count == 0 && session.RenamePlan().Count == 0,
                row is null ? "no row" : string.Join("; ", session.RenamePlan(row.Key)));
            Close(session);

            // Two games of the same name, each this tool's copy, built from one game's folders under two title IDs, both ticked, with the title ID
            // left out of names: Rename ticked gives each a name of its own, the second with (2), and writes over neither.
            string twins = Path.Combine(folder, "twins");
            Directory.CreateDirectory(twins);
            Ui.Sink = new QuietSink();
            string extracted;
            using (var set = TitleSet.Load([Path.Combine(inputs, "base.nsp")], s_keyset!))
                extracted = new TitleExtractor(Options.Parse(["--outdir", Path.Combine(folder, "twins extracted")])).Run(set.Jobs[0], set).path;
            var game = GameFolder.Open(extracted);
            ulong[] ids = [0x0100ABCD12350000, 0x0100ABCD12360000];
            for (int i = 0; i < ids.Length; i++)
            {
                var build = game.BuildOptions(Options.Parse([]));
                build.TitleId = ids[i];
                build.TitleName = "Same Name";
                build.OutputPath = Path.Combine(twins, $"Twin {i + 1}.nsp");
                new Builder(build, s_keyset!).Run();
            }
            File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", "--minsaving=Off", "--noidinname=1"]);
            session = Open(twins);
            foreach (var twin in session.Snapshot().Rows.Where(r => !r.Selected))
                session.Toggle(twin);
            var both = session.RenamePlan();
            bool renamedBoth = session.Rename();
            WaitUntilIdle(session);
            string[] after2 = Directory.GetFiles(twins).Select(Path.GetFileName).OfType<string>().ToArray();
            var held = new HashSet<ulong>();
            foreach (string file in Directory.GetFiles(twins))
            {
                using var opened = TitleSet.OpenOnly([file], s_keyset!);
                held.UnionWith(opened.Summarize().Select(t => t.TitleId));
            }
            Report("Rename ticked gives two games of the same name a name each, the second with (2), and writes over neither",
                both.Count == 2 && renamedBoth && after2.Length == 2 && after2.ToHashSet().SetEquals(["Same Name [v0][LZ4].nsp", "Same Name [v0][LZ4] (2).nsp"])
                && held.SetEquals(ids),
                $"planned {string.Join("; ", both.Select(p => $"{Path.GetFileName(p.From)} to {Path.GetFileName(p.To)}"))}; renamed {renamedBoth}; {string.Join(", ", after2)}; "
                + string.Join(", ", held.Select(id => $"{id:X16}")));
            Close(session);
        }
        finally
        {
            Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", settings);
        }
    }

    /// <summary>
    /// A game made one with its update keeps only the parts of the original game that update reads, and a later update can read others, as
    /// Orange Season 1.0.5 did over its 1.0.4 copy (2026-12-01). A job that makes games one with their updates says so once, from its start
    /// and after it, however many such games it has, and a job with none says nothing about it. A copy with its update in it, given with a
    /// newer update that reads parts of the original the first one replaced, says on the list to give the original game along with it.
    /// </summary>
    private static void CheckOriginalNeeded(string keys)
    {
        string? inputs = Environment.GetEnvironmentVariable("HBP_TEST_DLC_INPUTS");
        string[] pairs = s_inputs.Where(p => Path.GetFileName(p).StartsWith("Shared Pieces Test", StringComparison.Ordinal)
            || Path.GetFileName(p).StartsWith("Repeats Test", StringComparison.Ordinal)).ToArray();
        if (string.IsNullOrEmpty(inputs) || pairs.Length != 4)
        {
            Console.WriteLine("skipped: what's said about the original game, as it needs HBP_TEST_DLC_INPUTS and the Shared Pieces and Repeats games");
            return;
        }
        string folder = Path.Combine(s_work, "original");
        string own = Path.Combine(folder, "settings.txt");
        Directory.CreateDirectory(folder);
        string previous = Environment.GetEnvironmentVariable("HACBREWPACKLZ_SETTINGS")!;
        Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", own);
        try
        {
            Session Listed(string[] given, string output)
            {
                File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", $"--nspdir={Path.Combine(folder, output)}", "--minsaving=Off"]);
                var session = new Session();
                Ui.Sink = session;
                session.AddInputs(given);
                WaitUntilIdle(session);
                return session;
            }
            void Close(Session session)
            {
                session.Dispose();
                Ui.Token = CancellationToken.None;
            }
            int Times(string[] said) => said.Count(s => s == OriginalNote);
            string alone = Path.Combine(inputs, "base.nsp");

            // Two games with their updates and one without, in one job: said once, as it starts and once it's over.
            var session = Listed([alone, .. pairs], "out");
            session.SelectAll(true);
            var rows = Everything(session);
            bool started = session.Compress();
            var running = session.Snapshot().Job;
            WaitUntilIdle(session);
            var over = session.Snapshot().Job;
            string Said(JobSnapshot? job) => job is null ? "no job" : $"{(job.Running ? "running" : "over")}, {job.Games}: {string.Join(" / ", job.Said)}";
            Report("a job making two games one with their updates says once, as it starts, that a later update may need the original game",
                started && rows.Count(r => r.HasUpdate && r.Selected) == 2 && rows.Count(r => r.Selected) == 3 && running is { Running: true } && Times(running.Said) == 1,
                $"{rows.Length} rows, {rows.Count(r => r.HasUpdate && r.Selected)} ticked with their update; {Said(running)}");
            Report("and still once it's over, first", over is { Running: false, Done: 3 } && Times(over.Said) == 1 && over.Said[0] == OriginalNote, Said(over));
            Close(session);

            // The game without its update by itself: nothing about the original game.
            session = Listed([alone], "out alone");
            var only = Everything(session).FirstOrDefault();
            started = only is not null && session.Compress(only.Key);
            running = session.Snapshot().Job;
            WaitUntilIdle(session);
            over = session.Snapshot().Job;
            Report("a job with no game made one with its update says nothing about the original game",
                started && only is { HasUpdate: false } && running is not null && over is { Done: 1 }
                && !running.Said.Concat(over.Said).Any(s => s.Contains("original game", StringComparison.Ordinal)), $"{Said(running)}; {Said(over)}");
            Close(session);

            // The game first, and its update added to the list after: the game's row has its update, and the job says so as it starts.
            session = Listed([alone], "out later");
            session.AddInputs([Path.Combine(inputs, "update.nsp")]);
            WaitUntilIdle(session);
            var listed = Everything(session);
            var later = listed.FirstOrDefault();
            started = later is not null && session.Compress(later.Key);
            running = session.Snapshot().Job;
            WaitUntilIdle(session);
            Report("a game given first, with its update added to the list after, says as the job starts that a later update may need the original game",
                started && listed.Length == 1 && later is { HasUpdate: true } && running is { Running: true } && Times(running.Said) == 1,
                $"{listed.Length} rows, with its update: {later?.HasUpdate}; {Said(running)}");
            Close(session);

            // A copy with its update in it, as Orange Season 1.0.4's was, and a newer update that reads parts of the original the first one replaced.
            string copyFolder = Path.Combine(folder, "copy");
            Ui.Sink = new QuietSink();
            using (var set = TitleSet.Load([alone, Path.Combine(inputs, "update.nsp")], s_keyset!))
                new TitleConverter(Options.Parse(["--nspdir", copyFolder]), s_keyset!).Run(set.Jobs[0], set);
            string copy = Directory.GetFiles(copyFolder, "*.nsp").Single();
            session = Listed([copy, Path.Combine(inputs, "update_same_v2.nsp")], "out copy");
            var snapshot = session.Snapshot();
            var issue = snapshot.Issues.FirstOrDefault(i => Path.GetFileName(i.Path) == "update_same_v2.nsp");
            string line = issue is null ? "not on the list" : Help.IssueLine(issue);
            Report("a newer update that needs the original game says on the list, in a few words, to add the original game's file",
                line == "'update_same_v2.nsp' needs the original game: add its file.", line);
            Report("and in full, behind it, to give the original game along with it",
                issue is not null && issue.Message.EndsWith("doesn't have. Give the original game along with it, and they're compressed together", StringComparison.Ordinal)
                && issue.Message.Contains("needs parts of the original game that the compressed game", StringComparison.Ordinal),
                string.Join(" / ", snapshot.Issues.Select(i => i.Message)));
            Close(session);
        }
        finally
        {
            Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", previous);
        }
    }

    private static void CheckCompressedAgain(string keys, string settings)
    {
        string? inputs = Environment.GetEnvironmentVariable("HBP_TEST_DLC_INPUTS");
        if (string.IsNullOrEmpty(inputs))
        {
            Console.WriteLine("skipped: compressed games made again, as HBP_TEST_DLC_INPUTS isn't set");
            return;
        }
        string folder = Path.Combine(s_work, "again");
        string own = Path.Combine(folder, "settings.txt");
        Directory.CreateDirectory(folder);
        Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", own);
        try
        {
            // A copy as a version would have made it, its mark saying so.
            string Copy(string name, string[] given, string? madeBy, params string[] more)
            {
                string output = Path.Combine(folder, name);
                Ui.Sink = new QuietSink();
                Environment.SetEnvironmentVariable("HBP_TEST_MADE_BY", madeBy);
                try
                {
                    using var set = TitleSet.Load(given, s_keyset!);
                    new TitleConverter(Options.Parse(["--nspdir", output, .. more]), s_keyset!).Run(set.Jobs[0], set);
                }
                finally
                {
                    Environment.SetEnvironmentVariable("HBP_TEST_MADE_BY", null);
                }
                return output;
            }
            // The list of what's in a folder, analyzed first if asked, with its first row, what's under Done, and the session kept for more.
            string nsp = Path.Combine(folder, "out");
            Session Listed(string given, bool analyze, out TitleRow? row, out SessionSnapshot done, params string[] more)
            {
                File.WriteAllLines(own, ["welcomed=1", $"--keyset={keys}", "--noautoupdate=1", $"--nspdir={nsp}", .. more]);
                var session = new Session();
                Ui.Sink = session;
                session.AddInputs([given]);
                WaitUntilIdle(session);
                if (analyze)
                {
                    session.Analyze();
                    WaitUntilIdle(session);
                }
                row = Everything(session).FirstOrDefault();
                session.SetView(GamesShown.Done);
                done = session.Snapshot();
                session.SetView(GamesShown.Everything);
                return session;
            }
            void Close(Session session)
            {
                session.Dispose();
                Ui.Token = CancellationToken.None;
            }
            string Said(TitleRow? r) => r is null ? "no row" : $"\"{r.DetailWithEstimate}\", {(r.IsCompressed ? "" : "not ")}compressed, {(r.Selected ? "" : "not ")}ticked, "
                + (r.Estimate is not { } e ? "not analyzed" : $"{(e.WasCompressed ? "" : "not ")}compressed before, {e.InputBytes} to {e.OutputBytes}{(e.Measured ? " measured" : "")}");
            string[] game = [Path.Combine(inputs, "base.nsp"), Path.Combine(inputs, "update.nsp")];

            // Made by 1.4.3 at level 1 with 4 KB blocks, it's analyzed, and made again at level 9 with 64 KB blocks it can come out smaller.
            string older = Copy("older", game, "1.4.3", "--level", "1", "--blocksize", "4K");
            nsp = Path.Combine(folder, "older out");
            var olderSession = Listed(older, true, out var olderRow, out var olderDone);
            bool olderToDo = olderDone.Rows.All(r => r.Key != olderRow?.Key);
            Console.WriteLine($"made by an older version, the copy is {(olderToDo ? "to do" : "under Done")}: {Said(olderRow)}");
            Report("a copy made by an older version is analyzed, and listed under To do when it's worth it",
                olderRow is { IsCompressed: false, Estimate: { WasCompressed: true, AlreadyCompressed: false } }
                && (olderToDo ? olderRow.DetailWithEstimate.Contains("smaller if compressed again") && olderRow.Selected
                    : olderRow.BelowMinimum is { } why && (why.StartsWith("nothing to gain") || why.StartsWith("not worth it"))),
                Said(olderRow));
            // Made again, the new copy is found beside the older one the next time, and is what the list goes by: it's done.
            olderSession.Compress();
            WaitUntilIdle(olderSession);
            Close(olderSession);
            Close(Listed(older, false, out var remadeRow, out var remadeDone));
            Report("made again, the new copy is what the list goes by next time, and it's done",
                remadeRow is { IsCompressed: true } && remadeDone.DoneCount == 1 && remadeRow.Files.Any(f => Path.GetDirectoryName(Path.GetFullPath(f)) == Path.GetFullPath(nsp)),
                $"{Said(remadeRow)}: {string.Join(", ", remadeRow?.Files.Select(f => Path.GetRelativePath(folder, f)) ?? [])}");
            nsp = Path.Combine(folder, "out");

            // Made by this version at the level chosen, it's done, and nothing reads it to say so.
            string current = Copy("current", game, null);
            SizeEstimate? first;
            using (var set = TitleSet.Load(Directory.GetFiles(current), s_keyset!))
                first = Analyzer.Estimate(set.Jobs[0], new Options());
            var at9 = Listed(current, true, out var currentRow, out var currentDone);
            // Chosen higher on the list, the level has the same copy analyzed.
            Set(at9, "--level", "12");
            WaitUntilIdle(at9);
            var raised = Everything(at9).FirstOrDefault();
            Close(at9);
            Report("a copy made at the chosen level is Done without being read",
                currentRow is { IsCompressed: true, Estimate: null } && currentDone.DoneCount == 1 && first is { AlreadyCompressed: true, RomFsBytes: 0 },
                $"{Said(currentRow)}, {currentDone.DoneCount} under Done, its estimate {(first?.AlreadyCompressed == true ? "known without reading" : "read")}");
            nsp = Path.Combine(folder, "level 12 out");
            var higher = Listed(current, true, out var higherRow, out _, "--level=12");
            Report("with a higher level chosen, the same copy is analyzed",
                raised is { IsCompressed: false } && higherRow is { IsCompressed: false, Estimate: { WasCompressed: true, AlreadyCompressed: false } },
                $"chosen on the list: {Said(raised)}; chosen before: {Said(higherRow)}");
            // Made again at level 12 by hand, by the same version, the new copy is what the list goes by next time, and it's done.
            higher.Compress(higherRow!.Key);
            WaitUntilIdle(higher);
            Close(higher);
            Close(Listed(current, false, out var againRow, out var againDone, "--level=12"));
            Report("made again at a higher level, that copy is what the list goes by next time, and it's done",
                againRow is { IsCompressed: true } && againDone.DoneCount == 1 && againRow.Files.Any(f => Path.GetDirectoryName(Path.GetFullPath(f)) == Path.GetFullPath(nsp)),
                $"{Said(againRow)}: {string.Join(", ", againRow?.Files.Select(f => Path.GetRelativePath(folder, f)) ?? [])}");
            nsp = Path.Combine(folder, "out");
            // Made at level 12, with level 9 chosen, it's done without being read too, never one that is smaller if compressed again.
            string twelve = Copy("level 12", game, null, "--level", "12");
            Close(Listed(twelve, true, out var twelveRow, out var twelveDone));
            Report("a copy made at a higher level than the one chosen is Done without being read",
                twelveRow is { IsCompressed: true, Estimate: null } && twelveDone.DoneCount == 1 && !twelveRow.DetailWithEstimate.Contains("smaller if compressed again"),
                Said(twelveRow));

            // A copy whose mark names another game, as an edited one's can: the mark says nothing about this game, which is analyzed as any
            // compressed game is, and what it says the game came to isn't taken either.
            Environment.SetEnvironmentVariable("HBP_TEST_MARK_FOR", "0100ABCD56780000");
            string foreign;
            try
            {
                foreign = Copy("another game's mark", game, null);
            }
            finally
            {
                Environment.SetEnvironmentVariable("HBP_TEST_MARK_FOR", null);
            }
            CopyMark? written, taken;
            using (var set = TitleSet.Load(Directory.GetFiles(foreign), s_keyset!))
            {
                written = CopyMark.InControl(set.Jobs[0].Contents.First(c => c.Type == Cnmt.ContentTypeControl).Primary);
                taken = CopyMark.In(set.Jobs[0]);
            }
            long summarized;
            using (var opened = TitleSet.OpenOnly(Directory.GetFiles(foreign), s_keyset!))
                summarized = opened.Summarize().First(t => t.Type == Cnmt.MetaApplication).OriginalBytes;
            Close(Listed(foreign, true, out var foreignRow, out _));
            Report("a copy whose mark names another game is analyzed, and what the mark says isn't taken",
                written is { TitleId: 0x0100ABCD56780000 } && taken is null && summarized == 0 && foreignRow is { IsCompressed: false, Estimate: { AlreadyCompressed: false, WasCompressed: true } },
                $"the mark names {written?.TitleId:X16}, {(taken is null ? "isn't" : "is")} taken, summarized as {summarized} before; {Said(foreignRow)}");

            // A game its developer compressed, as far as its headers say: compressed with a key generation this tool never uses, at level 1
            // with 4 KB blocks so making it again saves something.
            string developer = Path.Combine(folder, "developer");
            Ui.Sink = new QuietSink();
            string extracted;
            using (var set = TitleSet.Load([game[0]], s_keyset!))
                extracted = new TitleExtractor(Options.Parse(["--outdir", Path.Combine(folder, "extracted")])).Run(set.Jobs[0], set).path;
            new Builder(Options.Parse(["--exefsdir", Path.Combine(extracted, "exefs"), "--romfsdir", Path.Combine(extracted, "romfs"), "--logodir", Path.Combine(extracted, "logo"),
                "--controldir", Path.Combine(extracted, "control"), "--keygeneration", "3", "--level", "1", "--blocksize", "4K", "--nosignncasig2", "--nspdir", developer]), s_keyset!).Run();
            string made = Path.Combine(folder, "out");
            // Before it's analyzed, its headers say so: it isn't ticked, saying why, and Compress pressed then makes nothing of it.
            var pressed = Listed(developer, false, out var unanalyzed, out _, "--minsaving=Off");
            pressed.Compress();
            WaitUntilIdle(pressed);
            pressed.BackToList();
            var leftAlone = Everything(pressed).FirstOrDefault();
            Close(pressed);
            bool nothingMade = !Directory.Exists(made) || Directory.GetFiles(made).Length == 0;
            var listed = Listed(developer, true, out var devRow, out _, "--minsaving=Off");
            Console.WriteLine($"compressed by its developer: {Said(devRow)}");
            Report("a game its developer compressed is listed with its updates' note and isn't ticked by itself",
                devRow is { Selected: false, IsCompressed: false, Estimate: { ByMakers: true, WasCompressed: true } } && devRow.DetailWithEstimate.Contains("its updates would then need the original game")
                && unanalyzed is { Selected: false, Estimate: null } && unanalyzed.DetailWithEstimate.Contains("its updates would then need the original game")
                && leftAlone is { Selected: false, State: RowState.Ready } && nothingMade,
                $"{Said(devRow)}; before it was analyzed: {Said(unanalyzed)}; Compress pressed then: {Said(leftAlone)}, {(nothingMade ? "nothing" : "a file")} made");
            // Details say who compressed each, and what making it again comes to, which is where the phone says it.
            DetailsLine? Before(TitleRow? r) => r is null ? null
                : GameDetails.Sections(r, null, null, true).SelectMany(s => s.Lines).FirstOrDefault(l => l.Label == "Compressed before");
            var olderSaid = Before(olderRow);
            var devSaid = Before(devRow);
            Report("Details say who compressed a game before, and what making it again comes to",
                olderSaid is { Value: "By hacBrewPackLZ 1.4.3" } && olderSaid.Note == (olderToDo ? "Smaller if compressed again" : "")
                && devSaid is { Value: "By its developer or another tool", Note: "Its updates would then need the original game" },
                $"older: {olderSaid}; developer's: {devSaid}");
            listed.Toggle(devRow!);
            listed.Compress();
            WaitUntilIdle(listed);
            Close(listed);
            int byHand = Directory.Exists(made) ? Directory.GetFiles(made).Length : 0;
            Report("and ticked by hand, it's made again", byHand == 1, $"{byHand} files made");
            // Describing a file it shares, the PC tells the Switch whether some of a title's game data is compressed, by anyone, as the headers
            // say, so the Switch knows a developer's game before it's analyzed too.
            string[] Described(string file)
            {
                var describer = new SendAnswers(inside => inside == "file" ? file : null, () => s_keyset!);
                var answer = describer.Describe("file");
                for (var clock = System.Diagnostics.Stopwatch.StartNew(); !answer.Ready && clock.Elapsed < TimeSpan.FromMinutes(5); answer = describer.Describe("file"))
                    Thread.Sleep(100);
                string text = answer.Done ? System.Text.Encoding.UTF8.GetString(answer.Data) : "";
                return text.Split('\n').FirstOrDefault(l => l.StartsWith("T\t", StringComparison.Ordinal))?.Split('\t') ?? [];
            }
            var devLine = Described(Directory.GetFiles(developer).Single());
            var plainLine = Described(game[0]);
            Report("the Switch is told a developer's game file has compressed game data, and an original hasn't",
                devLine.Length >= 13 && devLine[10] == "0" && devLine[12] == "1" && plainLine.Length >= 13 && plainLine[12] == "0",
                $"{string.Join(' ', devLine.Take(13))}; {string.Join(' ', plainLine.Take(13))}");

            // A copy made at the chosen level that holds a DLC with game data enough to be compressed again, as make_patch_test.py's dlc_big.nsp
            // has: the DLC follows the copy, so nothing of it is read. The Switch is told it's already compressed, and ticked by hand, it's
            // left out rather than counted as made.
            string withDlc = Path.Combine(folder, "current with DLC");
            string bigDlc = Path.Combine(inputs, "dlc_big.nsp");
            Report("the DLC inputs have make_patch_test.py's dlc_big.nsp", File.Exists(bigDlc), bigDlc);
            Ui.Sink = new QuietSink();
            using (var set = TitleSet.Load([.. game, bigDlc], s_keyset!))
                new TitleConverter(Options.Parse(["--nspdir", withDlc]), s_keyset!).Run(set.Jobs.First(j => j.IsBaseGame), set, set.Jobs.Where(j => !j.IsBaseGame).ToList());
            string withDlcFile = Directory.GetFiles(withDlc).Single();
            ulong application;
            using (var set = TitleSet.Load([withDlcFile], s_keyset!))
                application = set.Jobs.First(j => j.IsBaseGame).ApplicationId;
            var answers = new SendAnswers(inside => inside == "copy" ? withDlcFile : null, () => s_keyset!);
            string request = $"9\t65536\t1\t{application:X16}\ncopy";
            var answer = answers.Estimate(request);
            for (var clock = System.Diagnostics.Stopwatch.StartNew(); !answer.Ready && clock.Elapsed < TimeSpan.FromMinutes(5); answer = answers.Estimate(request))
                Thread.Sleep(100);
            string[] fields = answer.Done ? System.Text.Encoding.UTF8.GetString(answer.Data).Split(' ') : [];
            Report("a copy at the chosen level with a DLC in it is answered as already compressed, without reading it",
                fields.Length >= 11 && fields[5] == "1" && fields[3] == "0" && fields[10] == "1", string.Join(' ', fields));
            nsp = Path.Combine(folder, "with DLC out");
            var ticking = Listed(withDlc, false, out var withDlcRow, out var withDlcDone);
            ticking.Toggle(withDlcRow!);
            ticking.Compress();
            WaitUntilIdle(ticking);
            ticking.BackToList();
            var afterTicking = Everything(ticking).FirstOrDefault();
            Close(ticking);
            int withDlcMade = Directory.Exists(nsp) ? Directory.GetFiles(nsp).Length : 0;
            Report("and ticked by hand, it's left out as already compressed, not counted as made",
                withDlcRow is { IsCompressed: true } && withDlcDone.DoneCount == 1 && afterTicking is { State: RowState.Ready } && withDlcMade == 0,
                $"{Said(withDlcRow)}; after: {Said(afterTicking)}, {afterTicking?.State}, {withDlcMade} files made");

            // A game with nothing compressed and nothing to compress, as one with all its data in its program, stays as it is without being
            // read: with no minimum and ticked by hand, compressing writes no copy of it.
            string tinyData = Path.Combine(folder, "tiny data");
            Directory.CreateDirectory(tinyData);
            var bytes = new byte[600_000];
            new Random(5).NextBytes(bytes);
            File.WriteAllBytes(Path.Combine(tinyData, "data.bin"), bytes);
            string plain = Path.Combine(folder, "plain");
            new Builder(Options.Parse(["--exefsdir", Path.Combine(extracted, "exefs"), "--romfsdir", tinyData, "--logodir", Path.Combine(extracted, "logo"),
                "--controldir", Path.Combine(extracted, "control"), "--nocompress", "--nosignncasig2", "--nspdir", plain]), s_keyset!).Run();
            nsp = Path.Combine(folder, "plain out");
            var plainSession = Listed(plain, false, out var plainRow, out var plainDone, "--minsaving=Off", "--hidesmall=0");
            plainSession.SelectAll(true);
            plainSession.Compress();
            WaitUntilIdle(plainSession);
            Close(plainSession);
            int plainMade = Directory.Exists(nsp) ? Directory.GetFiles(nsp).Length : 0;
            Report("a game with nothing to compress is done without being read, and with no minimum no copy is written",
                plainRow is { IsCompressed: true, Estimate: null } && plainDone.DoneCount == 1 && plainMade == 0,
                $"{Said(plainRow)}, {plainDone.DoneCount} under Done, {plainMade} files made");
            nsp = Path.Combine(folder, "out");

            // Several copies older versions made: each is analyzed and has a figure. Those that made again come to the same are under Done; a
            // game made one with its update would come out smaller if compressed again from the copy, as Repeats Test does, and is to do, saying so.
            string library = Path.Combine(folder, "library");
            var games = new List<string[]> { game };
            foreach (string name in new[] { "Shared Pieces Test", "Repeats Test" })
            {
                var pair = s_inputs.Where(f => Path.GetFileName(f).StartsWith(name, StringComparison.Ordinal)).ToArray();
                if (pair.Length == 2)
                    games.Add(pair);
            }
            foreach (var each in games)
            {
                string copy = Copy("older " + Path.GetFileNameWithoutExtension(each[0]), each, "1.4.3");
                Directory.CreateDirectory(library);
                foreach (string file in Directory.GetFiles(copy))
                    File.Copy(file, Path.Combine(library, Path.GetFileName(file)));
            }
            var shelf = Listed(library, true, out _, out var libraryDone);
            var all = Everything(shelf);
            Close(shelf);
            bool Fits(TitleRow r) => r is { IsCompressed: false, Estimate: { WasCompressed: true, Measured: true } }
                && (libraryDone.Rows.Any(d => d.Key == r.Key) ? r.BelowMinimum is not null : r.DetailWithEstimate.Contains("smaller if compressed again"));
            Report("several older copies come out Done, each with a figure, unless made again they're smaller",
                games.Count >= 3 && all.Length == games.Count && all.All(Fits) && libraryDone.DoneCount >= 2,
                $"{games.Count} copies, {libraryDone.DoneCount} under Done: " + string.Join("; ", all.Select(r => $"{r.Name} {Said(r)}")));
            Report("Done's summary counts them as compressed, with what they freed", libraryDone.DoneCount >= 2 && libraryDone.CompressedCount == libraryDone.DoneCount,
                $"{libraryDone.CompressedCount} counted of {libraryDone.DoneCount} under Done");
            // With no minimum, compressing them without analyzing first reads each before writing, and makes again only what saves something.
            nsp = Path.Combine(folder, "library out");
            var unread = Listed(library, false, out _, out _, "--minsaving=Off");
            unread.Compress();
            WaitUntilIdle(unread);
            Close(unread);
            int remade = Directory.Exists(nsp) ? Directory.GetFiles(nsp).Length : 0;
            Report("with no minimum, compressing older copies straight away makes again only those that save something",
                remade == all.Length - libraryDone.DoneCount, $"{remade} files made, {all.Length - libraryDone.DoneCount} save something");
            nsp = Path.Combine(folder, "out");
        }
        finally
        {
            Environment.SetEnvironmentVariable("HACBREWPACKLZ_SETTINGS", settings);
            Environment.SetEnvironmentVariable("HBP_TEST_MADE_BY", null);
            Ui.Sink = new QuietSink();
        }
    }

    /// <summary>A new session with the same files and settings, analyzed as far as the running one was.</summary>
    private static SessionSnapshot Fresh(Session running, SessionSnapshot shown)
    {
        var fresh = new Session();
        Ui.Sink = fresh;
        fresh.AddInputs(s_inputs);
        WaitUntilIdle(fresh);
        // The view is chosen until the program closes, so the fresh one is shown the same.
        fresh.SetView(shown.View);
        if (shown.Rows.Any(r => r.Estimate is not null))
        {
            // Compressing, ticked to be analyzed, then handed back, so what it ticks is the app's. With compression off there's no handing back,
            // so it analyzes what it ticks itself, and its ticks stay the app's.
            bool compressing = fresh.Settings.Get("--nocompress") != "1";
            if (compressing)
                fresh.SelectAll(true);
            fresh.Analyze();
            WaitUntilIdle(fresh);
            if (compressing)
                fresh.TickWorthIt();
        }
        var snapshot = fresh.Snapshot();
        fresh.Dispose();
        Ui.Sink = running;
        // Closing it stops what it was doing, by way of the one token everything goes by.
        Ui.Token = CancellationToken.None;
        return snapshot;
    }

    private static string WithoutDigits(string text) => new(text.Select(c => char.IsDigit(c) ? '#' : c).ToArray());

    /// <summary>An NSP less its tickets and certificates, as matrix.py's without_tickets makes one: a game that can't be read for want of its title
    /// key.</summary>
    private static byte[] WithoutTickets(byte[] nsp)
    {
        int count = BitConverter.ToInt32(nsp, 4), size = BitConverter.ToInt32(nsp, 8);
        int start = 0x10 + count * 0x18 + size;
        var kept = new List<(string Name, byte[] Body)>();
        for (int i = 0; i < count; i++)
        {
            int entry = 0x10 + i * 0x18;
            long offset = BitConverter.ToInt64(nsp, entry), length = BitConverter.ToInt64(nsp, entry + 8);
            int nameAt = 0x10 + count * 0x18 + BitConverter.ToInt32(nsp, entry + 16);
            string name = System.Text.Encoding.ASCII.GetString(nsp, nameAt, Array.IndexOf(nsp, (byte)0, nameAt) - nameAt);
            if (!name.EndsWith(".tik", StringComparison.Ordinal) && !name.EndsWith(".cert", StringComparison.Ordinal))
                kept.Add((name, nsp.AsSpan(start + (int)offset, (int)length).ToArray()));
        }
        var names = new List<byte>();
        var places = new List<int>();
        foreach (var (name, _) in kept)
        {
            places.Add(names.Count);
            names.AddRange(System.Text.Encoding.ASCII.GetBytes(name + "\0"));
        }
        while (names.Count % 0x20 != 0)
            names.Add(0);
        using var output = new MemoryStream();
        using var writer = new BinaryWriter(output);
        writer.Write("PFS0"u8);
        writer.Write(kept.Count);
        writer.Write(names.Count);
        writer.Write(0);
        long position = 0;
        for (int i = 0; i < kept.Count; i++)
        {
            writer.Write(position);
            writer.Write((long)kept[i].Body.Length);
            writer.Write(places[i]);
            writer.Write(0);
            position += kept[i].Body.Length;
        }
        writer.Write(names.ToArray());
        foreach (var (_, body) in kept)
            writer.Write(body);
        writer.Flush();
        return output.ToArray();
    }

    /// <summary>A job where nothing can be written, before anything's been compressed, so there's something for it to fail on: the games that
    /// couldn't be done come first, saying why, and are still to do back on the list. Everything is ticked for it, and stays so.</summary>
    private static void CheckFailingJob(Session session)
    {
        const string step = "a job where nothing can be written";
        session.SelectAll(true);
        WaitUntilIdle(session);
        string good = session.Settings.Get("--nspdir");
        session.Settings.Set("--nspdir", Path.Combine(s_work, "settings.txt", "out"));
        session.Settings.Save();
        bool started = session.Compress();
        WaitUntilIdle(session);
        session.Settings.Set("--nspdir", good);
        session.Settings.Save();
        var s = session.Snapshot();
        Report($"{step}: has games that couldn't be done", started && s.Job is { Failed: > 0 }, $"started {started}, {s.Job?.Failed ?? 0} couldn't be done of {s.Job?.Count ?? 0}");
        if (!s.ShowingJob)
            return;
        Console.WriteLine($"{step}: {s.Job!.Failed} of {s.Job.Count} couldn't be done, such as: {s.Rows.FirstOrDefault(r => r.State == RowState.Failed)?.Failure}");
        CheckJob(s, step);
        session.BackToList();
        CheckBack(session, s.Rows, step);
    }

    /// <summary>Every game's estimate, compressed and repacked, against what converting it really comes to, before anything else, as the steps
    /// only come to it now and then. Compression is put back as it was, and then what's ticked is the app's.</summary>
    private static void CheckEveryEstimate(Session session)
    {
        string compression = session.Settings.Get("--nocompress");
        var view = session.Snapshot().View;
        session.SetView(GamesShown.Everything);
        foreach (string off in new[] { "", "1" })
        {
            Set(session, "--nocompress", off);
            WaitUntilIdle(session);
            session.SelectAll(true);
            session.Analyze();
            WaitUntilIdle(session);
            CheckSizes(session, session.Snapshot(), off == "1" ? "at the start, repacked" : "at the start, compressed");
        }
        Set(session, "--nocompress", compression);
        WaitUntilIdle(session);
        // Ticked by Tick all, they're the person's, so analyzing and changing compression leave every one ticked.
        var unticked = session.Snapshot().Rows.Where(r => !r.Selected).Select(r => r.Name).ToList();
        Report("at the start, every game ticked by Tick all stays ticked through analyzing and compression changed", unticked.Count == 0, string.Join(", ", unticked));
        session.SetView(view);
        // Ticking is handed back to the app, so the steps start from a list nobody has touched, unless compression is off.
        session.TickWorthIt();
    }

    /// <summary>Every game on the list, whichever view is up, which it's left on.</summary>
    private static TitleRow[] Everything(Session session)
    {
        var view = session.Snapshot().View;
        session.SetView(GamesShown.Everything);
        var all = session.Snapshot().Rows;
        session.SetView(view);
        return all;
    }

    /// <summary>To do, Done and Everything, with compression on or off, as on the Switch. With it off, what's done is what a job here did, or
    /// one in one piece, given with no update, that a repack gains nothing from.</summary>
    private static void CheckViews(Session session, string step)
    {
        var s = session.Snapshot();
        bool compressing = session.Settings.Get("--nocompress") != "1";
        GamesShown[] expected = [GamesShown.ToDo, GamesShown.Done, GamesShown.Everything];
        var problems = new List<string>();
        if (!s.ViewsOffered.SequenceEqual(expected))
            problems.Add($"offers {string.Join(", ", s.ViewsOffered)}");
        if (!s.ViewsOffered.Contains(s.View))
            problems.Add($"shows {s.View}, which isn't offered");
        if (!compressing)
        {
            var view = s.View;
            session.SetView(GamesShown.Done);
            foreach (var row in session.Snapshot().Rows)
            {
                if (!row.IsDone(BatchMode.Convert) && (row.HasUpdate || row.IsFolder))
                    problems.Add($"'{row.Name}' is under Done with compression off, but a repack would make its update part of it");
            }
            session.SetView(view);
        }
        Report($"{step}: the views offered go with compression being {(compressing ? "on" : "off")}", problems.Count == 0, string.Join("; ", problems));
    }

    /// <summary>A job shows only its games: those that couldn't be done first, saying why, then any it left out, saying why, then what each
    /// of the rest came to, which adds up to what it says was saved.</summary>
    private static void CheckJob(SessionSnapshot s, string step)
    {
        var job = s.Job!;
        var problems = new List<string>();
        if (s.Rows.Length != job.Count)
            problems.Add($"{s.Rows.Length} games shown for a job of {job.Count}");
        if (s.Rows.Select(r => r.Key).Distinct().Count() != s.Rows.Length)
            problems.Add("a game is shown twice");
        if (s.Issues.Length > 0)
            problems.Add("files that can't be used are shown with it");
        static int Rank(TitleRow r) => r.State == RowState.Failed ? 0 : r.State == RowState.Done ? 2 : 1;
        for (int i = 1; i < s.Rows.Length; i++)
        {
            if (Rank(s.Rows[i]) < Rank(s.Rows[i - 1]))
                problems.Add($"'{s.Rows[i].Name}' ({s.Rows[i].State}) comes after '{s.Rows[i - 1].Name}' ({s.Rows[i - 1].State})");
        }
        if (job.Running || s.Rows.Any(r => r.State == RowState.Working))
            problems.Add("still running once it's over");
        if (Math.Abs(job.Overall - 1) > 0.001)
            problems.Add($"{job.Overall:P1} through it once it's over");
        long saved = s.Rows.Where(r => r.IsDone(BatchMode.Convert)).Sum(r => r.InputBytes - r.OutputBytes);
        if (saved != job.SavedBytes)
            problems.Add($"says {job.SavedBytes} saved, but its games saved {saved}");
        if (job.BeforeBytes != s.Rows.Sum(r => r.InputBytes))
            problems.Add($"says its games come to {job.BeforeBytes}, but they come to {s.Rows.Sum(r => r.InputBytes)}");
        foreach (var row in s.Rows)
        {
            if (row.State == RowState.Failed && string.IsNullOrWhiteSpace(row.Failure))
                problems.Add($"'{row.Name}' couldn't be done, and doesn't say why");
            // Not sure yet is a reason too: it's left out until Measure has read it.
            if (row.State == RowState.Ready && row.BelowMinimum is null && !row.NotSure && !row.IsCompressed)
                problems.Add($"'{row.Name}' was left out, and doesn't say why");
        }
        Report($"{step}: the job shows only its games, with what came of each", problems.Count == 0, string.Concat(problems.Take(8).Select(d => "\n      " + d)));
    }

    /// <summary>Back on the list from what a job came to, what it compressed is under Done and what it couldn't do is still to do.</summary>
    private static void CheckBack(Session session, TitleRow[] job, string step)
    {
        var s = session.Snapshot();
        var problems = new List<string>();
        if (s.ShowingJob)
            problems.Add("it's still showing the job");
        bool compressing = session.Settings.Get("--nocompress") != "1";
        var view = s.View;
        session.SetView(GamesShown.ToDo);
        var toDo = session.Snapshot().Rows.Select(r => r.Key).ToHashSet();
        session.SetView(GamesShown.Done);
        var done = session.Snapshot().Rows.Select(r => r.Key).ToHashSet();
        session.SetView(view);
        foreach (var row in job)
        {
            // Compressed, or with compression off repacked: either way, it's done.
            bool finished = row.IsDone(BatchMode.Convert);
            if (finished && (!done.Contains(row.Key) || toDo.Contains(row.Key)))
                problems.Add($"'{row.Name}' was {(compressing ? "compressed" : "repacked")}, but is {(toDo.Contains(row.Key) ? "still to do" : "not under Done")}");
            if (row.State == RowState.Failed && !toDo.Contains(row.Key))
                problems.Add($"'{row.Name}' couldn't be done, but isn't still to do");
        }
        Report($"{step}: back on the list, what the job compressed is under Done", problems.Count == 0, string.Concat(problems.Take(8).Select(d => "\n      " + d)));
    }

    /// <summary>A step ticked or unticked games it can't name one by one: Worth it only, or what has no update.</summary>
    private static bool s_ticksTouched;

    /// <summary>The games a step ticked or unticked: the one toggled, or those shown for Tick all and Untick all.</summary>
    private static readonly HashSet<string> s_touched = [];

    /// <summary>While the list's ticks are the person's, no tick changes but those the step ticked or unticked, a game's still waiting for its
    /// first look, which that look decides, and one that can't be used any more, which loses it. A game a job has done keeps its tick on the PC,
    /// for Send to Switch.</summary>
    private static void CheckHeld(Dictionary<string, TitleRow> before, TitleRow[] now, string step)
    {
        var changed = now.Where(r => before.TryGetValue(r.Key, out var was) && was.Selected != r.Selected && !s_touched.Contains(r.Key)
            && !(was.Estimate is null && !was.Yours && !was.ChosenByHand && r.Estimate is not null)
            && !(!r.Selected && r.State == RowState.Failed && Help.CantBeUsed(r.Failure ?? ""))).ToList();
        Report($"{step}: the ticks are yours, and none changed by itself", changed.Count == 0,
            string.Join("; ", changed.Take(8).Select(r => $"'{r.Name}' {(r.Selected ? "ticked" : "unticked")} ({r.DetailWithEstimate})")));
    }

    /// <summary>What a job has made in this run. A fresh session finds it where NSPs go and takes it in place of the game it was made from, while
    /// this one goes on showing that game, done, and once an option changes, to do again, until its list is read again.</summary>
    private static readonly HashSet<string> s_made = [];

    /// <summary>Of those, what was compressed, which a fresh session finds and counts as compressed.</summary>
    private static readonly HashSet<string> s_compressed = [];

    private static void Compare(SessionSnapshot a, TitleRow[] all, SessionSnapshot b, string step)
    {
        var differences = new List<string>();
        var byKey = b.Rows.ToDictionary(r => r.Key);
        // A copy compressed this time is found where NSPs go, and takes the place of the game it was made from. One with nothing compressing
        // could store compressed, such as a game with no game data, isn't counted as compressed, but is still what the fresh session goes by.
        string made = Path.GetFullPath(Path.Combine(s_work, "out"));
        foreach (string key in s_compressed)
        {
            if (byKey.TryGetValue(key, out var found) && !found.Files.Any(f => Path.GetFullPath(f).StartsWith(made + Path.DirectorySeparatorChar, StringComparison.OrdinalIgnoreCase)))
                differences.Add($"'{found.Name}' was compressed this time, but a fresh session doesn't find its copy ({found.DetailWithEstimate}; {string.Join(", ", found.Files.Select(Path.GetFileName))})");
        }
        var inA = a.Rows.Select(r => r.Key).ToHashSet();
        // One done this time is under Done, which a fresh session knows about only from the copy it finds, whichever of the two shows it. So
        // is one found not worth it while it was ticked as the person's, which stays in To do here.
        var doneHere = all.Where(r => r.State != RowState.Ready || r.HeldToDo).Select(r => r.Key).Concat(s_made).ToHashSet();
        foreach (var row in a.Rows.Where(r => !byKey.ContainsKey(r.Key) && !doneHere.Contains(r.Key)))
            differences.Add($"'{row.Name}' is listed, but not in a fresh session ({row.DetailWithEstimate})");
        foreach (var row in b.Rows.Where(r => !inA.Contains(r.Key) && !doneHere.Contains(r.Key)))
            differences.Add($"'{row.Name}' isn't listed, but is in a fresh session ({row.DetailWithEstimate})");
        // What's been done this time counts differently, which a fresh session doesn't know about, whichever view it's in.
        bool anyDone = all.Any(r => r.State != RowState.Ready || r.HeldToDo) || s_made.Count > 0;
        if (!anyDone && (a.View != b.View || a.ToDoCount != b.ToDoCount || a.DoneCount != b.DoneCount || a.EverythingCount != b.EverythingCount))
            differences.Add($"{a.View}: {a.ToDoCount} to do, {a.DoneCount} done, {a.EverythingCount} in all, but {b.View}: {b.ToDoCount}, {b.DoneCount}, {b.EverythingCount} in a fresh session");
        if (a.ToDoCount + a.DoneCount != a.EverythingCount)
            differences.Add($"{a.ToDoCount} to do and {a.DoneCount} done don't add up to {a.EverythingCount}");

        foreach (var row in a.Rows)
        {
            if (!byKey.TryGetValue(row.Key, out var f) || row.State != RowState.Ready || s_made.Contains(row.Key))
                continue;
            string name = $"'{row.Name}'";
            if (row.Detail != f.Detail)
                differences.Add($"{name} says \"{row.Detail}\", but \"{f.Detail}\" in a fresh session");
            if (row.IsCompressed != f.IsCompressed)
                differences.Add($"{name} is {(row.IsCompressed ? "" : "not ")}counted as compressed, but is{(f.IsCompressed ? "" : " not")} in a fresh session");
            bool both = row.Estimate is not null && f.Estimate is not null;
            if (both)
            {
                long allowed = Math.Max(3 * Math.Max(row.Estimate!.MarginBytes, f.Estimate!.MarginBytes) + row.InputBytes / 100, 1 << 20);
                if (Math.Abs(row.Estimate.OutputBytes - f.Estimate.OutputBytes) > allowed)
                    differences.Add($"{name} comes to {row.Estimate.OutputBytes}, but {f.Estimate.OutputBytes} in a fresh session");
                // A compress job measures a ticked game a first look can't vouch for, which a fresh session with Quick analysis hasn't.
                if (row.Estimate.Measured == f.Estimate.Measured && WithoutDigits(row.DetailWithEstimate) != WithoutDigits(f.DetailWithEstimate))
                    differences.Add($"{name} says \"{row.DetailWithEstimate}\", but \"{f.DetailWithEstimate}\" in a fresh session");
            }
            // Ticks only compare where both are the app's, and the two know the same about the game. CheckHeld sees to the person's.
            bool same = both ? row.Estimate!.Measured == f.Estimate!.Measured : row.Estimate is null && f.Estimate is null;
            bool apps = !row.ChosenByHand && !row.Yours && !f.ChosenByHand && !f.Yours && !b.TicksYours;
            if (apps && same && row.Selected != f.Selected)
                differences.Add($"{name} is {(row.Selected ? "ticked" : "unticked")}, but {(f.Selected ? "ticked" : "unticked")} in a fresh session");
        }
        Report($"{step}: a fresh session shows the same", differences.Count == 0, string.Concat(differences.Take(8).Select(d => "\n      " + d)));
    }

    /// <summary>What converting a row's files really comes to, with the settings it's shown with.</summary>
    private static void CheckSizes(Session session, SessionSnapshot running, string step)
    {
        var options = Options.Parse([.. session.Settings.ToArguments(OptionUse.Convert), "--nspdir", Path.Combine(s_work, "size")]);
        foreach (var row in running.Rows)
        {
            if (row.State != RowState.Ready || row.Estimate is null || row.IsFolder || (options.Compress && row.IsCompressed))
                continue;
            string key = string.Join("|", row.Files.Select(f => $"{f}:{new FileInfo(f).Length}")) + (options.Compress ? "|compressed" : "|repacked");
            if (!s_realSizes.TryGetValue(key, out long real))
            {
                string made = Path.Combine(s_work, "size");
                try
                {
                    using var set = TitleSet.Load(row.Files, s_keyset!, dlcInGameFile: !options.SeparateDlc);
                    var converter = new TitleConverter(options, s_keyset!);
                    // The same as the list makes it: once the game's file is made, its DLC goes into it, or each into a file of its own, and DLC
                    // without their game go into one file.
                    bool gameMade = false, gameKept = false;
                    var jobs = set.Jobs.OrderBy(j => j.IsBaseGame ? 0 : 1).ToList();
                    for (int at = 0; at < jobs.Count; at++)
                    {
                        var job = jobs[at];
                        if (options.Compress && Analyzer.StaysAsItIs(job, options, row.DlcWithoutFile, row.DlcWithoutFile && set.HasNoFileOfItsOwn(job), gameMade, gameKept, set))
                        {
                            real += job.InputBytes;
                            gameKept |= job.IsBaseGame;
                            continue;
                        }
                        var dlc = !options.SeparateDlc && (job.IsBaseGame || !jobs[0].IsBaseGame) ? jobs.Skip(at + 1).Where(j => !j.IsBaseGame).ToList() : [];
                        real += converter.Run(job, set, dlc).bytes;
                        gameMade |= job.IsBaseGame;
                        if (dlc.Count > 0)
                            break;
                    }
                    s_foundSizes[key] = converter.FoundBytes;
                }
                catch (ToolException e)
                {
                    Report($"{step}: '{row.Name}' can be converted, to see what it comes to", false, e.Message);
                    real = -1;
                }
                if (Directory.Exists(made))
                    Directory.Delete(made, true);
                s_realSizes[key] = real;
            }
            if (real < 0)
                continue;
            // An estimate that read all of the game data has no guessing in it, only the padding between blocks taken as an average, which is
            // what tests/matrix.py holds small titles to. Regions that all came out the same say so too, which is only wrong if the rest differs.
            long allowed = row.Estimate.MarginBytes == 0 ? Math.Max(real / 200, 256 << 10) : Math.Max(3 * row.Estimate.MarginBytes + row.InputBytes / 50, 1 << 20);
            // What compressing found held again by itself isn't stored, which the estimate can't know: it can come to up to that much less.
            long found = s_foundSizes.GetValueOrDefault(key);
            long under = row.Estimate.OutputBytes - real;
            Report($"{step}: '{row.Name}' comes to what its row says ({(options.Compress ? "compressed" : "repacked")})", under <= allowed + found && -under <= allowed,
                $"the row says {row.Estimate.OutputBytes} +/- {row.Estimate.MarginBytes}, it comes to {real}{(found > 0 ? $", {found} found held again while compressing" : "")}");
        }
    }
}
