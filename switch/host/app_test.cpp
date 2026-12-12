// Runs the whole app on a PC. A pretend person presses the buttons, the screen is saved as pictures to look at, and what became of the
// pretend console is checked afterwards.
//   app_test -k keys folder shots demo
//   app_test -k keys folder shots real base.nsp update.nsp [other.nsp]
//   app_test -k keys folder shots check [seed] [steps] base.nsp update.nsp dlc.nsp other.nsp [more...]   (see app_check.cpp)
//
// With UPDATE_DIR set to a folder holding what tools\sign_release.py made for a program.bin of version 9.9.9, updating gets tried too.
#include <winsock2.h>
#include <windows.h>
#include <psapi.h>
#include <wincodec.h>

#pragma comment(lib, "psapi.lib")

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

#include "../app/app.h"
#include "../app/app_internal.h"
#include "../core/cardcheck.h"
#include "../core/remote.h"
#include "app_test_support.h"
#include "sim_console.h"

using namespace hbp;
using namespace apptest;

namespace apptest {
int runCheck(const std::string& keys, const std::string& folder, const std::string& shots, unsigned seed, int steps, const std::vector<std::string>& nsps);
}

namespace {

/// A game file that counts every read made of it, for what a job asks of it, and separately counts what's read of one stretch of one file
/// inside it.
class CountingArchive : public Archive {
public:
    CountingArchive(const std::string& path, std::string watchEntry = "", i64 watchStart = 0, i64 watchEnd = 0)
        : _inner(std::make_shared<FileArchive>(path)), _watchEntry(std::move(watchEntry)), _watchStart(watchStart), _watchEnd(watchEnd) {
        _entries = _inner->entries();
        _path = _inner->path();
        _length = _inner->length();
    }
    SourcePtr open(const Entry& entry) override {
        bool watch = !_watchEntry.empty() && entry.name == _watchEntry;
        return std::make_shared<Counted>(_inner->open(entry), bytes, watched, watch ? _watchStart : 0, watch ? _watchEnd : 0);
    }

    std::shared_ptr<std::atomic<i64>> bytes = std::make_shared<std::atomic<i64>>(0);
    std::shared_ptr<std::atomic<i64>> watched = std::make_shared<std::atomic<i64>>(0);

private:
    struct Counted : DataSource {
        Counted(SourcePtr inner, std::shared_ptr<std::atomic<i64>> tally, std::shared_ptr<std::atomic<i64>> watched, i64 start, i64 end)
            : inner(std::move(inner)), tally(std::move(tally)), watched(std::move(watched)), start(start), end(end) {}
        i64 length() const override { return inner->length(); }
        void read(i64 offset, void* buffer, size_t count) override {
            *tally += (i64)count;
            i64 from = std::max(offset, start), to = std::min(offset + (i64)count, end);
            if (to > from)
                *watched += to - from;
            inner->read(offset, buffer, count);
        }
        bool readsAtOnce() const override { return inner->readsAtOnce(); }
        SourcePtr inner;
        std::shared_ptr<std::atomic<i64>> tally, watched;
        i64 start, end;
    };
    std::shared_ptr<FileArchive> _inner;
    std::string _watchEntry;
    i64 _watchStart, _watchEnd;
};

/// Plenty of made-up games with made-up answers, for looking at how the screens fill up.
class DemoConsole : public ConsoleApi {
public:
    struct Game {
        const char* name;
        const char* version;
        double gigabytes;
        int dlc;
        double ratio;
        bool icon;
        const char* blocked;
    };

    static const std::vector<Game>& games() {
        static const std::vector<Game> list = many({
            {"The Legend of the Hollow Crown: Tears of Time and Space, Definitive Collector's Edition", "1.2.1", 16.2, 2, 0.41, true, ""},
            {"Stardew Acres", "1.6.8", 0.48, 0, 0.32, true, ""},
            {"Metro Exodus Redux", "1.0.2", 27.4, 3, 0.18, true, ""},
            {"Hollow Songs", "1.5.78", 6.9, 0, 0.27, true, ""},
            {"Super Kart Racing Deluxe", "3.0.1", 13.8, 2, 0.06, false, ""},
            {"Celestial Peak", "1.4.0", 0.96, 0, 0.12, true, ""},
            {"Portal Knights Remastered", "2.1.0", 5.3, 1, 0.44, true, ""},
            {"Dark Chronicles IV", "1.0.5", 31.2, 0, 0.02, false, ""},
            {"A Short Stroll", "1.3.0", 0.3, 0, 0.14, true, ""},
            {"Tiny Tunes Adventure", "1.1.0", 2.2, 0, 0.51, true, ""},
            {"Fire Saga: Three Banners", "1.8.0", 14.9, 4, 0.22, true, "hacBrewPackLZ is open through this game: open it from another one"},
            {"Animal Gardens", "2.0.0", 11.1, 1, 0.0, true, ""},
            {"Rogue Cells", "3.3.0", 1.1, 3, 0.09, false, ""},
            {"Neon Drift Racing", "2.4.1", 4.6, 0, -0.04, true, ""},
        });
        return list;
    }

    /// The games over again, HBP_TEST_DEMO_MANY times in all, each copy named apart, for timing a list as long as a full console's.
    static std::vector<Game> many(std::vector<Game> base) {
        const char* times = getenv("HBP_TEST_DEMO_MANY");
        int count = times ? std::max(1, atoi(times)) : 1;
        static std::vector<std::string> names;
        names.reserve(base.size() * (size_t)count);
        std::vector<Game> all;
        for (int k = 0; k < count; k++) {
            for (Game game : base) {
                if (k > 0) {
                    names.push_back(std::string(game.name) + " " + std::to_string(k + 1));
                    game.name = names.back().c_str();
                }
                all.push_back(game);
            }
        }
        return all;
    }

    static u64 idOf(size_t index) { return 0x0100000000010000ull + ((u64)index << 16); }

    static std::string fingerprintOf(const InstalledGame& game) {
        std::vector<std::string> ids;
        for (auto& meta : game.metas) {
            for (auto& content : meta.contents)
                ids.push_back(content.id.hex());
        }
        std::sort(ids.begin(), ids.end());
        std::string all;
        for (auto& id : ids)
            all += id;
        u8 hash[32];
        sha256(all.data(), all.size(), hash);
        return toHex(hash, 8);
    }

    /// An answer as the app writes it, with compression on unless the settings say level 0 and block size 0, which is how it says it's off.
    static std::string answerFor(DemoConsole& console, size_t index, double ratio, bool compressed, const std::string& generation = hbp::app::AnswerGeneration,
                                 const char* settings = "9|65536", i64 romFs = -1, bool measured = false, bool byMakers = false) {
        InstalledGame game = console.describe(idOf(index));
        i64 now = game.totalBytes();
        i64 after = (i64)(now * (1 - ratio));
        std::string answer = generation + format("%016llx|%s|%s\t%lld %lld %lld %lld %lld %d", (unsigned long long)idOf(index), fingerprintOf(game).c_str(), settings, (long long)now,
                                                 (long long)after, (long long)(now / 100), (long long)(romFs < 0 ? now : romFs), (long long)after, compressed ? 1 : 0);
        // 1.4.3 wrote six fields; this version writes whether it was measured, what a copy freed, whether its makers compressed it, whether
        // it's a copy an older version made, and what a packed file takes installed.
        if (generation != std::string("4|"))
            answer += format(" %d 0 %d 0 0 1", measured ? 1 : 0, byMakers ? 1 : 0);
        return answer + "\n";
    }

    /// As writeAnalysis, with Portal Knights Remastered (saving 44%) and Dark Chronicles IV (measured at 2%) compressed by their developer, and
    /// answers for compression off as well: unpacked, Portal Knights would grow by 30%, and the rest come out the same.
    static void writeDeveloperAnalysis(const std::string& path, DemoConsole& console) {
        std::string text;
        auto& list = games();
        for (size_t i = 0; i < list.size(); i++) {
            bool developer = startsWith(list[i].name, "Portal Knights") || startsWith(list[i].name, "Dark Chronicles");
            text += answerFor(console, i, list[i].ratio, false, hbp::app::AnswerGeneration, "9|65536", -1, startsWith(list[i].name, "Dark Chronicles"), developer);
            text += answerFor(console, i, startsWith(list[i].name, "Portal Knights") ? -0.3 : 0.0, false, hbp::app::AnswerGeneration, "0|0", -1, false,
                              startsWith(list[i].name, "Portal Knights"));
        }
        writeText(path, text);
    }

    /// Answers as if every game had already been analyzed, and those given had been found already compressed. Dark Chronicles was measured
    /// in full, as compressing measures a game a first look can't vouch for, so what it saves is known. So was Neon Drift Racing, which would
    /// come out larger: only measured is that a fact about a game, shown in red (a first look's say alone is "not sure", as it may save more).
    static void writeAnalysis(const std::string& path, DemoConsole& console, const std::vector<size_t>& compressed = {}) {
        std::string text;
        auto& list = games();
        for (size_t i = 0; i < list.size(); i++)
            text += answerFor(console, i, list[i].ratio, std::find(compressed.begin(), compressed.end(), i) != compressed.end(), hbp::app::AnswerGeneration, "9|65536", -1,
                              startsWith(list[i].name, "Dark Chronicles") || startsWith(list[i].name, "Neon Drift"));
        writeText(path, text);
    }

    std::vector<u64> listApplications() override {
        std::vector<u64> ids;
        for (size_t i = 0; i < games().size(); i++)
            ids.push_back(idOf(i));
        return ids;
    }

    InstalledGame describe(u64 applicationId) override {
        size_t index = (size_t)((applicationId - 0x0100000000010000ull) >> 16);
        const Game& source = games().at(index);
        InstalledGame game;
        game.applicationId = applicationId;
        game.blocked = source.blocked;
        InstalledMeta base;
        base.key = MetaKey{applicationId, 0, Cnmt::MetaApplication, 0};
        base.storage = index % 5 == 3 ? Storage::Nand : Storage::Sd;
        InstalledContent content;
        content.id.bytes[0] = (u8)index;
        content.size = (i64)(source.gigabytes * (1 << 30));
        base.contents.push_back(content);
        game.metas.push_back(base);
        if (index % 2 == 0) {
            InstalledMeta patch;
            patch.key = MetaKey{applicationId + 0x800, 65536, Cnmt::MetaPatch, 0};
            patch.storage = base.storage;
            game.metas.push_back(patch);
        }
        for (int i = 0; i < source.dlc; i++) {
            InstalledMeta dlc;
            dlc.key = MetaKey{applicationId + 0x1000 + i + 1, 0, Cnmt::MetaAddOnContent, 0};
            dlc.storage = base.storage;
            game.metas.push_back(dlc);
        }
        return game;
    }

    void readControl(InstalledGame& game) override {
        size_t index = (size_t)((game.applicationId - 0x0100000000010000ull) >> 16);
        const Game& source = games().at(index);
        game.name = source.name;
        game.displayVersion = source.version;
        if (source.icon)
            game.icon = {(u8)(60 + index * 37 % 170), (u8)(70 + index * 73 % 150), (u8)(90 + index * 113 % 150), 255};
    }

    SourcePtr openContent(Storage, const ContentId&, i64) override { throw ToolError("This is only a picture of a console"); }
    void addTitleKeys(TicketStore&, const Keyset&) override {}
    i64 freeBytes(Storage storage) override { return storage == Storage::Sd ? 38LL << 30 : 4LL << 30; }
    i64 totalBytes(Storage storage) override { return storage == Storage::Sd ? 238LL << 30 : 26LL << 30; }
    std::unique_ptr<ContentWriter> createContent(Storage, i64) override { throw ToolError("This is only a picture of a console"); }
    void deletePlaceholder(Storage, const std::string&) override {}
    bool hasContent(Storage, const ContentId&) override { return false; }
    void deleteContent(Storage, const ContentId&) override {}
    void setMeta(Storage, const MetaKey&, const Bytes&) override {}
    Bytes getMeta(Storage, const MetaKey&) override { throw ToolError("This is only a picture of a console"); }
    bool hasMeta(Storage, const MetaKey&) override { return false; }
    void removeMeta(Storage, const MetaKey&) override {}
    void setRecords(u64, const std::vector<std::pair<MetaKey, Storage>>&) override {}
    std::vector<std::pair<MetaKey, Storage>> records(u64) override { return {}; }
    void setLaunchVersion(u64, u32) override {}
    std::unique_ptr<FirmwareView> mountGameData(Storage, const ContentId&, u64) override { throw ToolError("This is only a picture of a console"); }
    std::unique_ptr<FirmwareView> mountLogo(Storage, const ContentId&, u64) override { throw ToolError("This is only a picture of a console"); }
};


int runDemo(const std::string& keys, const std::string& folder, const std::string& shots) {
    for (bool dark : {true, false}) {
        std::string data = folder + (dark ? "/demo_dark" : "/demo_light");
        sys::removeTree(data);
        sys::makeDirectories(data + "/data");
        sys::makeDirectories(data + "/sd");
        // Fresh, but for the questions asked once, which the pictures aren't of.
        writeText(data + "/data/settings.txt", "measureall=0\ndeleteasked=1\n");
        DemoConsole console;
        DemoConsole::writeAnalysis(data + "/data/analysis.txt", console);
        HostPlatform platform(data, keys, &console);
        platform.dark = dark;
        App app(platform);
        app.start();
        Person person(app, shots);
        person.looksAtOverview = true;
        std::string theme = dark ? "dark" : "light";
        person.readsWelcome = true;
        person.settle();
        person.shot(theme + "_welcome");
        report("the first time, the welcome screen comes up", app.snapshot().screen == "Welcome", app.snapshot().screen);
        person.press(ButtonDown);
        person.press(ButtonDown);
        person.shot(theme + "_welcome_choice");
        person.readsWelcome = false;
        person.press(ButtonPlus);
        person.waitUntilIdle();
        person.shot(theme + "_overview");
        report("the app opens on the overview", app.snapshot().overview, app.snapshot().headline);
        // The pointer starts on the button that does what's ticked, which says so. A on it asks first. Choose games, beside it, opens the list.
        auto pointedAt = [&] {
            App::Snapshot now = app.snapshot();
            return now.overviewFocus >= 0 && now.overviewFocus < (int)now.overviewStops.size() ? now.overviewStops[(size_t)now.overviewFocus] : App::Snapshot::Stop();
        };
        int toDoCount = 0;
        for (auto& line : app.snapshot().overviewLines)
            toDoCount = line.tab == 0 && line.kind == "ToDo" ? line.count : toDoCount;
        report("the pointer starts on the button that compresses what's ticked", pointedAt().kind == "Act" && pointedAt().label == format("Compress %d games", toDoCount),
               pointedAt().kind + " " + pointedAt().label + format(", %d ticked", toDoCount));
        person.press(ButtonA);
        // Some of the biggest don't fit in what's free, which it says, so it can ask about fewer than the button counts.
        report("A on it asks about compressing those games", startsWith(app.snapshot().dialog, "Compress these"), app.snapshot().dialog);
        person.shot(theme + "_overview_asked");
        person.press(ButtonB);
        person.settle();
        report("and saying no stays on the overview", app.snapshot().overview && app.snapshot().dialog.empty(), app.snapshot().dialog);
        person.press(ButtonRight);
        report("right goes to Choose games beside it", pointedAt().kind == "Choose", pointedAt().kind);
        person.shot(theme + "_overview_choose");
        person.press(ButtonA);
        person.shot(theme + "_list_top");
        report("A on that opens the list it counts", !app.snapshot().overview && app.snapshot().tab == 0);

        // Changing the view keeps the game that has the focus, even going through a view with nothing in it.
        for (int i = 0; i < 4; i++)
            person.press(ButtonDown);
        auto focusedName = [&] {
            App::Snapshot now = app.snapshot();
            return now.focus >= 0 && now.focus < (int)now.rows.size() ? now.rows[(size_t)now.focus].name : std::string("nothing");
        };
        std::string focused = focusedName();
        person.press(ButtonRight);
        person.press(ButtonRight);
        report("changing the view keeps the game that had the focus", app.snapshot().views[0] == "Everything" && focusedName() == focused, app.snapshot().views[0] + ", " + focusedName() + " for " + focused);
        person.shot(theme + "_list_everything");
        person.press(ButtonLeft);
        // Done says what's become of each game: what compressing it freed, or that it's left as it is, without a figure for nothing.
        {
            App::Snapshot done = app.snapshot();
            std::string says;
            bool nothing = false;
            for (auto& row : done.rows) {
                says += row.name + ": " + row.second + " | " + row.saved + "; ";
                nothing = nothing || row.saved.find("Nothing") != std::string::npos || row.second.find("Nothing") != std::string::npos ||
                          row.second.find("not worth") != std::string::npos;
            }
            report("Done says what became of each game, and nothing about what it would save", done.views[0] == "Done" && !done.rows.empty() && !nothing, says);
            person.shot(theme + "_list_done");
        }
        person.press(ButtonLeft);
        report("and coming back too", app.snapshot().views[0] == "To do" && focusedName() == focused, app.snapshot().views[0] + ", " + focusedName() + " for " + focused);
        for (int i = 0; i < 4; i++)
            person.press(ButtonUp);

        for (int i = 0; i < 9; i++)
            person.press(ButtonDown);
        person.shot(theme + "_list_scrolled");
        // The end of the list, where a game that would come out larger goes, and back.
        for (int i = 0; i < 5; i++)
            person.press(ButtonDown);
        person.shot(theme + "_list_end");
        for (int i = 0; i < 5; i++)
            person.press(ButtonUp);

        person.press(ButtonA);
        openSettings(person, app);
        person.shot(theme + "_options");
        person.press(ButtonRight);
        person.press(ButtonRight);
        person.press(ButtonRight);
        person.shot(theme + "_options_changed");
        for (int i = 0; i < 15; i++)
            person.press(ButtonDown);
        person.shot(theme + "_options_end");
        for (int i = 0; i < 15; i++)
            person.press(ButtonUp);
        goToTab(person, app, 0);
        person.settle();
        person.shot(theme + "_list_with_minimum");

        App::Snapshot snapshot = app.snapshot();
        // Measured to save too little, it's settled: under Done, unticked, saying why.
        const App::FullRow* dark = nullptr;
        for (auto& row : snapshot.all)
            dark = row.tab == 0 && containsNoCase(row.name, "Dark Chronicles") ? &row : dark;
        report("the rule leaves out what's measured to save too little, under Done, saying why", dark && !dark->ticked && dark->inDone && startsWith(dark->second, "Not worth it: "),
               dark ? format("ticked %d, done %d, \"%s\"", dark->ticked, dark->inDone, dark->second.c_str()) : "not found");
        // A first look can't say a game saves too little, only that it saves enough: one it can't vouch for isn't ticked until it's measured.
        const App::FullRow* metro = nullptr;
        for (auto& row : snapshot.all)
            metro = startsWith(row.name, "Metro Exodus") ? &row : metro;
        report("one a first look puts below the minimum isn't ticked, and says Thorough analysis measures it", metro && !metro->ticked && metro->notSure &&
               metro->second == "May save more: Thorough analysis measures it", metro ? metro->second : "not found");
        report("the rule ticks what saves enough", rowNamed(snapshot, "Tiny Tunes") && rowNamed(snapshot, "Tiny Tunes")->ticked);

        person.pressTimed(ButtonPlus, theme + "_menu");
        person.shot(theme + "_menu");
        person.press(ButtonRight);
        person.shot(theme + "_sorted_by_size");
        person.press(ButtonB);
        person.press(ButtonY);
        person.shot(theme + "_ticks_changed");
        person.settle(200);

        person.pressTimed(ButtonX, theme + "_compress_dialog");
        person.shot(theme + "_compress_dialog");
        person.press(ButtonB);
        // And the question B asks on the list, the one seen most.
        if (getenv("HBP_TEST_FRAME_TIMES")) {
            person.pressTimed(ButtonB, theme + "_quit_list");
            person.press(ButtonB);
        }

        person.press(ButtonR);
        person.waitUntilIdle();
        person.shot(theme + "_files_empty");
        person.press(ButtonPlus);
        person.shot(theme + "_menu_files");
        person.press(ButtonB);
        // Looking everywhere, Where to look says which folders are left out, and how to look in one of them.
        goToMenuRow(person, app, "What's left out");
        person.press(ButtonA);
        report("Where to look says which folders are left out, and how to look in one", app.snapshot().dialog == "What's left out" &&
               app.snapshot().dialogText.find("Only look in one folder") != std::string::npos, app.snapshot().dialog + ": " + app.snapshot().dialogText);
        person.shot(theme + "_left_out");
        person.press(ButtonB);
        goToMenuRow(person, app, "Only look in one folder");
        person.press(ButtonA);
        person.shot(theme + "_browse");
        person.press(ButtonA);
        person.shot(theme + "_browse_inside");
        person.press(ButtonMinus);
        person.pressTimed(ButtonB, theme + "_quit");
        person.shot(theme + "_quit");
        person.press(ButtonB);
    }

    // Two games already compressed, which are under Done, and at the end of the whole list, after everything still to do. From one of them,
    // left goes to the top of what's to do. The game isn't in it, and nothing to do comes after it on the whole list, which used to put the
    // pointer on the last game.
    {
        std::string data = folder + "/demo_done";
        sys::removeTree(data);
        sys::makeDirectories(data + "/data");
        sys::makeDirectories(data + "/sd");
        writeText(data + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\n");
        DemoConsole console;
        DemoConsole::writeAnalysis(data + "/data/analysis.txt", console, {1, 5});
        HostPlatform platform(data, keys, &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.looksAtOverview = true;
        person.waitUntilIdle();
        goToTab(person, app, 0);
        for (int i = 0; i < 3; i++)
            person.press(ButtonDown);
        person.press(ButtonRight);
        App::Snapshot done = app.snapshot();
        person.press(ButtonDown);
        person.press(ButtonLeft);
        App::Snapshot toDo = app.snapshot();
        report("left from a game that's done goes to the top of what's to do, not its last game",
               done.views[0] == "Done" && done.rows.size() == 2 && toDo.views[0] == "To do" && toDo.rows.size() > 1 && toDo.focus == 0,
               format("%s with %d, then %s, on %d of %d", done.views[0].c_str(), (int)done.rows.size(), toDo.views[0].c_str(), toDo.focus, (int)toDo.rows.size()));
        person.shot("todo_from_done");
    }

    // On the overview, the games under a line take the pointer as the lines do. Down from the line goes onto them, A opens their list with
    // the pointer on the game, X does just that game, and a tap puts the pointer on one, a second tap opening it.
    {
        std::string data = folder + "/demo_overview";
        sys::removeTree(data);
        sys::makeDirectories(data + "/data");
        sys::makeDirectories(data + "/sd");
        writeText(data + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\n");
        DemoConsole console;
        DemoConsole::writeAnalysis(data + "/data/analysis.txt", console, {1, 5});
        HostPlatform platform(data, keys, &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.looksAtOverview = true;
        person.waitUntilIdle();
        auto pointedAt = [&] {
            App::Snapshot now = app.snapshot();
            return now.overviewFocus >= 0 && now.overviewFocus < (int)now.overviewStops.size() ? now.overviewStops[(size_t)now.overviewFocus] : App::Snapshot::Stop();
        };
        auto lineText = [&](const App::Snapshot::Stop& stop) {
            App::Snapshot now = app.snapshot();
            return stop.line >= 0 && stop.line < (int)now.overviewLines.size() ? now.overviewLines[(size_t)stop.line].text : std::string();
        };
        auto focusedRow = [&] {
            App::Snapshot now = app.snapshot();
            return now.focus >= 0 && now.focus < (int)now.rows.size() ? now.rows[(size_t)now.focus].name : std::string("nothing");
        };
        auto ticks = [&] {
            std::string all;
            for (auto& row : app.snapshot().all)
                all += row.ticked ? "1" : "0";
            return all;
        };
        auto tap = [&](const App::Snapshot::Stop& stop) {
            InputState touch;
            touch.touching = true;
            touch.touchX = stop.x + stop.w / 2;
            touch.touchY = stop.y + stop.h / 2;
            person.frame(touch);
            person.frame();
            person.settle(20);
        };
        std::vector<App::Snapshot::Stop> games;
        for (auto& stop : app.snapshot().overviewStops) {
            if (stop.tab == 0 && !stop.game.empty())
                games.push_back(stop);
        }
        // The ones saving the most, as many as there's room for above the lines at the card's bottom.
        int shownOnCard = 0;
        for (auto& line : app.snapshot().overviewLines)
            shownOnCard = line.tab == 0 && line.kind == "ToDo" ? line.shown : shownOnCard;
        // The cards don't list games: what's to do is said in figures and a bar, and Choose games opens the list.
        (void)shownOnCard;
        report("the cards say what's to do without a list of games", games.empty(), format("%d game stops", (int)games.size()));
        if (games.size() >= 2) {
            person.press(ButtonDown);
            report("down from the line goes onto the first of them", pointedAt().game == games[0].game, pointedAt().game + " for " + games[0].game);
            person.press(ButtonDown);
            report("and down again onto the next", pointedAt().game == games[1].game, pointedAt().game + " for " + games[1].game);
            person.shot("overview_on_game");
            std::string before = ticks();
            person.press(ButtonX);
            App::Snapshot asked = app.snapshot();
            report("X on a game does what the card's button does, as the button shows", startsWith(asked.dialog, "Compress these"), asked.dialog);
            person.press(ButtonB);
            person.settle();
            report("and saying no leaves the ticks as they were, on the overview", ticks() == before && app.snapshot().overview);
            person.press(ButtonA);
            App::Snapshot opened = app.snapshot();
            report("A on a game opens its list on what's to do, with the pointer on it", !opened.overview && opened.tab == 0 && opened.views[0] == "To do" && focusedRow() == games[1].game,
                   opened.views[0] + ", " + focusedRow());
            person.shot("list_from_overview_game");
            person.press(ButtonL);
            report("L goes back to the overview, still on the game", app.snapshot().overview && pointedAt().game == games[1].game, pointedAt().game);
            // The pointer is on the second, so the first is the one to tap.
            const App::Snapshot::Stop other = games[0];
            tap(other);
            report("a tap on a game puts the pointer on it", app.snapshot().overview && pointedAt().game == other.game, pointedAt().game);
            tap(other);
            report("and a second tap opens its list on it", !app.snapshot().overview && focusedRow() == other.game, focusedRow());
            person.press(ButtonL);
            for (int i = 0; i < 6; i++)
                person.press(ButtonDown);
            report("down past the games goes on to what's done, at the bottom of the card, and stops there", pointedAt().game.empty() && lineText(pointedAt()) == "2 done",
                   pointedAt().game + lineText(pointedAt()));
            // Above it, the games a first look can't vouch for, which Thorough analysis measures. A on it says compressing leaves them as they are,
            // and how analysis can measure them by itself.
            person.press(ButtonUp);
            report("above that, a line counts the games that may save more", lineText(pointedAt()) == "1 may save more: Thorough analysis measures it", lineText(pointedAt()));
            person.shot("overview_on_not_sure");
            person.press(ButtonA);
            App::Snapshot said = app.snapshot();
            report("and A on it says compressing leaves it as it is, and how analysis can measure it by itself", said.dialog == "A game may save more" &&
                   said.dialogText.find("compressing leaves it as it is") != std::string::npos && said.dialogText.find("Analysis, in Settings") != std::string::npos,
                   said.dialog + ": " + said.dialogText);
            person.shot("overview_measure_said");
            person.press(ButtonB);
            person.settle();
        }
    }

    // What 1.4.3 worked out, as it wrote it. Since then, a piece of the original game that an update holds more than once is stored once, and
    // game data under 1 MB is left as it is, so its answers for a game with an update or DLC, with that little game data, or with little or nothing
    // to gain, are worked out again. The rest are still good, as is anything worked out with compression off, and whether a game was rebuilt. The
    // pretend console can't be read, so a game that's worked out again can't be analyzed, which doesn't matter here.
    {
        std::string data = folder + "/demo_previous";
        sys::removeTree(data);
        sys::makeDirectories(data + "/data");
        sys::makeDirectories(data + "/sd");
        writeText(data + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\n");
        DemoConsole console;
        auto& games = DemoConsole::games();
        std::string text;
        // Tiny Tunes has under 1 MB of game data, and Animal Gardens, with its DLC, saves plenty. Celestial Peak was already compressed, which
        // is looked at again, for what it freed and which version made it.
        for (size_t i = 0; i < games.size(); i++)
            text += DemoConsole::answerFor(console, i, i == 11 ? 0.3 : games[i].ratio, i == 5, "4|", "9|65536", i == 9 ? 900000 : -1);
        std::string offAnswer = DemoConsole::answerFor(console, 3, 0.01, false, "4|", "0|0");
        std::string rebuilt = DemoConsole::fingerprintOf(console.describe(DemoConsole::idOf(0)));
        std::string offKey = "5" + offAnswer.substr(1, offAnswer.find('\t'));
        // The first time with nothing else remembered, and then with the list as it was, whose games are only known to have an update or DLC
        // once they've been looked at again.
        for (const char* when : {"with nothing else remembered", "with the list remembered from last time"}) {
            if (std::string(when).find("last time") != std::string::npos)
                report("the list from the first time is there to start from", sys::exists(data + "/data/list.cache"));
            for (const char* where : {"/data/analysis.txt", "/config/analysis.txt"})
                sys::removeFile(data + where);
            writeText(data + "/data/analysis.txt", text + offAnswer + "4|rebuilt|" + rebuilt + "\t0\n");
            {
                HostPlatform platform(data, keys, &console);
                App app(platform);
                app.start();
                Person person(app, shots);
                person.looksAtOverview = true;
                person.waitUntilIdle();
                App::Snapshot s = app.snapshot();
                std::string kept, again, wrong;
                for (size_t i = 0; i < games.size(); i++) {
                    if (*games[i].blocked)
                        continue;
                    const App::FullRow* row = nullptr;
                    for (auto& r : s.all) {
                        if (r.tab == 0 && r.key == format("%016llx", (unsigned long long)DemoConsole::idOf(i)))
                            row = &r;
                    }
                    bool stillGood = i == 1 || i == 3 || i == 7;
                    bool recalled = row && row->hasEstimate;
                    (recalled ? kept : again) += std::string(games[i].name).substr(0, 14) + "; ";
                    if (!row || recalled != stillGood)
                        wrong += format("%s %s; ", games[i].name, recalled ? "was kept" : "wasn't kept");
                }
                report(std::string("answers 1.4.3 worked out are kept where nothing since changes them, and worked out again where something could, ") + when, wrong.empty(),
                       wrong + "| kept: " + kept + "| again: " + again);
                person.shot("previous_answers");
            }
            std::string saved = readText(data + "/data/analysis.txt");
            report(std::string("what's kept is saved as this version's, compression off and rebuilt too, and none is left as the version before's, ") + when,
                   saved.rfind("4|", 0) != 0 && saved.find("\n4|") == std::string::npos && saved.find(offKey) != std::string::npos && saved.find("5|rebuilt|" + rebuilt + "\t0\n") != std::string::npos,
                   saved);
        }
    }

    // No keys yet.
    {
        std::string data = folder + "/demo_nokeys";
        sys::removeTree(data);
        sys::makeDirectories(data);
        DemoConsole console;
        HostPlatform platform(data, data + "/prod.keys", &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.settle();
        person.shot("nokeys");
        report("no keys, and it says so", app.snapshot().screen == "NoKeys");
    }

    // The console's services can't be had.
    {
        std::string data = folder + "/demo_noconsole";
        sys::removeTree(data);
        sys::makeDirectories(data + "/sd");
        HostPlatform platform(data, keys, nullptr);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.looksAtOverview = true;
        person.waitUntilIdle();
        person.shot("noconsole_overview");
        goToTab(person, app, 1);
        person.shot("noconsole_files");
        person.press(ButtonL);
        person.shot("noconsole_installed");
    }

    // A game its developer compressed, worth compressing again (Portal Knights Remastered), is to do, but never ticked by itself, as its
    // updates then need its original: its line, the overview and the question say so, compressing or repacking. One that isn't worth it
    // (Dark Chronicles IV, measured) is under Done, as any other game is.
    for (bool compress : {true, false}) {
        std::string data = folder + (compress ? "/demo_developer" : "/demo_developer_repack");
        sys::removeTree(data);
        sys::makeDirectories(data + "/data");
        sys::makeDirectories(data + "/sd");
        writeText(data + "/data/settings.txt", std::string("welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\n") + (compress ? "" : "compress=0\n"));
        DemoConsole console;
        DemoConsole::writeDeveloperAnalysis(data + "/data/analysis.txt", console);
        HostPlatform platform(data, keys, &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.looksAtOverview = true;
        person.waitUntilIdle();
        const std::string developer = "Portal Knights Remastered", notWorth = "Dark Chronicles IV";
        auto rowOf = [&](const std::string& name) {
            App::FullRow found;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 0 && row.name == name)
                    found = row;
            }
            return found;
        };
        if (compress) {
            std::string line;
            for (auto& each : app.snapshot().overviewLines) {
                if (each.tab == 0 && each.kind == "Developer")
                    line = each.text;
            }
            person.shot("developer_overview");
            report("the overview has a line for the game its developer compressed, which isn't ticked", line == "1 not ticked: its updates would then need the original game", line);
            App::FullRow row = rowOf(developer);
            report("worth compressing again, it's to do, unticked, and its line says its updates then need its original",
                   row.inToDo && !row.ticked && row.second == "Its updates would then need the original game",
                   format("to do %d, ticked %d: ", (int)row.inToDo, (int)row.ticked) + row.second);
            App::FullRow low = rowOf(notWorth);
            report("one its developer compressed that isn't worth it is under Done, saying so as any other game does",
                   low.inDone && !low.ticked && startsWith(low.second, "Not worth it"), format("done %d: ", (int)low.inDone) + low.second);
            // Its line opens the list on that game, whose own line says why it isn't ticked, rather than at the top of To do.
            App::Snapshot home = app.snapshot();
            for (auto& stop : home.overviewStops) {
                if (stop.tab != 0 || stop.line < 0 || stop.line >= (int)home.overviewLines.size() || home.overviewLines[(size_t)stop.line].kind != "Developer")
                    continue;
                InputState touch;
                touch.touching = true;
                touch.touchX = stop.x + stop.w / 2;
                touch.touchY = stop.y + stop.h / 2;
                person.frame(touch);
                person.frame();
                person.settle(20);
                // A tap puts the pointer on it, and A opens it.
                if (app.snapshot().overview)
                    person.press(ButtonA);
                break;
            }
            App::Snapshot opened = app.snapshot();
            std::string onRow = opened.focus >= 0 && opened.focus < (int)opened.rows.size() ? opened.rows[(size_t)opened.focus].name : std::string("nothing");
            report("its line opens the list on that game", opened.screen == "Main" && opened.tab == 0 && onRow == developer, opened.screen + ", " + onRow);
        }
        // Ticked by hand, X asks first, saying what it means for its updates.
        goToTab(person, app, 0);
        for (int i = 0; i < 3 && app.snapshot().views[0] != "Everything"; i++)
            person.press(ButtonRight);
        int at = -1;
        App::Snapshot listed = app.snapshot();
        for (int i = 0; i < (int)listed.rows.size(); i++) {
            if (listed.rows[(size_t)i].name == developer)
                at = i;
        }
        for (int i = 0; i < 40 && at >= 0 && app.snapshot().focus != at; i++)
            person.press(app.snapshot().focus < at ? ButtonDown : ButtonUp);
        if (!rowOf(developer).ticked)
            person.press(ButtonA);
        bool tickedByHand = rowOf(developer).ticked;
        person.press(ButtonX);
        App::Snapshot asked = app.snapshot();
        std::string said = developer + (compress ? ": once it's compressed again here, its updates need the original game file."
                                                 : ": once it's repacked here, its updates need the original game file.");
        person.shot(compress ? "developer_asked" : "developer_asked_repack");
        report(std::string(compress ? "compressing" : "repacking") + " it, ticked by hand, the question says its updates then need its original",
               at >= 0 && tickedByHand && asked.dialogText.find(said) != std::string::npos, asked.dialog + ": " + asked.dialogText);
        person.press(ButtonB);
        person.settle();
    }
    printf("%d passed, %d failed\n", g_passes, g_failures);
    return g_failures > 0 ? 1 : 0;
}

/// A look at what text comes to with fonts of every kind of outline. The console's own fonts can't be had here.
int runFonts(const std::string& shots) {
    std::vector<u32> pixels(1280 * 720);
    Canvas canvas(pixels.data(), 1280, 720, 1280);
    canvas.clear(Color{27, 29, 32});
    static const char* const paths[] = {"C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/Crimson-Roman.otf", "C:/Windows/Fonts/NotoSansJP-Regular.otf"};
    float y = 40;
    bool allRead = true;
    for (const char* path : paths) {
        Bytes data = readWhole(path);
        Font font;
        font.addFace(data.data(), data.size());
        allRead = allRead && font.hasFaces();
        Color text{238, 240, 242};
        canvas.text(font, 40, y, path, 15, Color{163, 170, 178});
        y += 34;
        canvas.text(font, 40, y, "The Legend of the Hollow Crown: Tears of Time 0123456789", 27, text);
        y += 30;
        canvas.text(font, 40, y, "Version 1.2.1 with its update  \xC2\xB7  2 DLC  \xC2\xB7  On the SD card  (2.20 GB, 51%)", 15, text);
        y += 30;
        canvas.text(font, 40, y, "Compressing the game data", 20, text, true);
        y += 34;
        canvas.text(font, 40, y, "\xE3\x82\xBC\xE3\x83\xAB\xE3\x83\x80\xE3\x81\xAE\xE4\xBC\x9D\xE8\xAA\xAC \xE3\x81\x82\xE3\x81\x84\xE3\x81\x86 abc", 24, text);
        y += 72;
    }
    report("fonts of every kind can be read", allRead);
    writePng(shots + "/fonts.png", pixels.data(), 1280, 720);
    return g_failures > 0 ? 1 : 0;
}

/// Draws the icon the app shows on the home screen of the homebrew menu, and saves it as a JPEG.
int writeIcon(const std::string& path) {
    constexpr int Size = 256;
    std::vector<u32> pixels(Size * Size);
    Canvas c(pixels.data(), Size, Size, Size);
    c.clear(Color{27, 29, 32});
    const Color teal{45, 190, 172};
    const Color pale{226, 244, 241};

    // A tall stack of data, squeezed down to a short one.
    int width[] = {150, 150, 150};
    for (int i = 0; i < 3; i++)
        c.fillRound(Rect{(Size - width[i]) / 2, 44 + i * 24, width[i], 16}, 5, pale.withAlpha(90 + i * 30));
    c.line(128, 120, 128, 150, 9, teal);
    c.line(128, 158, 106, 134, 9, teal);
    c.line(128, 158, 150, 134, 9, teal);
    c.fillRound(Rect{53, 172, 150, 30}, 9, teal);

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IWICImagingFactory* factory = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
        return 1;
    std::wstring wide(path.begin(), path.end());
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* properties = nullptr;
    bool ok = SUCCEEDED(factory->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(wide.c_str(), GENERIC_WRITE)) && SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) && SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) && SUCCEEDED(encoder->CreateNewFrame(&frame, &properties));
    if (ok) {
        PROPBAG2 option = {};
        wchar_t name[] = L"ImageQuality";
        option.pstrName = name;
        VARIANT value;
        VariantInit(&value);
        value.vt = VT_R4;
        value.fltVal = 0.95f;
        properties->Write(1, &option, &value);
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        Bytes bgr((size_t)Size * Size * 3);
        for (int i = 0; i < Size * Size; i++) {
            u32 p = pixels[(size_t)i];
            bgr[(size_t)i * 3] = (u8)(p >> 16);
            bgr[(size_t)i * 3 + 1] = (u8)(p >> 8);
            bgr[(size_t)i * 3 + 2] = (u8)p;
        }
        ok = SUCCEEDED(frame->Initialize(properties)) && SUCCEEDED(frame->SetSize(Size, Size)) && SUCCEEDED(frame->SetPixelFormat(&format)) && SUCCEEDED(frame->WritePixels(Size, Size * 3, (UINT)bgr.size(), bgr.data())) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    }
    if (properties)
        properties->Release();
    if (frame)
        frame->Release();
    if (encoder)
        encoder->Release();
    if (stream)
        stream->Release();
    factory->Release();
    printf(ok ? "wrote %s\n" : "couldn't write %s\n", path.c_str());
    return ok ? 0 : 1;
}

/// How much memory the hash tree of a very large game takes, which only has to be there once. A game of 160 GB comes to a good 300 MB of it.
int runHashTree(int gigabytes) {
    i64 bytes = (i64)gigabytes << 30;
    Bytes data(1 << 20);
    PROCESS_MEMORY_COUNTERS before = {};
    GetProcessMemoryInfo(GetCurrentProcess(), &before, sizeof(before));
    IvfcBuilder builder;
    builder.expect(bytes);
    for (i64 done = 0; done < bytes; done += (i64)data.size())
        builder.add(data.data(), data.size());
    IvfcResult result = builder.finish(bytes, true);
    PROCESS_MEMORY_COUNTERS after = {};
    GetProcessMemoryInfo(GetCurrentProcess(), &after, sizeof(after));
    i64 levels = (i64)result.hashLevels.size();
    i64 peak = (i64)after.PeakPagefileUsage - (i64)before.PagefileUsage;
    printf("  %d GB of data: %lld MB of hash levels, %lld MB at the most\n", gigabytes, (long long)(levels >> 20), (long long)(peak >> 20));
    report("the size of the hash levels is what it should be", levels == IvfcBuilder::hashLevelsSize(bytes));
    report("and they only had to be in memory once", peak < levels + levels / 8, format("%lld MB", (long long)(peak >> 20)));
    return g_failures > 0 ? 1 : 0;
}

/// Everything from start to finish, with real games, on the pretend console.
int runReal(const std::string& keys, const std::string& folder, const std::string& shots, const std::vector<std::string>& nsps) {
    Keyset keyset;
    keyset.load(keys);

    std::string root = folder + "/real";
    sys::removeTree(root);
    sys::makeDirectories(root + "/sd/games");

    // What a keys file without the keys each master key leads to has worked out for it is the same as what Lockpick would have written.
    // Only compared, never shown.
    {
        std::string kept;
        int left = 0;
        std::string text = readText(keys);
        for (size_t start = 0; start < text.size();) {
            size_t end = text.find('\n', start);
            if (end == std::string::npos)
                end = text.size();
            std::string line = text.substr(start, end - start);
            start = end + 1;
            std::string name = line.substr(0, line.find('='));
            bool derived = (name.rfind("key_area_key_", 0) == 0 || name.rfind("titlekek_", 0) == 0) && name.find("source") == std::string::npos;
            if (derived)
                left++;
            else
                kept += line + "\n";
        }
        sys::makeDirectories(root + "/fewer_keys");
        writeText(root + "/fewer_keys/prod.keys", kept);
        Keyset fewer;
        fewer.load(root + "/fewer_keys/prod.keys");
        int compared = 0, same = 0;
        for (int generation = 0; generation < 0x40; generation++) {
            for (int kind = 0; kind < 3; kind++) {
                const u8* full = keyset.keyAreaKey(kind, generation);
                if (!full)
                    continue;
                compared++;
                const u8* worked = fewer.keyAreaKey(kind, generation);
                same += worked && memcmp(full, worked, 16) == 0 ? 1 : 0;
            }
            if (const u8* full = keyset.titleKek(generation)) {
                compared++;
                const u8* worked = fewer.titleKek(generation);
                same += worked && memcmp(full, worked, 16) == 0 ? 1 : 0;
            }
        }
        report("keys left out of the file are worked out from the master keys, the same as Lockpick's", left > 0 && compared > 0 && same == compared, format("%d of %d, %d lines left out", same, compared, left));
        sys::removeTree(root + "/fewer_keys");
    }
    std::string consoleFolder = root + "/console";

    auto appearance = [&](SimConsole& console) {
        for (auto& path : nsps) {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(path));
            set.group();
            for (auto& job : set.jobs) {
                u64 application = job.isBaseGame() ? job.main->meta.titleId : job.main->meta.linkedId();
                if (job.isBaseGame() && !job.titleName.empty())
                    console.setAppearance(application, job.titleName, readTitleIcon(job));
            }
        }
    };

    auto freshConsole = [&] {
        sys::removeTree(consoleFolder);
        wipeData(root);
        auto console = std::make_unique<SimConsole>(consoleFolder, keyset);
        console->install(nsps, Storage::Sd);
        appearance(*console);
        return console;
    };

    auto healthy = [&](SimConsole& console, const std::string& when) {
        std::string problem = console.checkConsistent(keyset);
        report(when + ": every game is whole", problem.empty(), problem);
        auto stray = console.strayFiles();
        report(when + ": nothing left lying around", stray.empty(), stray.empty() ? "" : stray[0]);
        report(when + ": no journal left", !sys::exists(root + "/data/journal/journal.txt"));
    };

    // A compressed copy whose data is used again far behind where it's stored, as a big game's is, installed the way a PC's copy is: kept as
    // it's stored. Its game data is read once and checked as it's written. When it was checked first, in the game data's order, every repeat
    // sent the hash check back one 4 MB window and then forward again, and a 12 GB game asked for 44 GB over the USB cable.
    auto checkedOnce = [&] {
        std::string work = root + "/checked_once";
        sys::removeTree(work);
        sys::makeDirectories(work);
        std::string folder;
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps[0]));
            set.group();
            folder = extractTitle(set.jobs.at(0), set, work + "/extracted").path;
        }
        sys::removeTree(folder + "/romfs");
        sys::makeDirectories(folder + "/romfs");
        // 8 MB that doesn't compress, then 8 MB more in which every other 128 KB is a piece of the first 8 MB again, each from further on.
        constexpr size_t First = 8 << 20, Piece = 128 << 10;
        Bytes data(2 * First);
        u64 state = 0x9E3779B97F4A7C15ull;
        for (size_t at = 0; at + 8 <= data.size(); at += 8) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            memcpy(&data[at], &state, 8);
        }
        for (size_t i = 0; i < First / (2 * Piece); i++)
            memcpy(&data[First + i * 2 * Piece], &data[i * 2 * Piece], Piece);
        {
            sys::File out(folder + "/romfs/data.bin", sys::File::Mode::Create);
            out.write(0, data.data(), data.size());
        }
        std::string copy = work + "/copy.nsp";
        {
            ExtractedGame game = ExtractedGame::open(folder);
            NspOutput nsp(copy, game.contentCount(), 0, true);
            TitleConverter(ConvertOptions(), keyset).build(game, nsp);
        }
        // Where the game data is in the copy: which file in it, and where its section starts and ends in that file.
        std::string dataNca;
        i64 sectionStart = 0, sectionSize = 0, dataMiddle = 0;
        {
            TitleSet set(keyset);
            auto archive = std::make_shared<FileArchive>(copy);
            set.add(archive);
            set.group();
            for (auto& content : set.jobs.at(0).contents) {
                for (int i : content.sectionsInFileOrder()) {
                    SectionSource source = {};
                    if (content.type != Cnmt::ContentTypeProgram || !content.sectionAt(i, source) || source.section->fsType() != NcaFsSection::FsRomFs)
                        continue;
                    const Archive::Entry* entry = archive->find(source.owner->name());
                    if (!entry)
                        continue;
                    dataNca = entry->name;
                    sectionStart = source.section->offset;
                    sectionSize = source.section->size;
                    dataMiddle = entry->offset + sectionStart + source.section->dataLevelOffset() + source.section->dataLevelSize() / 2;
                }
            }
        }
        auto counted = std::make_shared<CountingArchive>(copy, dataNca, sectionStart, sectionStart + sectionSize);
        {
            TitleSet set(keyset);
            set.add(counted);
            set.group();
            ConvertOptions options;
            options.keepCompressed = true;
            NspOutput nsp(work + "/installed.nsp", (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
        }
        // Checked as it's written, in the one read. Its hash levels are read again when it's opened, which comes to little.
        report("a compressed copy's game data kept as it is is read once, checked as it's written",
               sectionSize > 0 && *counted->watched < sectionSize * 5 / 4,
               format("%lld bytes asked of a %lld-byte section", (long long)counted->watched->load(), (long long)sectionSize));

        // The same copy with a byte of its game data changed, installed as a PC's copy is: the job stops on it, and what was written of it
        // goes, so the console is as it was.
        std::string damaged = work + "/damaged.nsp";
        {
            Bytes bytes = readWhole(copy);
            report("the damaged copy has a byte of its game data changed", dataMiddle > 0 && dataMiddle < (i64)bytes.size(), format("at %lld", (long long)dataMiddle));
            if (dataMiddle > 0 && dataMiddle < (i64)bytes.size())
                bytes[(size_t)dataMiddle] ^= 0x5A;
            sys::File out(damaged, sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        SimConsole console(work + "/console", keyset);
        std::string error;
        try {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(damaged));
            set.group(true);
            ConvertOptions options;
            options.keepCompressed = true;
            const TitleJob& job = set.jobs.at(0);
            InstalledGame game = console.describe(job.main->meta.titleId);
            game.applicationId = job.main->meta.titleId;
            Replacer(console, work + "/journal").run(game, job, options, keyset, Storage::Sd);
        } catch (const ToolError& e) {
            error = e.what();
        }
        report("one with damaged game data stops as it's written, saying it's damaged", error.find("damaged") != std::string::npos, error);
        std::string problem = console.checkConsistent(keyset);
        auto stray = console.strayFiles();
        report("and leaves nothing of it on the console", problem.empty() && stray.empty() && console.listApplications().empty(),
               problem + (stray.empty() ? "" : "; " + stray[0]) + format("; %d games", (int)console.listApplications().size()));
        sys::removeTree(work);
    };

    auto pcInstall = [&] {
        checkedOnce();
        const char* share = getenv("HBP_TEST_PC_SHARE");
        if (getenv("HBP_TEST_PC") && *getenv("HBP_TEST_PC") && share && *share) {
            wipeData(root);
            const std::string& alone = nsps.size() > 2 ? nsps[2] : nsps[0];
            // The game, and its update and DLC when there are some, which the list groups under it.
            std::vector<std::pair<std::string, std::string>> shared{{alone, "from the pc.nsp"}};
            if (nsps.size() > 4) {
                shared.emplace_back(nsps[3], "from the pc update.nsp");
                shared.emplace_back(nsps[4], "from the pc dlc.nsp");
            }
            for (auto& file : shared) {
                Bytes bytes = readWhole(file.first);
                sys::File out(std::string(share) + "/" + file.second, sys::File::Mode::Create);
                out.write(0, bytes.data(), bytes.size());
            }
            // Nothing else on the list, and the settings as they are to begin with: PCs are looked in, and game files get installed.
            sys::removeTree(root + "/sd/games");
            sys::makeDirectories(root + "/sd/games");
            writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\nwritelog=1\n");
            SimConsole console(root + "/console8", keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            std::vector<int> fromPc;
            std::string listed;
            auto rows = app.snapshot().rows;
            for (int i = 0; i < (int)rows.size(); i++) {
                listed += rows[(size_t)i].name + " / " + rows[(size_t)i].detail + "; ";
                if (rows[(size_t)i].detail.find("On Test-PC") != std::string::npos)
                    fromPc.push_back(i);
            }
            report("what the PC shares is on the list of game files, as one game", fromPc.size() == 1, listed);
            person.shot("real_files_from_pc");
            std::string log = readText(root + "/data/log.txt");
            // An older PC can't say, and then the console reads the files itself, which the tests run both ways.
            printf("  The PC %s the game\n", log.find("Analyzed on the PC") != std::string::npos ? "analyzed" : "didn't analyze");
            report("and it's been analyzed", !fromPc.empty() && rows[(size_t)fromPc[0]].hasEstimate, listed);
            if (!fromPc.empty()) {
                for (int step = 0; step < fromPc[0]; step++)
                    person.press(ButtonDown);
            }
            chooseInMenu(person, app, "Install this game");
            bool asked = person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 120);
            report("installing from the PC asks first", asked, app.snapshot().dialog);
            double started = sys::now();
            person.press(ButtonA);
            person.waitUntilIdle();
            report("and it installs over the network", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
            printf("  Installing took %.1f s\n", sys::now() - started);
            std::string problem = console.checkConsistent(keyset);
            std::string what = problem;
            for (auto& line : app.snapshot().results)
                what += "; " + line;
            report("whole", problem.empty() && console.listApplications().size() == 1, what);
            person.press(ButtonA);
            person.waitUntilIdle();
            person.settle();
            bool stillThere = false;
            for (auto& row : app.snapshot().rows)
                stillThere = stillThere || row.detail.find("On Test-PC") != std::string::npos;
            report("once it's installed compressed, there's nothing left to do with it, so it's off the list", !stillThere, format("%d hidden", app.snapshot().compressedHidden));

            // The same PC on a cable as well, which the host build reaches over the network underneath.
            _putenv_s("HBP_TEST_PC_CABLE", "1");
            auto found = remote::peers();
            report("a PC on both the cable and the network is only looked in on the cable", found.size() == 1 && found[0].id == "USB",
                found.empty() ? "none" : found[0].id + format(" and %d more", (int)found.size() - 1));
            // What it shares is in a folder named after the one shared.
            std::string onCable = "pc:USB/";
            for (auto& entry : remote::list(onCable)) {
                if (entry.isDirectory) {
                    onCable += entry.name + "/" + shared[0].second;
                    break;
                }
            }
            {
                remote::RemoteFile file(onCable, remote::fileSize(onCable));
                u8 first[4] = {};
                file.read(0, first, sizeof(first));
                report("and its games are read through the cable", memcmp(first, "PFS0", 4) == 0);
            }
            // All of a file, from front to back as installing reads it: through the cable the next piece is asked for while one is worked on,
            // and with Wi-Fi first a PC on both is read over the network. Either way it's what the PC has, and the log says how it came.
            struct Said : JobSink {
                sys::Mutex mutex;
                std::string text;
                void message(const std::string& line) override {
                    sys::Lock lock(mutex);
                    text += line + "\n";
                }
            } said;
            auto readAll = [&](const std::string& path) {
                setSink(&said);
                Bytes got;
                {
                    remote::RemoteFile whole(path, remote::fileSize(path));
                    got.resize((size_t)std::max<i64>(whole.size(), 0));
                    constexpr i64 Chunk = 1 << 20;
                    for (i64 at = 0; at < whole.size(); at += Chunk)
                        whole.read(at, got.data() + at, (size_t)std::min<i64>(Chunk, whole.size() - at));
                }
                setSink(nullptr);
                return got;
            };
            Bytes original = readWhole(alone);
            report("all of a game read through the cable, a piece ahead, is what the PC has", readAll(onCable) == original, format("%lld bytes", (long long)original.size()));
            report("and the log says it came through the cable, and how fast", original.size() < (16u << 20) || said.text.find("from the PC on the USB cable") != std::string::npos, said.text);
            remote::setWifiFirst(true);
            remote::forgetLinks();
            auto wifi = remote::peers();
            report("with Wi-Fi first, a PC on both is only looked in over the network", wifi.size() == 1 && wifi[0].id == "Test-PC",
                wifi.empty() ? "none" : wifi[0].id + format(" and %d more", (int)wifi.size() - 1));
            std::string overNetwork = "pc:Test-PC/" + onCable.substr(std::string("pc:USB/").size());
            said.text.clear();
            report("and all of it read over the network is what the PC has", readAll(overNetwork) == original);
            report("and the log says it came over the network", original.size() < (16u << 20) || said.text.find("Test-PC, over the network") != std::string::npos, said.text);
            remote::setWifiFirst(false);
            remote::forgetLinks();
            auto withoutCable = remote::peers(false);
            report("with the cable left out of where to look, it's on the network again", withoutCable.size() == 1 && withoutCable[0].id == "Test-PC");
            _putenv_s("HBP_TEST_PC_CABLE", "");

            // The same game on the SD card as well, on a console without it: that's the copy used, and the PC's is noted on it.
            {
                Bytes bytes = readWhole(alone);
                sys::File out(root + "/sd/games/on the sd card.nsp", sys::File::Mode::Create);
                out.write(0, bytes.data(), bytes.size());
            }
            sys::removeTree(root + "/console9");
            SimConsole other(root + "/console9", keyset);
            HostPlatform otherPlatform(root, keys, &other);
            App both(otherPlatform);
            both.start();
            Person looking(both, shots);
            looking.waitUntilIdle();
            goToTab(looking, both, 1);
            looking.waitUntilIdle();
            looking.settle();
            std::string seen;
            int onSd = 0, onPc = 0, noted = 0;
            for (auto& row : both.snapshot().rows) {
                seen += row.name + " / " + row.detail + format(" (%d notes); ", row.notes);
                onSd += row.detail.find("On the SD card") != std::string::npos;
                onPc += row.detail.find("On Test-PC") != std::string::npos;
                noted += row.notes;
            }
            report("a game on the SD card and on a PC is listed once, from the SD card, with the other copy noted", onSd == 1 && onPc == 0 && noted > 0, seen);
            sys::removeFile(root + "/sd/games/on the sd card.nsp");
            for (auto& file : shared)
                sys::removeFile(std::string(share) + "/" + file.second);
        }
    };

    // Which way through to a PC wins, when there's more than one.
    {
        auto peer = [](const char* id, const char* machine) { return remote::Peer{id, id, nullptr, machine}; };
        std::vector<remote::Peer> both{peer("Desk", "Desk"), peer("Laptop", "Laptop"), peer("USB", "Desk")};
        remote::keepOneWayEach(both);
        report("a PC on the cable isn't listed over the network as well, while another PC is",
            both.size() == 2 && both[0].id == "Laptop" && both[1].id == "USB");
        std::vector<remote::Peer> unnamed{peer("Desk", "Desk"), peer("USB", "")};
        remote::keepOneWayEach(unnamed);
        report("a PC on the cable that hasn't said its name leaves the network ones alone", unnamed.size() == 2);
        remote::setWifiFirst(true);
        std::vector<remote::Peer> wifi{peer("Desk", "Desk"), peer("Laptop", "Laptop"), peer("USB", "Desk")};
        remote::keepOneWayEach(wifi);
        report("with Wi-Fi first, a PC on both is only listed over the network", wifi.size() == 2 && wifi[0].id == "Desk" && wifi[1].id == "Laptop");
        std::vector<remote::Peer> cableOnly{peer("Laptop", "Laptop"), peer("USB", "Desk")};
        remote::keepOneWayEach(cableOnly);
        report("and a PC only on the cable is still listed", cableOnly.size() == 2 && cableOnly[1].id == "USB");
        remote::setWifiFirst(false);
    }

    // Pictures inside games, as Look inside shows them: PNGs with each of the five ways a row can be stored and the colour types games use,
    // a BMP, and the size of a JPEG, which the console's own decoder needs told.
    {
        auto png = [](u32 width, u32 height, int depth, int colour, const Bytes& rows, const Bytes& palette) {
            Bytes out = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
            auto chunk = [&](const char* type, const Bytes& body) {
                u32 n = (u32)body.size();
                Bytes head = {(u8)(n >> 24), (u8)(n >> 16), (u8)(n >> 8), (u8)n, (u8)type[0], (u8)type[1], (u8)type[2], (u8)type[3]};
                out.insert(out.end(), head.begin(), head.end());
                out.insert(out.end(), body.begin(), body.end());
                out.insert(out.end(), 4, 0);
            };
            chunk("IHDR", Bytes{(u8)(width >> 24), (u8)(width >> 16), (u8)(width >> 8), (u8)width, (u8)(height >> 24), (u8)(height >> 16), (u8)(height >> 8),
                                (u8)height, (u8)depth, (u8)colour, 0, 0, 0});
            if (!palette.empty())
                chunk("PLTE", palette);
            // A zlib stream holding the rows as one stored Deflate block.
            size_t n = rows.size();
            Bytes z = {0x78, 0x01, 0x01, (u8)n, (u8)(n >> 8), (u8)~n, (u8)(~n >> 8)};
            z.insert(z.end(), rows.begin(), rows.end());
            z.insert(z.end(), 4, 0);
            chunk("IDAT", z);
            chunk("IEND", Bytes());
            return out;
        };
        auto paeth = [](int a, int b, int c) {
            int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
            return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
        };
        // Five rows of three RGB pixels, each row stored a different way.
        constexpr int W = 3, H = 5;
        auto value = [](int x, int y, int channel) { return (u8)((x * 53 + y * 97 + channel * 71 + x * y * 13) & 255); };
        Bytes rows;
        for (int y = 0; y < H; y++) {
            int filter = y;
            rows.push_back((u8)filter);
            for (int x = 0; x < W * 3; x++) {
                int now = value(x / 3, y, x % 3);
                int a = x >= 3 ? value((x - 3) / 3, y, x % 3) : 0, b = y > 0 ? value(x / 3, y - 1, x % 3) : 0;
                int c = x >= 3 && y > 0 ? value((x - 3) / 3, y - 1, x % 3) : 0;
                int predicted = filter == 1 ? a : filter == 2 ? b : filter == 3 ? (a + b) / 2 : filter == 4 ? paeth(a, b, c) : 0;
                rows.push_back((u8)(now - predicted));
            }
        }
        Image image;
        bool decoded = decodePng(png(W, H, 8, 2, rows, Bytes()), image);
        bool right = decoded && image.w == W && image.h == H;
        for (int y = 0; right && y < H; y++) {
            for (int x = 0; x < W; x++) {
                u32 p = image.pixels[(size_t)y * W + x];
                right = right && (p & 255) == value(x, y, 0) && (p >> 8 & 255) == value(x, y, 1) && (p >> 16 & 255) == value(x, y, 2) && (p >> 24) == 255;
            }
        }
        report("a PNG is decoded, whichever way each of its rows is stored", right);
        // Two colours in a palette, a bit a pixel, and see-through grey.
        Image palette;
        bool paletted = decodePng(png(8, 1, 1, 3, Bytes{0, 0xA5}, Bytes{255, 0, 0, 0, 0, 255}), palette);
        report("and one with a palette, eight pixels to a byte", paletted && palette.w == 8 && palette.pixels[0] == 0xFFFF0000u && palette.pixels[1] == 0xFF0000FFu,
               paletted ? format("%08X %08X", palette.pixels[0], palette.pixels[1]) : std::string("not decoded"));
        Image grey;
        bool greyed = decodePng(png(1, 1, 8, 4, Bytes{0, 200, 100}, Bytes()), grey);
        report("and grey that's partly see-through", greyed && grey.pixels[0] == (200u | 200u << 8 | 200u << 16 | 100u << 24));
        Bytes broken = png(W, H, 8, 2, rows, Bytes());
        broken.resize(broken.size() - 30);
        Image none;
        report("a PNG cut short isn't taken for a picture", !decodePng(broken, none));

        // A BMP of two by two, kept bottom row first, each row padded to four bytes.
        Bytes bmp(54 + 16, 0);
        bmp[0] = 'B';
        bmp[1] = 'M';
        bmp[10] = 54;
        bmp[14] = 40;
        bmp[18] = 2;
        bmp[22] = 2;
        bmp[26] = 1;
        bmp[28] = 24;
        // Bottom row: blue, white. Top row: red, green. Each as blue, green, red.
        const u8 pixels[] = {255, 0, 0, 255, 255, 255, 0, 0, 0, 0, 255, 0, 255, 0, 0, 0};
        memcpy(bmp.data() + 54, pixels, sizeof(pixels));
        Image fromBmp;
        bool bmpRead = decodeBmp(bmp, fromBmp);
        report("a BMP is decoded the right way up", bmpRead && fromBmp.pixels[0] == 0xFF0000FFu && fromBmp.pixels[1] == 0xFF00FF00u && fromBmp.pixels[2] == 0xFFFF0000u,
               bmpRead ? format("%08X %08X %08X", fromBmp.pixels[0], fromBmp.pixels[1], fromBmp.pixels[2]) : std::string("not decoded"));
        Bytes jpeg = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x04, 0x00, 0x00, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x01, 0x2C, 0x02, 0x80, 0x03, 0, 0, 0, 0, 0, 0};
        int jw = 0, jh = 0;
        report("and a JPEG's size is found", jpegSize(jpeg, jw, jh) && jw == 640 && jh == 300, format("%d x %d", jw, jh));
    }

    // While the list of game files waits on a PC that's stopped answering, what's asked for still goes first.
    auto waitingOnPc = [&] {
        auto console = freshConsole();
        sys::removeTree(root + "/sd/games");
        // Whatever an earlier test left the settings at, PCs on the network are looked in, and afterwards the settings are as they were,
        // as what comes next looks through its lists before it's analyzing.
        std::vector<std::pair<std::string, std::string>> settingsWere;
        for (const std::string& path : {root + "/data/settings.txt", root + "/config/settings.txt"}) {
            if (!sys::exists(path))
                continue;
            std::string text = readText(path);
            settingsWere.push_back({path, text});
            size_t at = text.find("frompcnetwork=0");
            if (at != std::string::npos)
                writeText(path, text.replace(at, 15, "frompcnetwork=1"));
        }
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            std::string before = getenv("HBP_TEST_PC") ? getenv("HBP_TEST_PC") : "";
            {
                SilentPc silent(25890);
                _putenv_s("HBP_TEST_PC", "127.0.0.1:25890");
                _putenv_s("HBP_TEST_PC_NAME", "Silent-PC");
                goToTab(person, app, 1);
                person.waitUntilIdle();
                chooseInMenu(person, app, "Refresh the list");
                person.waitFor([&] { return app.snapshot().scanning; }, 10);
                sys::sleepMs(1000);
                goToTab(person, app, 0);
                report("with games ticked and game files waiting on a PC", app.snapshot().scanning && app.snapshot().dialog.empty(),
                    format("%d connections to it, %s", silent.connections(), app.snapshot().dialog.c_str()));
                double started = sys::now();
                person.press(ButtonX);
                person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
                double waited = sys::now() - started;
                report("compressing asks straight away all the same", app.snapshot().dialog.find("Compress") == 0 && waited < 5, format("%s after %.1f s", app.snapshot().dialog.c_str(), waited));
                person.press(ButtonB);
                _putenv_s("HBP_TEST_PC", before.c_str());
                _putenv_s("HBP_TEST_PC_NAME", "");
            }
            person.waitUntilIdle();
            {
                // A PC that had stopped sharing, which doesn't even answer the connection: connecting to it has to give way too. Waiting on
                // one kept a real console's app from answering for minutes. Nothing ever answers at this address, as it's kept for examples.
                _putenv_s("HBP_TEST_PC", "192.0.2.1:25891");
                _putenv_s("HBP_TEST_PC_NAME", "Gone-PC");
                goToTab(person, app, 1);
                person.waitUntilIdle();
                chooseInMenu(person, app, "Refresh the list");
                person.waitFor([&] { return app.snapshot().scanning; }, 10);
                sys::sleepMs(1000);
                goToTab(person, app, 0);
                double started = sys::now();
                person.press(ButtonX);
                person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
                double waited = sys::now() - started;
                report("with the list connecting to a PC that never answers, compressing asks straight away", app.snapshot().dialog.find("Compress") == 0 && waited < 5,
                    format("%s after %.1f s", app.snapshot().dialog.c_str(), waited));
                person.press(ButtonB);
                person.waitUntilIdle();
                report("and connecting to it gives up by itself", !app.snapshot().scanning);
                _putenv_s("HBP_TEST_PC", before.c_str());
                _putenv_s("HBP_TEST_PC_NAME", "");
            }
            person.waitUntilIdle();
        }
        for (auto& [path, text] : settingsWere)
            writeText(path, text);
    };

    // As after a power cut, but the next time the app opens, the system turns its own files down for a while, as a real console has been seen
    // to for a few seconds at start-up. That's taken to mean neither that it's being set up afresh, nor that the last job left nothing to deal with.
    auto refusedAtStart = [&] {
        auto console = freshConsole();
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            person.press(ButtonX);
            person.press(ButtonA);
            person.waitFor([&] { return app.snapshot().label.find("Checking every byte") == 0 || !app.busy(); }, 600);
            console->losePowerAt(1);
            person.waitUntilIdle();
        }
        console->losePowerAt(0);
        std::string settingsHere = root + "/data/settings.txt", journalHere = root + "/data/journal/journal.txt";
        report("a power cut while checking leaves a journal", sys::exists(journalHere));
        // The app keeps its settings in two places, and the other one isn't turned down.
        if (!sys::exists(root + "/config/settings.txt"))
            writeText(root + "/config/settings.txt", readText(settingsHere));
        _putenv_s("HBP_TEST_REFUSE", (settingsHere + "|" + journalHere).c_str());
        auto restarted = std::make_unique<SimConsole>(consoleFolder, keyset);
        appearance(*restarted);
        HostPlatform platform(root, keys, restarted.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.settle();
        person.waitUntilIdle();
        report("with its own files turned down as it opens, the welcome doesn't come back", app.snapshot().screen != "Welcome", app.snapshot().screen);
        report("it says what the last job left will be dealt with before anything is replaced", app.snapshot().dialogText.find("before anything is replaced") != std::string::npos,
            app.snapshot().dialog + ": " + app.snapshot().dialogText);
        person.shot("real_refused_at_start");
        _putenv_s("HBP_TEST_REFUSE", "");
        report("and the journal is still there", sys::exists(journalHere));
        if (!app.snapshot().dialog.empty())
            person.press(ButtonA);
        person.waitUntilIdle();
        // Once the files are let through, the next job deals with the last one first.
        person.press(ButtonX);
        person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
        bool asked = app.snapshot().dialog.find("Compress") == 0;
        report("compressing again is asked about", asked, app.snapshot().dialog);
        if (asked) {
            person.press(ButtonA);
            person.waitUntilIdle();
        }
        healthy(*restarted, "once its files are let through and a job has run");
        // Back to the list from what the job did.
        if (app.snapshot().screen == "Results") {
            person.press(ButtonA);
            person.settle();
        }

        // A folder the system turns down while the SD card is gone through is tried again at the end, and if it's still turned down, the log
        // names it rather than passing it off as empty.
        std::string turnedDown = root + "/sd/turned down";
        sys::makeDirectories(turnedDown);
        _putenv_s("HBP_TEST_REFUSE", turnedDown.c_str());
        goToTab(person, app, 1);
        person.waitUntilIdle();
        chooseInMenu(person, app, "Refresh the list");
        person.waitFor([&] { return app.snapshot().scanning; }, 10);
        person.waitUntilIdle();
        _putenv_s("HBP_TEST_REFUSE", "");
        std::string log = readText(root + "/data/log.txt");
        report("a folder the system turns down is tried again at the end", log.find("Trying 1 folders again that the system turned down") != std::string::npos);
        report("and the log names it rather than passing it off as empty", log.find("Couldn't look in 1 folders") != std::string::npos && log.find("turned down") != std::string::npos);
        sys::removeTree(turnedDown);
    };

    // The card's link to the system closed from the other end (2001-0123), as two testers' consoles had it. The first time, the card is
    // opened again over a new link and what was asked goes through (host_sys.cpp does as askCard in nx_sys.cpp); where that doesn't work,
    // or it closes again, what couldn't be saved says why in plain words, and settings that couldn't be read aren't saved over.
    auto cardStopsAnswering = [&] {
        wipeData(root);
        std::string games = root + "/sd/games", saved = root + "/sd/stopped", consoleHere = root + "/console_stopped", keptAside = root + "/games kept aside";
        sys::removeTree(keptAside);
        if (sys::isDirectory(games))
            sys::renameFile(games, keptAside);
        sys::removeTree(games);
        sys::removeTree(saved);
        sys::removeTree(consoleHere);
        sys::makeDirectories(games);
        sys::makeDirectories(saved);
        {
            Bytes bytes = readWhole(nsps.size() > 2 ? nsps[2] : nsps[0]);
            sys::File out(games + "/Stopped Test.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        sys::makeDirectories(root + "/data");
        sys::makeDirectories(root + "/config");
        // More settings is open from the start, as opening it is a save of its own.
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmoresettings=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\ncheckwritten=0\n"
                                               "hidecompressed=0\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\nfilesfolder=" + games + "\nnspfolder=" + saved + "\nend\n");
        writeText(root + "/config/settings.txt", readText(root + "/data/settings.txt"));
        auto closes = [](const char* at) { _putenv_s("HBP_TEST_CARD_CLOSES", at); };
        auto noNewLink = [](bool none) { _putenv_s("HBP_TEST_NO_NEW_LINK", none ? "1" : ""); };
        closes("");
        noNewLink(false);
        const std::string plainly = "Couldn't save the settings. The SD card stopped answering. Open the app again.";
        auto faster = [](App& app) { return optionValue(app, "Run the processor faster"); };
        auto flip = [](Person& person, App& app) {
            goToOption(person, app, "Run the processor faster");
            person.press(ButtonRight);
            person.settle();
            person.waitUntilIdle();
            // Back to the list, unless something's being said, which B would put away.
            if (app.snapshot().dialog.empty()) {
                goToTab(person, app, 0);
                person.settle();
            }
        };
        // What the settings are the next time the app opens, with a link that works.
        auto savedFaster = [&] {
            closes("");
            noNewLink(false);
            auto console = std::make_unique<SimConsole>(consoleHere, keyset);
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            return faster(app);
        };
        auto dialogOf = [](App& app) { return app.snapshot().dialog + ": " + app.snapshot().dialogText; };
        std::string log;
        // One run of the app, with the card's link closing as set once it's up, or from the start with a ! first, and the log it left on the
        // card, which a new link lets it go on writing.
        auto run = [&](const char* closing, bool none, const std::function<void(App&, Person&, HostPlatform&)>& work) {
            bool fromStart = closing[0] == '!';
            if (fromStart) {
                closes(closing + 1);
                noNewLink(none);
            }
            {
                auto console = std::make_unique<SimConsole>(consoleHere, keyset);
                HostPlatform platform(root, keys, console.get());
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                person.settle();
                if (!fromStart) {
                    closes(closing);
                    noNewLink(none);
                }
                work(app, person, platform);
            }
            closes("");
            noNewLink(false);
            log = sys::exists(root + "/data/log.txt") ? readText(root + "/data/log.txt") : std::string();
        };

        // While the settings are being saved: they're saved over a new link, and nothing is said on the screen.
        std::string was = savedFaster(), now;
        run("settings.txt|1", false, [&](App& app, Person& person, HostPlatform& platform) {
            flip(person, app);
            now = faster(app);
            report("the card's link closing while the settings are saved isn't said on the screen", app.snapshot().dialog.empty(), dialogOf(app));
        });
        report("they're saved over a new link", now != was && savedFaster() == now, was + " -> " + now);
        report("and the log says when and what over", log.find("The SD card stopped answering (2001-0123), when asked to") != std::string::npos &&
               log.find("A new link to it worked") != std::string::npos, log.substr(log.size() > 2000 ? log.size() - 2000 : 0));

        // Done, and the answer lost: asked again over the new link, the file's there already (2002-0002), and the next try saves it whole.
        was = now;
        run("settings.txt|1|done", false, [&](App& app, Person& person, HostPlatform& platform) {
            flip(person, app);
            now = faster(app);
            report("a save done just as the link closes isn't said on the screen either", app.snapshot().dialog.empty(), dialogOf(app));
        });
        report("and it's saved whole", now != was && savedFaster() == now && readText(root + "/data/settings.txt").find("\nend\n") != std::string::npos, was + " -> " + now);

        // No new link either: said in plain words, and nothing's written.
        was = now;
        run("settings.txt|1", true, [&](App& app, Person& person, HostPlatform& platform) {
            flip(person, app);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 10);
            report("with no new link, not being able to save is said in plain words", app.snapshot().dialog == "That couldn't be saved" && app.snapshot().dialogText.find(plainly) != std::string::npos, dialogOf(app));
            person.shot("real_card_stopped");
        });
        report("and the settings saved before stay as they were", savedFaster() == was, savedFaster());

        // Closing a second time: no third link, and it's said.
        run("settings.txt|1", false, [&](App& app, Person& person, HostPlatform& platform) {
            flip(person, app);
            report("closing once is worked round", app.snapshot().dialog.empty(), dialogOf(app));
            closes("settings.txt|2");
            flip(person, app);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 10);
            report("closing again is said in plain words", app.snapshot().dialog == "That couldn't be saved" && app.snapshot().dialogText.find(plainly) != std::string::npos, dialogOf(app));
            person.press(ButtonA);
            person.settle();
            goToTab(person, app, 0);
            person.settle();
            // Report a problem sends what the app said from memory, as the card's no help now (a stand-in for the service, here).
            const char* site = getenv("HBP_TEST_REPORT_SITE");
            std::string siteWas = site ? site : "none";
            _putenv_s("HBP_TEST_REPORT_SITE", "https://reports.test");
            platform.online = true;
            platform.typed = "It can't save anything";
            platform.posted.clear();
            chooseInMenu(person, app, "Report a problem");
            person.waitFor([&] { return app.snapshot().dialog == "Send this report?"; }, 30);
            if (app.snapshot().dialog == "Send this report?")
                person.press(ButtonA);
            person.waitFor([&] { return !platform.posted.empty(); }, 30);
            std::string sent = platform.posted.empty() ? "" : platform.posted.back().second;
            report("and a report made then has what happened, from memory", sent.find("The SD card's new link closed too (2001-0123)") != std::string::npos &&
                   sent.find("Nothing more is tried until the app opens again") != std::string::npos && sent.find("A new link to it worked") != std::string::npos &&
                   sent.find("Couldn't save the settings: ") != std::string::npos, sent.size() > 1500 ? sent.substr(sent.size() - 1500) : sent);
            person.waitFor([&] { return app.snapshot().dialog == "Report sent"; }, 30);
            if (!app.snapshot().dialog.empty())
                person.press(ButtonA);
            _putenv_s("HBP_TEST_REPORT_SITE", siteWas.c_str());
        });

        // As the app opens, while the settings are read: they're read over the new link, as they were.
        was = savedFaster();
        run("!settings.txt|1", false, [&](App& app, Person&, HostPlatform&) {
            report("the link closing while the settings are read at the start reads them over a new link", faster(app) == was && app.snapshot().screen != "Welcome",
                   faster(app) + " " + app.snapshot().screen);
        });
        // And with no new link: the app opens on its defaults, and the settings saved stay as they were, even after something's changed.
        std::string before = readText(root + "/data/settings.txt");
        run("!settings.txt|1", true, [&](App& app, Person& person, HostPlatform& platform) {
            report("with no new link either, the welcome doesn't come back", app.snapshot().screen != "Welcome", app.snapshot().screen);
            // The keys can't be read either, so it's the keys screen, with the card's error under it, as it was before there was a new link.
            person.shot("real_card_stopped_at_start");
        });
        report("and the settings saved before aren't saved over", readText(root + "/data/settings.txt") == before && savedFaster() == was, savedFaster());

        // In the middle of a job, partway through reading the game: the job opens the file again for what comes next, over the new link, and
        // goes through, or fails in plain words where it can't. Either way the next one goes through.
        std::string first, second;
        run("", false, [&](App& app, Person& person, HostPlatform& platform) {
            auto doTicked = [&] {
                goToTab(person, app, 1);
                person.waitUntilIdle();
                person.settle();
                person.press(ButtonX);
                person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
                person.press(ButtonA);
                person.waitUntilIdle();
                std::string outcome = app.snapshot().resultsTitle;
                for (auto& line : app.snapshot().results)
                    outcome += " | " + line;
                if (app.snapshot().screen == "Results")
                    person.press(ButtonA);
                person.settle();
                return outcome;
            };
            // Once the game's on the list, as going through the folder can still be under way when the app looks idle.
            goToTab(person, app, 1);
            person.waitFor([&] { return !app.snapshot().rows.empty(); }, 60);
            person.waitUntilIdle();
            closes("Stopped Test.nsp|3|open");
            first = doTicked();
            person.shot("real_card_stopped_job");
            second = doTicked();
        });
        report("the card's link closing partway through a job is said in the log", log.find("The SD card stopped answering (2001-0123), when asked to") != std::string::npos);
        report("and the job goes through over the new link, or says plainly why it didn't",
               first.rfind("Finished |", 0) == 0 || (first.rfind("Finished, with problems", 0) == 0 && first.find("The SD card stopped answering") != std::string::npos), first);
        report("and the next job goes through over the new link", second.rfind("Finished |", 0) == 0, second);
        closes("");
        noNewLink(false);
        sys::removeTree(games);
        sys::removeTree(saved);
        sys::removeTree(consoleHere);
        if (sys::isDirectory(keptAside))
            sys::renameFile(keptAside, games);
        wipeData(root);
    };

    // A game file installed from here is done, until its game goes from the console, whether it's uninstalled from here or from anywhere else:
    // then it's to do again, ticked, without the list being looked for again. It used to stay as installed until then.
    auto goneFromConsole = [&] {
        wipeData(root);
        std::string games = root + "/sd/games", consoleHere = root + "/console_gone", keptAside = root + "/games kept aside";
        // What's on the card for the other checks is put back afterwards, as they go on from it.
        sys::removeTree(keptAside);
        if (sys::isDirectory(games))
            sys::renameFile(games, keptAside);
        sys::removeTree(games);
        sys::removeTree(consoleHere);
        sys::makeDirectories(games);
        {
            Bytes bytes = readWhole(nsps.size() > 2 ? nsps[2] : nsps[0]);
            sys::File out(games + "/Gone Test.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\ncheckwritten=0\nhidecompressed=0\nwritelog=1\n"
                                               "frompcnetwork=0\nfrompccable=0\nnspfolder=" + games + "\n");
        auto fileRow = [&](App& app) {
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1 && row.mainFile.find("[LZ4]") != std::string::npos)
                    return row;
            }
            return App::FullRow{};
        };
        auto said = [](const App::FullRow& row) {
            return format("%s: %s, %s, ticked %d, to do %d, done %d", row.mainFile.c_str(), row.second.c_str(), row.status.c_str(), row.ticked ? 1 : 0, row.inToDo ? 1 : 0, row.inDone ? 1 : 0);
        };
        // X waits for whatever's going on to give way before it asks, so the question is waited for, and what was asked is said.
        auto doTheTicked = [&](Person& person, App& app) {
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            std::string asked = app.snapshot().dialog;
            person.press(ButtonA);
            person.waitUntilIdle();
            std::string outcome = app.snapshot().resultsTitle;
            for (auto& line : app.snapshot().results)
                outcome += " | " + line;
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            return asked + " -> " + outcome;
        };
        {
            auto console = std::make_unique<SimConsole>(consoleHere, keyset);
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            // A compressed NSP of it first, then installed from that.
            std::string made = doTheTicked(person, app);
            report("gone from the console: a compressed NSP of the game gets made", made.find("-> Finished") != std::string::npos, made);
            goToOption(person, app, "Game files and folders");
            person.press(ButtonRight);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            App::FullRow row = fileRow(app);
            report("it's ready to install", row.status == "Ready to install" && row.ticked, said(row));
            std::string installed = doTheTicked(person, app);
            row = fileRow(app);
            report("installed, it's done", row.inDone && !row.inToDo && console->listApplications().size() == 1, installed + "; " + said(row));

            goToTab(person, app, 0);
            person.waitUntilIdle();
            person.settle();
            chooseInMenu(person, app, "Uninstall this game");
            person.press(ButtonRight);
            person.press(ButtonA);
            person.waitUntilIdle();
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            row = fileRow(app);
            report("uninstalled from here, its file is to do again, and ticked", console->listApplications().empty() && row.inToDo && !row.inDone && row.ticked &&
                row.status == "Ready to install", said(row));

            std::string again = doTheTicked(person, app);
            report("installed again", console->listApplications().size() == 1, again + "; " + said(fileRow(app)));
        }
        // Then uninstalled while the app is closed, as from the HOME menu.
        {
            SimConsole console(consoleHere, keyset);
            for (u64 application : console.listApplications()) {
                InstalledGame game = console.describe(application);
                console.setRecords(application, {});
                std::set<std::string> gone;
                for (auto& meta : game.metas) {
                    console.removeMeta(meta.storage, meta.key);
                    for (auto& content : meta.contents) {
                        if (gone.insert(content.id.hex()).second && console.hasContent(meta.storage, content.id))
                            console.deleteContent(meta.storage, content.id);
                    }
                }
            }
        }
        {
            auto console = std::make_unique<SimConsole>(consoleHere, keyset);
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            App::FullRow row = fileRow(app);
            report("uninstalled elsewhere, its file is to do again as the app opens, without looking again", console->listApplications().empty() && row.inToDo &&
                !row.inDone && row.ticked && row.status == "Ready to install", said(row));
        }
        sys::removeTree(consoleHere);
        sys::removeTree(games);
        if (sys::isDirectory(keptAside))
            sys::renameFile(keptAside, games);
    };

    // Saving never goes over a file that's there. A game's NSP saved where a file has the name it gets, as an original game named the way this
    // names what it makes can, comes out as "… (2).nsp". A last rename the card turns down is asked again, and if it's turned down every time,
    // the job fails with nothing that was there gone. And a game folder the card won't let all of be read isn't built without what it couldn't
    // read: it used to be, with a refused romfs folder left out altogether.
    auto savedUnderAFreeName = [&] {
        wipeData(root);
        std::string games = root + "/sd/games", saved = root + "/sd/saved names", consoleHere = root + "/console_names", keptAside = root + "/games kept aside";
        sys::removeTree(keptAside);
        if (sys::isDirectory(games))
            sys::renameFile(games, keptAside);
        sys::removeTree(games);
        sys::removeTree(saved);
        sys::removeTree(consoleHere);
        sys::makeDirectories(games);
        sys::makeDirectories(saved);
        std::string source = nsps.size() > 2 ? nsps[2] : nsps[0];
        auto putGame = [&] {
            Bytes bytes = readWhole(source);
            sys::File out(games + "/Name Test.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        };
        putGame();
        std::string expected;
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(source));
            set.group();
            expected = outputFileName(set.jobs.at(0), set, ConvertOptions(), 0);
        }
        std::string stem = expected.substr(0, expected.size() - 4), second = saved + "/" + stem + " (2).nsp";
        writeText(saved + "/" + expected, "somebody else's file");
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\ncheckwritten=0\nhidecompressed=0\nwritelog=1\n"
                                               "frompcnetwork=0\nfrompccable=0\nfilesfolder=" + games + "\nnspfolder=" + saved + "\n");
        auto inSaved = [&]() -> std::string {
            std::vector<std::string> names;
            for (auto& entry : sys::list(saved))
                names.push_back(entry.name);
            std::sort(names.begin(), names.end());
            std::string all;
            for (auto& name : names)
                all += (all.empty() ? "" : ", ") + name;
            return all;
        };
        auto isNsp = [](const std::string& path) {
            try {
                return !FileArchive(path).entries().empty();
            } catch (const ToolError&) {
                return false;
            }
        };
        // Opens the app on the list of game files, does what's ticked, and says what came of it.
        auto saveTicked = [&](const std::string& shot) {
            auto console = std::make_unique<SimConsole>(consoleHere, keyset);
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            person.shot(shot);
            std::string outcome = app.snapshot().resultsTitle;
            for (auto& line : app.snapshot().results)
                outcome += " | " + line;
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            return outcome;
        };

        std::string made = saveTicked("names_saved_beside");
        // A job that went through is "Finished"; one that didn't, "Finished, with problems".
        auto wentThrough = [](const std::string& outcome) { return outcome.rfind("Finished |", 0) == 0; };
        report("saved where a file has the name it gets, it's saved as '… (2).nsp'", wentThrough(made) && isNsp(second), made + "; " + inSaved());
        report("and the file that was there is as it was", readText(saved + "/" + expected) == "somebody else's file", inSaved());

        // The last rename turned down twice: asked again, a moment later, it goes through.
        sys::removeFile(second);
        _putenv_s("HBP_TEST_REFUSE_RENAME", second.c_str());
        _putenv_s("HBP_TEST_REFUSE_RENAME_TIMES", "2");
        made = saveTicked("names_rename_refused_twice");
        report("a last rename the card turns down twice is asked again, and goes through", wentThrough(made) && isNsp(second), made + "; " + inSaved());

        // Turned down every time: the job fails, and nothing that was there goes, nor is anything left half done.
        sys::removeFile(second);
        _putenv_s("HBP_TEST_REFUSE_RENAME", (saved + "/" + stem + " (2).nsp").c_str());
        _putenv_s("HBP_TEST_REFUSE_RENAME_TIMES", "99");
        made = saveTicked("names_rename_refused");
        _putenv_s("HBP_TEST_REFUSE_RENAME", "");
        report("a last rename turned down every time fails the job, with what was there as it was and nothing half done left",
               made.rfind("Finished, with problems", 0) == 0 && readText(saved + "/" + expected) == "somebody else's file" && inSaved() == expected, made + "; " + inSaved());

        // A game folder: built beside a file of the name it gets, and not at all while the card turns down part of it. Nothing of the game
        // is where NSPs go, so it's to do.
        sys::removeFile(second);
        sys::removeTree(games);
        sys::makeDirectories(games);
        std::string folder;
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(source));
            set.group();
            folder = extractTitle(set.jobs.at(0), set, games).path;
        }
        sys::makeDirectories(folder + "/romfs/extra");
        writeText(folder + "/romfs/extra/kept.txt", "a file in a folder of its own");
        _putenv_s("HBP_TEST_REFUSE", (folder + "/romfs").c_str());
        made = saveTicked("names_romfs_refused");
        _putenv_s("HBP_TEST_REFUSE", "");
        // Found out when it's opened for the list, or when it's built: either way, nothing's made of part of it.
        report("a game folder whose romfs the card won't answer about isn't built without it", !wentThrough(made) && inSaved() == expected, made + "; " + inSaved());
        _putenv_s("HBP_TEST_REFUSE", (folder + "/romfs/extra").c_str());
        made = saveTicked("names_romfs_part_refused");
        _putenv_s("HBP_TEST_REFUSE", "");
        report("nor one with a folder in it the card won't list", !wentThrough(made) && inSaved() == expected, made + "; " + inSaved());
        made = saveTicked("names_folder_saved");
        bool built = isNsp(second);
        bool hasExtra = false;
        if (built) {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(second));
            set.group();
            std::string out = root + "/names_check_extract";
            sys::removeTree(out);
            hasExtra = readText(extractTitle(set.jobs.at(0), set, out).path + "/romfs/extra/kept.txt") == "a file in a folder of its own";
            sys::removeTree(out);
        }
        report("and with the card letting it, it's built beside the file of its name, as '… (2).nsp', with all of it in it, as what was turned down isn't remembered",
               wentThrough(made) && built && hasExtra &&
               readText(saved + "/" + expected) == "somebody else's file", made + "; " + inSaved());

        // An extraction that didn't finish leaves its note in the folder, which then isn't a game, however much of one it looks like.
        sys::removeTree(saved);
        sys::makeDirectories(saved);
        writeText(folder + "/" + ExtractedGame::NotFinished, ExtractedGame::NotFinishedText);
        {
            auto console = std::make_unique<SimConsole>(consoleHere, keyset);
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            int listed = 0;
            for (auto& row : app.snapshot().all)
                listed += row.tab == 1 && !row.extracted.empty() ? 1 : 0;
            report("a folder an extraction didn't finish in, with its note, isn't listed as a game", listed == 0 && !ExtractedGame::isOne(folder), format("%d listed", listed));
        }

        sys::removeTree(consoleHere);
        sys::removeTree(games);
        sys::removeTree(saved);
        if (sys::isDirectory(keptAside))
            sys::renameFile(keptAside, games);
    };

    // A game's file name has the parts ticked under File names, the same as on the PC (session_check's CheckFileNames). Saved with three DLC
    // in its file, its name says so. The settings say what a name is like under each tick, and it changes as it's ticked.
    auto namedByTicks = [&] {
        auto named = [](const NameParts& parts, int dlc = 3, bool compressed = true) {
            return fileNameForGame("Horizon Chase Turbo", 0x01009EA00B714000ULL, 1572864, dlc, compressed, parts);
        };
        auto without = [](bool NameParts::*part) {
            NameParts parts;
            parts.*part = false;
            return parts;
        };
        struct Case {
            const char* said;
            std::string got;
            const char* wanted;
        };
        for (const Case& each : {Case{"with every part", named(NameParts()), "Horizon Chase Turbo [01009EA00B714000][v1572864][3DLC][LZ4].nsp"},
                                 Case{"without the title ID", named(without(&NameParts::titleId)), "Horizon Chase Turbo [v1572864][3DLC][LZ4].nsp"},
                                 Case{"without the version", named(without(&NameParts::version)), "Horizon Chase Turbo [01009EA00B714000][3DLC][LZ4].nsp"},
                                 Case{"without how many DLC", named(without(&NameParts::dlcCount)), "Horizon Chase Turbo [01009EA00B714000][v1572864][LZ4].nsp"},
                                 Case{"without [LZ4]", named(without(&NameParts::lz4)), "Horizon Chase Turbo [01009EA00B714000][v1572864][3DLC].nsp"},
                                 Case{"with none of them", named(NameParts{false, false, false, false}), "Horizon Chase Turbo.nsp"},
                                 Case{"with no DLC", named(NameParts(), 0), "Horizon Chase Turbo [01009EA00B714000][v1572864][LZ4].nsp"},
                                 Case{"not compressed", named(NameParts(), 3, false), "Horizon Chase Turbo [01009EA00B714000][v1572864][3DLC].nsp"},
                                 Case{"with only how many DLC, and no DLC", named(NameParts{false, false, true, false}, 0), "Horizon Chase Turbo.nsp"},
                                 // Windows takes a name like Con.nsp for a device, and ".nsp" is no name at all, so those get the title ID.
                                 Case{"for a game called Con, with none of them", fileNameForGame("Con", 0x01009EA00B714000ULL, 0, 3, true, NameParts{false, false, false, false}),
                                      "Con [01009EA00B714000].nsp"},
                                 Case{"for a game called lpt9, with only parts that don't apply", fileNameForGame("lpt9", 0x01009EA00B714000ULL, 0, 0, false, NameParts{false, false, true, true}),
                                      "lpt9 [01009EA00B714000].nsp"},
                                 Case{"for a game called Console, with none of them", fileNameForGame("Console", 0x01009EA00B714000ULL, 0, 3, true, NameParts{false, false, false, false}),
                                      "Console.nsp"},
                                 Case{"for a game whose name is nothing once cleaned, with none of them",
                                      fileNameForGame(" ... ", 0x01009EA00B714000ULL, 0, 3, true, NameParts{false, false, false, false}), "[01009EA00B714000].nsp"}})
            report(std::string("a file name ") + each.said + ": " + each.wanted, each.got == each.wanted, each.got);

        // The version as the game shows it, Readable, in place of its number, cleaned the same as on the PC (session_check's CheckFileNames
        // has the same cases), and the number when nothing's left of it.
        NameParts readable{true, true, true, true, true};
        auto shown = [&](const char* version, const NameParts& parts) { return fileNameForGame("DAVE THE DIVER", 0x010097F018538000ULL, 3080192, 6, true, parts, version); };
        for (const Case& each : {Case{"with the version as the game shows it", shown("1.0.6.1267", readable), "DAVE THE DIVER [010097F018538000][v1.0.6.1267][6DLC][LZ4].nsp"},
                                 Case{"as the number, with the version as a number", shown("1.0.6.1267", NameParts()), "DAVE THE DIVER [010097F018538000][v3080192][6DLC][LZ4].nsp"},
                                 Case{"with no version, Readable and the version off", shown("1.0.6.1267", NameParts{true, false, true, true, true}),
                                      "DAVE THE DIVER [010097F018538000][6DLC][LZ4].nsp"},
                                 Case{"Readable, with no version shown", shown("", readable), "DAVE THE DIVER [010097F018538000][v3080192][6DLC][LZ4].nsp"},
                                 Case{"Readable, with only dots and spaces shown", shown(" .. ", readable), "DAVE THE DIVER [010097F018538000][v3080192][6DLC][LZ4].nsp"},
                                 Case{"Readable, with a v of its own and dots and spaces at its ends", shown(" v1.2. ", readable), "DAVE THE DIVER [010097F018538000][v1.2][6DLC][LZ4].nsp"},
                                 Case{"Readable, with what a file name can't hold", shown("1/2:3?*", readable), "DAVE THE DIVER [010097F018538000][v123][6DLC][LZ4].nsp"},
                                 Case{"Readable, with brackets and a note", shown("[1.0] (A)", readable), "DAVE THE DIVER [010097F018538000][v1.0 (A)][6DLC][LZ4].nsp"},
                                 Case{"Readable, with a word first", shown("Ver 2", readable), "DAVE THE DIVER [010097F018538000][vVer 2][6DLC][LZ4].nsp"},
                                 Case{"Readable, with a letter that isn't plain", shown("\xC3\xA9" "1.0", readable), "DAVE THE DIVER [010097F018538000][v1.0][6DLC][LZ4].nsp"}})
            report(std::string("a file name ") + each.said + ": " + each.wanted, each.got == each.wanted, each.got);

        const char* inputs = getenv("HBP_TEST_DLC_INPUTS");
        if (!inputs || !*inputs || !sys::exists(std::string(inputs) + "/dlc_small2.nsp")) {
            printf("  skipped: a game saved with its DLC needs HBP_TEST_DLC_INPUTS, from make_patch_test.py's dlcs\n");
            return;
        }
        std::string from = inputs, games = root + "/sd/named games", saved = games + "/saved", consoleHere = root + "/console_named";
        auto savedNames = [&] {
            std::string all;
            for (auto& entry : sys::list(saved))
                all += (all.empty() ? "" : ", ") + entry.name;
            return all;
        };
        // A game, its update and three DLC, from the SD card, saved as NSPs.
        auto fresh = [&] {
            sys::removeTree(games);
            sys::removeTree(consoleHere);
            sys::makeDirectories(games);
            for (const char* name : {"base.nsp", "update.nsp", "dlc.nsp", "dlc_small.nsp", "dlc_small2.nsp"}) {
                Bytes bytes = readWhole(from + "/" + name);
                sys::File out(games + "/" + name, sys::File::Mode::Create);
                out.write(0, bytes.data(), bytes.size());
            }
            wipeData(root);
            writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\nhidecompressed=0\nmoresettings=1\n"
                                                   "writelog=1\nfrompcnetwork=0\nfrompccable=0\nfilesfolder=" + games + "\nnspfolder=" + saved + "\n");
        };
        // Does what's ticked on the list of game files, every game ticked, and says what came of it.
        auto doTicked = [&](App& app, Person& person, const std::string& shot) {
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            person.shot(shot);
            std::string outcome = app.snapshot().resultsTitle;
            for (auto& line : app.snapshot().results)
                outcome += " | " + line;
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            return outcome;
        };

        fresh();
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            std::string outcome = doTicked(app, person, "names_three_dlc");
            report("a game saved with three DLC in its file is named '… [3DLC][LZ4].nsp'", savedNames() == "LZ Test [0100ABCD12340000][v65536][3DLC][LZ4].nsp",
                   outcome + "; " + savedNames());
        }

        // Title ID ticked off in the settings: what a name is like says so straight away, it's kept, and the next file is named that way.
        fresh();
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            openSettings(person, app);
            person.settle();
            if (optionValue(app, "Title ID") == "(no such option)") {
                report("More settings has File names, with Title ID", false, "no such option");
                return;
            }
            goToOption(person, app, "Title ID");
            person.settle();
            person.shot("names_setting");
            std::string before = app.snapshot().optionHelp;
            bool whole = app.snapshot().cut.empty();
            person.press(ButtonA);
            person.settle();
            std::string after = app.snapshot().optionHelp;
            report("Title ID says what a name is like, and nothing on the screen is cut off",
                   before == "Whether new and renamed files' names have it.\nLike: DAVE THE DIVER [010097F018538000][v3080192][6DLC][LZ4].nsp" && whole, before);
            report("ticked off, it's off, and what a name is like changes with it", optionValue(app, "Title ID") == "Off" &&
                   after == "Whether new and renamed files' names have it.\nLike: DAVE THE DIVER [v3080192][6DLC][LZ4].nsp", optionValue(app, "Title ID") + "; " + after);
            report("which is kept", readText(root + "/data/settings.txt").find("nameid=0") != std::string::npos);
            std::string outcome = doTicked(app, person, "names_without_id");
            report("and the next file is named without it", savedNames() == "LZ Test [v65536][3DLC][LZ4].nsp", outcome + "; " + savedNames());
        }

        // Version goes through Readable, Number and Off, as on the PC, starting on Number, and Readable names the next file with the version
        // the game shows. It's kept, and the app opened again still has it.
        fresh();
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            openSettings(person, app);
            person.settle();
            goToOption(person, app, "Version");
            person.settle();
            std::string first = optionValue(app, "Version");
            std::string help = app.snapshot().optionHelp;
            person.press(ButtonA);
            person.settle();
            std::string next = optionValue(app, "Version");
            person.press(ButtonA);
            person.settle();
            std::string last = optionValue(app, "Version");
            person.shot("names_version_readable");
            report("Version starts on Number, then goes to Off and to Readable", first == "Number" && next == "Off" && last == "Readable", first + ", " + next + ", " + last);
            report("its help says what Readable and Number are, with what a name is like",
                   help == "Readable is the version the game shows. Number is the one the console counts, for tools that read it from names.\nLike: DAVE THE DIVER "
                           "[010097F018538000][v3080192][6DLC][LZ4].nsp" &&
                       app.snapshot().optionHelp.find("Like: DAVE THE DIVER [010097F018538000][v1.0.6.1267][6DLC][LZ4].nsp") != std::string::npos,
                   help + " | " + app.snapshot().optionHelp);
            std::string settings = readText(root + "/data/settings.txt");
            report("Readable is kept", settings.find("nameversion=1") != std::string::npos && settings.find("namereadable=1") != std::string::npos);
            std::string outcome = doTicked(app, person, "names_readable");
            report("and the next file is named with the version the game shows", savedNames() == "LZ Test [0100ABCD12340000][v1.0.0][3DLC][LZ4].nsp", outcome + "; " + savedNames());
        }
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            openSettings(person, app);
            person.settle();
            report("opened again, Version is still Readable", optionValue(app, "Version") == "Readable", optionValue(app, "Version"));
        }
        // A settings file from before Readable, with the version turned off, still has it off.
        fresh();
        writeText(root + "/data/settings.txt", readText(root + "/data/settings.txt") + "nameversion=0\n");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            openSettings(person, app);
            person.settle();
            report("a settings file from before, with the version off, says Off", optionValue(app, "Version") == "Off", optionValue(app, "Version"));
        }
        sys::removeTree(games);
        sys::removeTree(consoleHere);
    };

    // Rename the file and Rename ticked, in the + menu: this app's copies get the names File names gives them, in their own folders, asked
    // first. A name another file has gets " (2)", and that file is left as it is. One the card turns down keeps its old name, saying the card
    // was busy. An original isn't offered, nor a copy that has its name. The same as the PC (session_check's CheckRename).
    auto renamedFiles = [&] {
        const char* inputs = getenv("HBP_TEST_DLC_INPUTS");
        if (!inputs || !*inputs || !sys::exists(std::string(inputs) + "/base.nsp") || nsps.empty()) {
            printf("  skipped: renaming copies needs HBP_TEST_DLC_INPUTS, from make_patch_test.py's dlcs\n");
            return;
        }
        std::string from = inputs, games = root + "/sd/renamed games", consoleHere = root + "/console_renamed";
        auto fresh = [&] {
            sys::removeTree(games);
            sys::removeTree(consoleHere);
            sys::makeDirectories(games);
            wipeData(root);
            writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\nhidecompressed=0\n"
                                                   "writelog=1\nfrompcnetwork=0\nfrompccable=0\nfilesfolder=" + games + "\nnspfolder=" + games + "\n");
        };
        // This app's copy of a game, under a name of someone's choosing. What File names calls it comes back.
        auto copyAs = [&](const std::string& source, const std::string& name) {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(source));
            set.group();
            ConvertOptions options;
            std::string named = outputFileName(set.jobs.at(0), set, options, 0);
            NspOutput nsp(games + "/" + name, (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
            return named;
        };
        auto names = [&] {
            std::vector<std::string> all;
            for (auto& entry : sys::list(games))
                all.push_back(entry.name);
            std::sort(all.begin(), all.end());
            std::string said;
            for (auto& name : all)
                said += (said.empty() ? "" : ", ") + name;
            return said;
        };
        auto listed = [](App& app) {
            std::string all;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1)
                    all += row.name + " | " + row.second + " | " + app::fileNameOf(row.mainFile) + (row.ticked ? " | ticked" : "") + "; ";
            }
            return all;
        };
        // The app open on Game files, with the pointer on the first game.
        auto withApp = [&](const std::function<void(App&, Person&)>& use, int battery = 80) {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            platform.battery = battery;
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            use(app, person);
        };
        // Renames what the + menu's item does, answering Rename, and says what came of it.
        auto renameWith = [&](App& app, Person& person, const std::string& item, App::Snapshot& asked) {
            if (!chooseInMenu(person, app, item))
                return std::string("not offered");
            person.settle();
            person.shot(item == "Rename ticked" ? "rename_ticked_question" : "rename_question");
            asked = app.snapshot();
            person.press(ButtonRight);
            person.press(ButtonA);
            person.waitUntilIdle();
            std::string outcome = app.snapshot().resultsTitle;
            for (auto& line : app.snapshot().results)
                outcome += " | " + line;
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.waitUntilIdle();
            person.settle();
            return outcome;
        };
        App::Snapshot asked;
        // The menu row with a rename in it, if there's one, leaving the menu closed.
        auto renameOffered = [](App& app, Person& person) {
            std::string offered;
            for (const char* item : {"Rename the file", "Rename ticked"}) {
                if (goToMenuRow(person, app, item)) {
                    offered += app.snapshot().menu.at((size_t)app.snapshot().menuFocus) + "; ";
                    person.press(ButtonB);
                }
            }
            return offered;
        };

        // An original isn't this app's to rename.
        fresh();
        {
            Bytes bytes = readWhole(from + "/base.nsp");
            sys::File out(games + "/Original by hand.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        withApp([&](App& app, Person& person) {
            std::string offered = renameOffered(app, person);
            report("an original isn't offered for renaming", offered.empty() && listed(app).find("Original by hand.nsp") != std::string::npos, offered + listed(app));
        });

        // On a battery under 15%, renaming still goes ahead: it only changes a name, where a job that writes a lot stops before the next game.
        fresh();
        std::string lowExpected = copyAs(from + "/base.nsp", "Copy renamed on a low battery.nsp");
        withApp([&](App& app, Person& person) {
            std::string outcome = renameWith(app, person, "Rename the file", asked);
            report("on a 9% battery, renaming still goes ahead", outcome.rfind("Finished |", 0) == 0 && names() == lowExpected, outcome + "; " + names());
        }, 9);

        // A copy named by hand.
        fresh();
        std::string expected = copyAs(from + "/base.nsp", "Copy named by hand.nsp");
        std::string before;
        withApp([&](App& app, Person& person) {
            std::string outcome = renameWith(app, person, "Rename the file", asked);
            report("Rename the file asks first, showing the new name, with nothing cut short", asked.dialog == "Rename this file?" &&
                   asked.dialogText.find("Copy named by hand.nsp") != std::string::npos && asked.dialogText.find(expected) != std::string::npos && asked.cut.empty(),
                   asked.dialog + ": " + asked.dialogText + (asked.cut.empty() ? "" : "; cut short: " + asked.cut[0]));
            report("it renames a copy to the name the setting gives", outcome.rfind("Finished |", 0) == 0 && names() == expected, outcome + "; " + names());
            before = listed(app);
            report("the list has it under that name", before.find(expected) != std::string::npos && before.find("Copy named by hand") == std::string::npos, before);
            std::string again = renameOffered(app, person);
            report("and then it isn't offered again", again.empty(), again);
        });
        withApp([&](App& app, Person&) { report("after a fresh start the list is the same", listed(app) == before, before + " / " + listed(app)); });

        // Two games' copies, ticked: it says how many first, and renames each.
        fresh();
        expected = copyAs(from + "/base.nsp", "Copy named by hand.nsp");
        std::string other = copyAs(nsps[0], "Another copy.nsp");
        withApp([&](App& app, Person& person) {
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            std::string outcome = renameWith(app, person, "Rename ticked", asked);
            report("Rename ticked renames each ticked copy, saying how many first", asked.dialog == "Rename 2 files?" && names() == (expected < other ? expected + ", " + other : other + ", " + expected),
                   asked.dialog + ": " + asked.dialogText + "; " + outcome + "; " + names());
        });

        // The name it gets is another file's.
        fresh();
        expected = copyAs(from + "/base.nsp", "Copy named by hand.nsp");
        writeText(games + "/" + expected, "somebody else's file");
        std::string second = expected.substr(0, expected.size() - 4) + " (2).nsp";
        withApp([&](App& app, Person& person) {
            std::string outcome = renameWith(app, person, "Rename the file", asked);
            report("a name another file has gets (2), and that file is untouched", names() == (expected < second ? expected + ", " + second : second + ", " + expected) &&
                   readText(games + "/" + expected) == "somebody else's file", outcome + "; " + names());
        });

        // A copy saved as "(2)" beside a file with its name in other letters, as the card goes by names whatever their letters: it has its name
        // already, so it isn't offered, and both files stay as they are.
        fresh();
        expected = copyAs(from + "/base.nsp", "Copy named by hand.nsp");
        std::string kept = expected.substr(0, expected.size() - 4) + " (2).nsp", lower = expected;
        for (char& c : lower)
            c = (char)tolower((unsigned char)c);
        sys::renameFile(games + "/Copy named by hand.nsp", games + "/" + kept);
        writeText(games + "/" + lower, "somebody else's file");
        withApp([&](App& app, Person& person) {
            std::string offered = renameOffered(app, person);
            report("a copy saved as (2) beside a file with its name in other letters isn't offered, and both stay as they are",
                   offered.empty() && names() == (kept < lower ? kept + ", " + lower : lower + ", " + kept) && readText(games + "/" + lower) == "somebody else's file",
                   offered + names());
        });

        // A copy made at another level is analyzed, and what that found goes with it to its new name: it isn't analyzed again.
        fresh();
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(from + "/base.nsp"));
            set.group();
            ConvertOptions options;
            options.level = 3;
            expected = outputFileName(set.jobs.at(0), set, options, 0);
            NspOutput nsp(games + "/Copy named by hand.nsp", (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
        }
        bool hadAnswer = false;
        std::string outcome;
        withApp([&](App& app, Person& person) {
            for (auto& row : app.snapshot().all)
                hadAnswer = hadAnswer || (row.tab == 1 && row.hasEstimate);
            outcome = renameWith(app, person, "Rename the file", asked);
        });
        std::string logged = readText(root + "/data/log.txt");
        int analyses = 0;
        for (size_t at = logged.find("Analyzing LZ Test"); at != std::string::npos; at = logged.find("Analyzing LZ Test", at + 1))
            analyses++;
        report("an analyzed copy's answer goes with it to its new name, so it isn't analyzed again",
               hadAnswer && names() == expected && analyses == 1, format("%s; %s; analyzed %d times", outcome.c_str(), names().c_str(), analyses));

        // A copy in a file of another kind, here an NSZ, keeps its name, as the names File names gives are NSPs'.
        fresh();
        copyAs(from + "/base.nsp", "Copy named by hand.nsz");
        withApp([&](App& app, Person& person) {
            std::string offered = renameOffered(app, person);
            report("a copy in an NSZ isn't offered for renaming", offered.empty() && listed(app).find("Copy named by hand.nsz") != std::string::npos, offered + listed(app));
        });

        // The system saying the card's file system is damaged stops Rename ticked at the first file, saying what to do, and the other file
        // isn't gone on to.
        fresh();
        copyAs(from + "/base.nsp", "Copy named by hand.nsp");
        copyAs(nsps[0], "Another copy.nsp");
        _putenv_s("HBP_TEST_PROBLEM", "damaged rename");
        withApp([&](App& app, Person& person) {
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            std::string outcome = renameWith(app, person, "Rename ticked", asked);
            int lines = 0;
            for (size_t at = outcome.find(" | "); at != std::string::npos; at = outcome.find(" | ", at + 1))
                lines++;
            report("a damaged file system stops Rename ticked at the first file, saying what to do",
                   outcome.rfind("Stopped: a damaged file system |", 0) == 0 && lines == 1 && outcome.find("H2testw") != std::string::npos &&
                   names() == "Another copy.nsp, Copy named by hand.nsp", outcome + "; " + names());
        });
        _putenv_s("HBP_TEST_PROBLEM", "");

        // The card turns the rename down, or won't say whether the new name is free.
        for (const char* refused : {"HBP_TEST_REFUSE_RENAME", "HBP_TEST_REFUSE"}) {
            fresh();
            expected = copyAs(from + "/base.nsp", "Copy named by hand.nsp");
            bool renaming = std::string(refused) == "HBP_TEST_REFUSE_RENAME";
            _putenv_s(refused, ((renaming ? "" : "!") + games + "/" + expected).c_str());
            _putenv_s("HBP_TEST_REFUSE_RENAME_TIMES", "99");
            withApp([&](App& app, Person& person) {
                std::string outcome = renameWith(app, person, "Rename the file", asked);
                report(renaming ? "a refused rename says so, and the file keeps its name" : "nor when the card won't say whether the new name is free",
                       outcome.find("The SD card was busy. Try again.") != std::string::npos && names() == "Copy named by hand.nsp", outcome + "; " + names());
            });
            _putenv_s(refused, "");
        }
        sys::removeTree(games);
        sys::removeTree(consoleHere);
    };

    // Saving NSPs, a game's DLC goes into its file with it, as on the PC, or with Game and DLC in one file off, each into a file of its own,
    // even one with nothing to compress. That file, opened again, is the game, compressed and done, with its DLC. DLC without their game go
    // together into one file, and a copy of the game without its DLC is made again with them.
    auto dlcInGameFile = [&] {
        const char* inputs = getenv("HBP_TEST_DLC_INPUTS");
        if (!inputs || !*inputs || !sys::exists(std::string(inputs) + "/dlc_small.nsp")) {
            printf("  skipped: Game and DLC in one file needs HBP_TEST_DLC_INPUTS, from make_patch_test.py's dlcs\n");
            return;
        }
        std::string from = inputs;
        std::string games = root + "/sd/dlc games", saved = games + "/saved", consoleHere = root + "/console_dlc", logHere = root + "/data/log.txt";
        auto copyTo = [&](const std::string& source, const std::string& to) {
            Bytes bytes = readWhole(source);
            sys::File out(to, sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        };
        // The titles in a file, by ID, lowest first.
        auto titlesIn = [&](const std::string& path) {
            std::vector<u64> ids;
            try {
                TitleSet set(keyset);
                set.add(std::make_shared<FileArchive>(path));
                set.group();
                for (auto& job : set.jobs)
                    ids.push_back(job.main->meta.titleId);
            } catch (const ToolError&) {
            }
            std::sort(ids.begin(), ids.end());
            return ids;
        };
        auto idsSaid = [](const std::vector<u64>& ids) {
            std::string said;
            for (u64 id : ids)
                said += (said.empty() ? "" : " ") + format("%016llX", (unsigned long long)id);
            return said;
        };
        // What's saved, each file with the titles in it.
        auto savedFiles = [&] {
            std::vector<std::string> names;
            for (auto& entry : sys::list(saved))
                names.push_back(entry.name);
            std::sort(names.begin(), names.end());
            return names;
        };
        auto savedSaid = [&] {
            std::string said;
            for (auto& name : savedFiles())
                said += (said.empty() ? "" : "; ") + name + ": " + idsSaid(titlesIn(saved + "/" + name));
            return said.empty() ? std::string("nothing saved") : said;
        };
        u64 game = titlesIn(from + "/base.nsp").at(0), dlc = titlesIn(from + "/dlc.nsp").at(0), smallDlc = titlesIn(from + "/dlc_small.nsp").at(0);
        // Settings, and with keepData, what the app found out and remembered before, as when it's opened again.
        auto settingsWith = [&](const std::string& more, bool keepData = false) {
            // The app's backup of its settings ends the way the app writes it, so it would be read before these: it goes either way.
            if (!keepData)
                wipeData(root);
            else
                sys::removeFile(root + "/config/settings.txt");
            writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\nminimumsaving=0\nhidecompressed=0\nmoresettings=1\nwritelog=1\n"
                                                   "frompcnetwork=0\nfrompccable=0\nfilesfolder=" + games + "\nnspfolder=" + saved + "\n" + more);
        };
        // Opens the app on a list, does what's ticked there, and says what came of it. Tick all ticks every game listed by hand, as done or
        // not. What the list showed by itself, and after the job, are kept.
        App::Snapshot listedFirst, listedAfter;
        auto doTicked = [&](SimConsole& console, int tab, const std::string& shot, bool backToList = false, bool shotFirst = false) {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, tab);
            person.waitUntilIdle();
            person.settle();
            listedFirst = app.snapshot();
            if (shotFirst)
                person.shot(shot + "_first");
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            person.shot(shot);
            listedAfter = app.snapshot();
            std::string outcome = app.snapshot().resultsTitle;
            for (auto& line : app.snapshot().results)
                outcome += " | " + line;
            // And the list, as it's drawn afterwards.
            if (backToList && app.snapshot().screen == "Results") {
                person.press(ButtonA);
                person.settle();
                person.shot(shot + "_list");
            }
            return outcome;
        };
        // The one game on the list of game files, as a snapshot has it: where it's listed, what its second line says, its details and whether
        // it counts as compressed.
        struct Listed {
            bool one = false, toDo = false, done = false, ticked = false, compressed = false;
            std::string mainFile, second, detail, said, state, note;
        };
        auto gameIn = [](const App::Snapshot& s) {
            Listed got;
            int count = 0;
            for (auto& row : s.all) {
                if (row.tab != 1)
                    continue;
                count++;
                got.toDo = row.inToDo;
                got.done = row.inDone;
                got.ticked = row.ticked;
                got.mainFile = row.mainFile;
                got.second = row.second;
                got.state = row.state;
                for (auto& shown : s.rows) {
                    if (shown.name == row.name) {
                        got.detail = shown.detail;
                        got.compressed = shown.compressed;
                        got.note = shown.note;
                    }
                }
                got.said += row.name + ": \"" + got.detail + "\", \"" + row.second + "\"" + (row.inDone ? " (Done)" : "") + (row.inToDo ? " (To do)" : "") +
                            (row.ticked ? " (ticked)" : "") + (got.compressed ? " (compressed)" : "") + " (" + row.state + "), " + app::fileNameOf(row.mainFile) + "; ";
            }
            got.one = count == 1;
            return got;
        };
        // What's saved, each file with the titles in it, lowest first.
        auto savedHeld = [&] {
            std::vector<std::vector<u64>> held;
            for (auto& name : savedFiles())
                held.push_back(titlesIn(saved + "/" + name));
            std::sort(held.begin(), held.end());
            return held;
        };
        // A copy of the game and its update as this tool makes one, holding these DLC too.
        auto copyOf = [&](const std::string& to, const std::vector<std::string>& dlcFiles) {
            TitleSet set(keyset);
            for (auto& name : std::vector<std::string>{"base.nsp", "update.nsp"})
                set.add(std::make_shared<FileArchive>(from + "/" + name));
            for (auto& name : dlcFiles)
                set.add(std::make_shared<FileArchive>(from + "/" + name));
            set.group();
            std::vector<const TitleJob*> titles;
            int contents = 0;
            for (auto& job : set.jobs) {
                titles.push_back(&job);
                contents += (int)job.contents.size();
            }
            std::sort(titles.begin(), titles.end(), [](const TitleJob* a, const TitleJob* b) { return a->isBaseGame() != b->isBaseGame() ? a->isBaseGame() : a->main->meta.titleId < b->main->meta.titleId; });
            NspOutput nsp(to, contents, 0, true, (int)titles.size());
            TitleConverter converter(ConvertOptions(), keyset);
            for (auto* title : titles)
                converter.run(*title, nsp);
        };
        auto wentThrough = [](const std::string& outcome) { return outcome.rfind("Finished |", 0) == 0; };
        auto fresh = [&] {
            sys::removeTree(games);
            sys::removeTree(consoleHere);
            sys::makeDirectories(games);
        };
        // Each NCA whose first section doesn't start at 0x4000, by its type and where it starts, or "" when all of them do. Eden reads all of a
        // block NSZ's first 0x4000 bytes of an NCA as its header.
        auto firstSectionsElsewhere = [&](const std::vector<SourcePtr>& ncas) {
            std::string elsewhere;
            for (auto& nca : ncas) {
                u8 h[NcaWriter::HeaderRegionSize];
                nca->read(0, h, sizeof(h));
                aesXts(keyset.headerKey(), h, sizeof(h), false);
                i64 first = -1;
                for (int i = 0; i < NcaFile::SectionCount; i++) {
                    i64 start = (i64)rd32(h + 0x240 + i * 0x10) * 0x200;
                    if (start > 0 && (first < 0 || start < first))
                        first = start;
                }
                if (first != 0x4000)
                    elsewhere += format("%stype %d at 0x%llX", elsewhere.empty() ? "" : ", ", h[0x205], (long long)first);
            }
            return ncas.empty() ? std::string("no NCAs") : elsewhere;
        };
        auto ncasInFile = [&](const std::string& path) {
            std::vector<SourcePtr> ncas;
            FileArchive archive(path);
            for (auto& entry : archive.entries()) {
                if (endsWithNoCase(entry.name, ".nca"))
                    ncas.push_back(archive.open(entry));
            }
            return ncas;
        };
        auto ncasOnConsole = [&](SimConsole& console) {
            std::vector<SourcePtr> ncas;
            for (u64 id : console.listApplications()) {
                for (auto& meta : console.describe(id).metas) {
                    for (auto& content : meta.contents) {
                        auto file = std::make_shared<sys::File>(console.contentPath(meta.storage, content.id), sys::File::Mode::Read);
                        ncas.push_back(std::make_shared<FileSource>(file, content.size));
                    }
                }
            }
            return ncas;
        };

        // From the SD card, with it on: one file holding the game and its DLC.
        fresh();
        copyTo(from + "/base.nsp", games + "/base.nsp");
        copyTo(from + "/update.nsp", games + "/update.nsp");
        copyTo(from + "/dlc_small.nsp", games + "/dlc_small.nsp");
        settingsWith("installgamefiles=0\n");
        std::string outcome;
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_saved");
        }
        auto files = savedFiles();
        report("saving a game, its update and a DLC with nothing to compress makes one file, holding the game and the DLC",
               wentThrough(outcome) && files.size() == 1 && titlesIn(saved + "/" + files[0]) == std::vector<u64>{game, smallDlc}, outcome + "; " + savedSaid());
        std::string made = files.size() == 1 ? saved + "/" + files[0] : "";

        // Opened again beside what it was made from, it's the game, compressed, under Done with its DLC, as it is without being read again.
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            std::vector<App::FullRow> rows;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1)
                    rows.push_back(row);
            }
            std::string listed;
            for (auto& row : rows)
                listed += row.name + ": " + row.second + (row.inDone ? " (Done)" : "") + (row.inToDo ? " (To do)" : "") + (row.ticked ? " (ticked)" : "") + "; ";
            bool one = rows.size() == 1;
            report("opened again, that file is one row, under Done, not ticked", one && rows[0].inDone && !rows[0].inToDo && !rows[0].ticked, listed);
            report("with its DLC, the one in that file", one && rows[0].mainFile == made && rows[0].dlcFiles == std::vector<std::string>{made},
                   one ? rows[0].mainFile + " / " + (rows[0].dlcFiles.empty() ? std::string("no DLC") : rows[0].dlcFiles[0]) : listed);
            Listed opened = gameIn(app.snapshot());
            report("which its row's details say: 1 DLC", opened.one && opened.detail.find("1 DLC") != std::string::npos && opened.detail.find("not in its file") == std::string::npos,
                   opened.said);
            report("and it's compressed as soon as it's opened, without being read", one && rows[0].alreadyCompressed && readText(logHere).find("Analyzing " + rows[0].name) == std::string::npos,
                   one && rows[0].alreadyCompressed ? "read" : "not compressed");
            person.shot("dlcfile_opened_again");
        }
        // Ticked and done again, it makes nothing new.
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_saved_again");
        }
        report("and the same files a second time make nothing new", savedFiles() == files, outcome + "; " + savedSaid());

        // With it off, each DLC gets a file of its own, even one with nothing to compress.
        sys::removeTree(saved);
        settingsWith("installgamefiles=0\ndlcingamefile=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_off");
        }
        files = savedFiles();
        std::vector<std::vector<u64>> held;
        for (auto& name : files)
            held.push_back(titlesIn(saved + "/" + name));
        std::sort(held.begin(), held.end());
        report("and with Game and DLC in one file off, two files, the game's and the DLC's",
               wentThrough(outcome) && held == std::vector<std::vector<u64>>{{game}, {smallDlc}}, outcome + "; " + savedSaid());

        // A merged file, with the game, its update and both DLC in it, comes out as one file holding all of them.
        fresh();
        copyTo(from + "/merged.nsp", games + "/merged.nsp");
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_merged");
        }
        files = savedFiles();
        report("a merged file of a game, its update and two DLC comes out as one file holding all three",
               wentThrough(outcome) && files.size() == 1 && titlesIn(saved + "/" + files[0]) == std::vector<u64>{game, dlc, smallDlc}, outcome + "; " + savedSaid());

        // A DLC this tool compressed before, given with its game: with the setting off it's a file of its own already and stays as it is, with
        // it on it goes into the game's file, and with compression off it's repacked like the rest, as on the PC.
        fresh();
        copyTo(from + "/base.nsp", games + "/base.nsp");
        copyTo(from + "/update.nsp", games + "/update.nsp");
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(from + "/dlc.nsp"));
            set.group();
            ConvertOptions options;
            NspOutput nsp(games + "/" + outputFileName(set.jobs.at(0), set, options, 0), (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
        }
        struct Case {
            const char* settings;
            const char* shot;
            const char* said;
            std::vector<std::vector<u64>> expected;
        };
        for (const Case& each : {Case{"dlcingamefile=0\n", "dlcfile_older_off", "with it off, a DLC this tool compressed before stays as it is, and only the game's file is made", {{game}}},
                                 Case{"", "dlcfile_older_on", "with it on, that DLC goes into the game's file", {{game, dlc}}},
                                 Case{"dlcingamefile=0\ncompress=0\n", "dlcfile_older_repacked", "and with it off and compression off, it's repacked in a file of its own", {{game}, {dlc}}}}) {
            sys::removeTree(saved);
            settingsWith(std::string("installgamefiles=0\n") + each.settings);
            {
                SimConsole console(consoleHere, keyset);
                outcome = doTicked(console, 1, each.shot);
            }
            std::vector<std::vector<u64>> got;
            for (auto& name : savedFiles())
                got.push_back(titlesIn(saved + "/" + name));
            std::sort(got.begin(), got.end());
            report(each.said, wentThrough(outcome) && got == each.expected, outcome + "; " + savedSaid());
        }

        // A damaged DLC stops the game's file being made, and says it's the DLC.
        fresh();
        copyTo(from + "/base.nsp", games + "/base.nsp");
        copyTo(from + "/update.nsp", games + "/update.nsp");
        {
            Bytes bytes = readWhole(from + "/dlc.nsp");
            bytes[bytes.size() - 30000] ^= 0xFF;
            sys::File out(games + "/dlc.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_damaged", true);
        }
        std::string named = format("Its DLC %016llX in 'dlc.nsp'", (unsigned long long)dlc);
        report("a damaged DLC is named as the DLC, not the game, and nothing is left saved", outcome.find(named) != std::string::npos && savedFiles().empty(),
               outcome + "; " + savedSaid());
        Listed damaged = gameIn(listedAfter);
        report("and its row says a DLC is damaged, in a few words", damaged.second == "A DLC is damaged: get it again, or turn off Game and DLC in one file.",
               damaged.said);
        // Opened again, with what it remembered, the game is still failed and unticked, saying why, so doing what's ticked does nothing: its
        // file isn't written and thrown away each time. What it shows, and what doing what's ticked came to.
        auto openedAgain = [&](const std::string& shot) {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            person.shot(shot);
            Listed got = gameIn(app.snapshot());
            person.press(ButtonX);
            person.settle();
            if (!app.snapshot().dialog.empty())
                person.press(ButtonA);
            person.waitUntilIdle();
            return std::make_pair(got, app.snapshot().resultsTitle);
        };
        std::string damagedSaid = "A DLC is damaged: get it again, or turn off Game and DLC in one file.";
        auto [failedAgain, didAgain] = openedAgain("dlcfile_damaged_again");
        report("opened again, it's still failed and unticked, saying why, and doing what's ticked writes nothing",
               failedAgain.one && failedAgain.state == "Failed" && !failedAgain.ticked && failedAgain.second == damagedSaid && didAgain.empty() && savedFiles().empty(),
               failedAgain.said + "done: " + didAgain + "; " + savedSaid());
        // With the setting off, the game's file can be made without its DLC, so it's tried again.
        settingsWith("installgamefiles=0\ndlcingamefile=0\n", true);
        Listed triedAgain = openedAgain("dlcfile_damaged_off").first;
        report("and with Game and DLC in one file off, it's to do again", triedAgain.one && triedAgain.state != "Failed" && triedAgain.ticked, triedAgain.said);

        // The same turned off in the app, with the game ticked by hand: it's to do again straight away, with the tick its damaged DLC took. Turned
        // on again, it's failed again, as that doesn't mend the DLC, so X writes nothing.
        sys::removeTree(saved);
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            if (gameIn(app.snapshot()).ticked)
                person.press(ButtonA);
            person.press(ButtonA);
            bool byHand = gameIn(app.snapshot()).ticked;
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            Listed failed = gameIn(app.snapshot());
            auto turn = [&] {
                goToOption(person, app, "Game and DLC in one file");
                person.press(ButtonA);
                person.waitUntilIdle();
                person.settle();
                return gameIn(app.snapshot());
            };
            Listed off = turn();
            person.shot("dlcfile_damaged_turned_off");
            report("turned off in the app, a game its damaged DLC stopped, ticked by hand, is to do again straight away, with its tick back",
                   byHand && failed.state == "Failed" && !failed.ticked && failed.second == damagedSaid && off.one && off.state != "Failed" && off.ticked,
                   failed.said + "then " + off.said);
            Listed on = turn();
            person.press(ButtonB);
            person.settle();
            person.press(ButtonX);
            person.settle();
            if (!app.snapshot().dialog.empty())
                person.press(ButtonA);
            person.waitUntilIdle();
            report("and turned on again, it's failed and unticked again, and doing what's ticked writes nothing",
                   on.one && on.state == "Failed" && !on.ticked && on.second == damagedSaid && savedFiles().empty(), on.said + savedSaid());
            Listed offAgain = turn();
            report("and turned off a second time, it's to do again, with its tick back again", offAgain.one && offAgain.state != "Failed" && offAgain.ticked,
                   offAgain.said);
        }

        // The same with the game off the list for now when the setting is turned off, as on a USB drive taken out: when it's back, it's to do,
        // with its tick back.
        sys::removeTree(saved);
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            if (gameIn(app.snapshot()).ticked)
                person.press(ButtonA);
            person.press(ButtonA);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            Listed failed = gameIn(app.snapshot());
            std::string aside = games + " aside";
            std::error_code gone, back;
            std::filesystem::rename(std::filesystem::u8path(games), std::filesystem::u8path(aside), gone);
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            bool away = !gameIn(app.snapshot()).one;
            goToOption(person, app, "Game and DLC in one file");
            person.press(ButtonA);
            person.waitUntilIdle();
            person.press(ButtonB);
            person.settle();
            std::filesystem::rename(std::filesystem::u8path(aside), std::filesystem::u8path(games), back);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return gameIn(app.snapshot()).one; }, 60);
            person.waitUntilIdle();
            person.settle();
            Listed returned = gameIn(app.snapshot());
            report("turned off while that game is off the list for now, it comes back to do, with its tick back",
                   failed.state == "Failed" && !failed.ticked && away && !gone && !back && returned.one && returned.state != "Failed" && returned.ticked,
                   failed.said + (gone ? gone.message() + "; " : "") + (back ? back.message() + "; " : "") + format("away %d; then ", away) + returned.said);
        }

        // Analyzed again after its DLC stopped it, the game shows no failure, so nothing is given back for that failure any more: off the list
        // for now when the setting is turned off, it comes back as it was, unticked.
        sys::removeTree(saved);
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            if (gameIn(app.snapshot()).ticked)
                person.press(ButtonA);
            person.press(ButtonA);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            Listed failed = gameIn(app.snapshot());
            chooseInMenu(person, app, "Analyze this game again");
            person.waitUntilIdle();
            person.settle();
            Listed analyzed = gameIn(app.snapshot());
            std::string aside = games + " aside";
            std::error_code gone, back;
            std::filesystem::rename(std::filesystem::u8path(games), std::filesystem::u8path(aside), gone);
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            bool away = !gameIn(app.snapshot()).one;
            goToOption(person, app, "Game and DLC in one file");
            person.press(ButtonA);
            person.waitUntilIdle();
            person.press(ButtonB);
            person.settle();
            std::filesystem::rename(std::filesystem::u8path(aside), std::filesystem::u8path(games), back);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return gameIn(app.snapshot()).one; }, 60);
            person.waitUntilIdle();
            person.settle();
            Listed returned = gameIn(app.snapshot());
            report("analyzed again after its DLC stopped it, and off the list for now when the setting is turned off, it comes back unticked",
                   failed.state == "Failed" && analyzed.state != "Failed" && !analyzed.ticked && away && !gone && !back && returned.one && !returned.ticked,
                   failed.said + "analyzed again: " + analyzed.said + (gone ? gone.message() + "; " : "") + (back ? back.message() + "; " : "") +
                       format("away %d; then ", away) + returned.said);
        }

        // Ticked by hand again after its DLC stopped it, the game keeps what turning the setting off gives back through a "this game" action on
        // another game, which lends the ticks for a moment: turned off then, it's to do, ticked.
        sys::removeTree(saved);
        copyTo(nsps[0], games + "/another game.nsp");
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            auto rowNamed = [&](const std::string& part) {
                for (auto& row : app.snapshot().all) {
                    if (row.tab == 1 && row.name.find(part) != std::string::npos)
                        return row;
                }
                return App::FullRow();
            };
            auto pointAt = [&](const std::string& part) {
                for (int i = 0; i < 100; i++) {
                    App::Snapshot s = app.snapshot();
                    int at = -1;
                    for (int r = 0; r < (int)s.rows.size(); r++)
                        at = s.rows[(size_t)r].name.find(part) != std::string::npos ? r : at;
                    if (at < 0 || s.focus == at)
                        return at >= 0;
                    person.press(s.focus < at ? ButtonDown : ButtonUp);
                }
                return false;
            };
            const std::string theGame = "LZ Test";
            bool found = pointAt("ANIMAL") && pointAt(theGame);
            if (pointAt("ANIMAL") && rowNamed("ANIMAL").ticked)
                person.press(ButtonA);
            pointAt(theGame);
            if (rowNamed(theGame).ticked)
                person.press(ButtonA);
            person.press(ButtonA);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            App::FullRow failed = rowNamed(theGame);
            pointAt(theGame);
            person.press(ButtonA);
            bool ticked = rowNamed(theGame).ticked;
            pointAt("ANIMAL");
            chooseInMenu(person, app, "Analyze this game again");
            person.waitUntilIdle();
            person.settle();
            App::FullRow lent = rowNamed(theGame);
            goToOption(person, app, "Game and DLC in one file");
            person.press(ButtonA);
            person.waitUntilIdle();
            person.settle();
            App::FullRow off = rowNamed(theGame);
            auto said = [](const App::FullRow& row) { return row.name + format(": %s, ticked %d; ", row.state.c_str(), row.ticked); };
            report("ticked by hand again after its DLC stopped it, through a \"this game\" action on another game, turned off it's to do, ticked",
                   found && failed.state == "Failed" && ticked && lent.state == "Failed" && off.state != "Failed" && off.ticked,
                   format("found %d; ", found) + said(failed) + format("ticked again %d; after the other game's action ", ticked) + said(lent) + "turned off " + said(off));
        }
        sys::removeFile(games + "/another game.nsp");

        // Tried again from its Details after its DLC stopped it, and stopped part way, the game's failure is still remembered, so the next look
        // through the list shows it failed again, and turning the setting off then gives its tick back.
        sys::removeTree(saved);
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            if (gameIn(app.snapshot()).ticked)
                person.press(ButtonA);
            person.press(ButtonA);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            Listed failed = gameIn(app.snapshot());
            bool opened = goToMenuRow(person, app, "Details");
            if (opened) {
                person.press(ButtonA);
                person.waitFor([&] { return app.snapshot().insideReady; }, 60);
                person.press(ButtonX);
                person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
                person.press(ButtonA);
            }
            bool running = person.waitFor([&] { return app.snapshot().screen == "Job"; }, 30);
            person.press(ButtonB);
            bool asked = person.waitFor([&] { return app.snapshot().dialog == "Stop?"; }, 10);
            for (int i = 0; i < 3; i++)
                person.press(ButtonRight);
            person.press(ButtonA);
            person.waitFor([&] { return app.snapshot().screen == "Results"; }, 120);
            std::string stopped = app.snapshot().resultsTitle;
            for (int i = 0; i < 4 && app.snapshot().screen != "Main"; i++) {
                person.press(ButtonB);
                person.settle();
            }
            Listed afterStop = gameIn(app.snapshot());
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            Listed recalled = gameIn(app.snapshot());
            goToOption(person, app, "Game and DLC in one file");
            person.press(ButtonA);
            person.waitUntilIdle();
            person.settle();
            Listed off = gameIn(app.snapshot());
            report("tried again from its Details and stopped, a game its DLC stopped is failed again when the list is looked through, and turned off it's ticked",
                   failed.state == "Failed" && opened && running && asked && afterStop.state != "Failed" && recalled.state == "Failed" && off.state != "Failed" &&
                       off.ticked,
                   format("opened %d, running %d, asked %d, %s; ", opened, running, asked, stopped.c_str()) + "after the stop " + afterStop.said + "looked through " +
                       recalled.said + "turned off " + off.said);
        }

        // The same retried from its Details, and stopped part way or failing for a reason that may pass, such as the card turning down reads of the
        // DLC's file. The setting turned off straight away, with nothing looked through in between, gives the tick back.
        for (bool cardBusy : {false, true}) {
            sys::removeTree(saved);
            settingsWith("installgamefiles=0\n");
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            if (gameIn(app.snapshot()).ticked)
                person.press(ButtonA);
            person.press(ButtonA);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            Listed failed = gameIn(app.snapshot());
            bool opened = goToMenuRow(person, app, "Details");
            if (opened) {
                person.press(ButtonA);
                person.waitFor([&] { return app.snapshot().insideReady; }, 60);
                if (cardBusy)
                    _putenv_s("HBP_TEST_REFUSE_READS", "dlc.nsp|0");
                person.press(ButtonX);
                person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
                person.press(ButtonA);
            }
            bool ran = person.waitFor([&] { return app.snapshot().screen == "Job" || app.snapshot().screen == "Results"; }, 30);
            if (!cardBusy) {
                person.press(ButtonB);
                person.waitFor([&] { return app.snapshot().dialog == "Stop?"; }, 10);
                for (int i = 0; i < 3; i++)
                    person.press(ButtonRight);
                person.press(ButtonA);
            }
            person.waitFor([&] { return app.snapshot().screen == "Results"; }, 120);
            _putenv_s("HBP_TEST_REFUSE_READS", "");
            std::string outcome = app.snapshot().resultsTitle;
            for (auto& line : app.snapshot().results)
                outcome += " | " + line;
            for (int i = 0; i < 4 && app.snapshot().screen != "Main"; i++) {
                person.press(ButtonB);
                person.settle();
            }
            Listed retried = gameIn(app.snapshot());
            goToOption(person, app, "Game and DLC in one file");
            person.press(ButtonA);
            person.waitUntilIdle();
            person.settle();
            Listed off = gameIn(app.snapshot());
            report(cardBusy ? "tried again from its Details and failing as the card turned down reads of its DLC, turned off straight away it's ticked"
                            : "tried again from its Details and stopped, turned off straight away it's ticked",
                   // The busy card's failure still shows, as it's what last happened, and it's ticked to try again.
                   failed.state == "Failed" && opened && ran && off.one && off.ticked &&
                       (cardBusy ? off.said.find("busy") != std::string::npos : off.state != "Failed"),
                   outcome + "; after the retry " + retried.said + "turned off " + off.said);
        }

        // The same for DLC without their game, which go into one file: the damaged one is the first in it, so it's just damaged.
        fresh();
        copyTo(from + "/dlc_small.nsp", games + "/dlc_small.nsp");
        {
            Bytes bytes = readWhole(from + "/dlc.nsp");
            bytes[bytes.size() - 30000] ^= 0xFF;
            sys::File out(games + "/dlc.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_damaged_alone");
        }
        Listed alone = gameIn(listedAfter);
        auto [aloneAgain, aloneDid] = openedAgain("dlcfile_damaged_alone_again");
        report("DLC without their game, one of them damaged, fail, and opened again they're still failed and unticked, and nothing is written",
               alone.state == "Failed" && aloneAgain.one && aloneAgain.state == "Failed" && !aloneAgain.ticked && aloneAgain.second == "Damaged: dump or download it again." &&
                   aloneDid.empty() && savedFiles().empty(),
               alone.said + " then " + aloneAgain.said + "done: " + aloneDid + "; " + savedSaid());

        // DLC without their game go together into one file, named after the first, and the same files a second time make nothing new. With it
        // off, the DLC with something to compress gets a file of its own, and the one with nothing to compress, a file of its own already, stays
        // as it is.
        fresh();
        copyTo(from + "/dlc.nsp", games + "/dlc.nsp");
        copyTo(from + "/dlc_small.nsp", games + "/dlc_small.nsp");
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_alone");
        }
        files = savedFiles();
        report("DLC without their game make one file holding both", wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{dlc, smallDlc}},
               outcome + "; " + savedSaid());
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_alone_again");
        }
        report("and the same files a second time make nothing new", savedFiles() == files, outcome + "; " + savedSaid());
        sys::removeTree(saved);
        settingsWith("installgamefiles=0\ndlcingamefile=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_alone_off");
        }
        report("with it off, the DLC with something to compress gets a file of its own, and the other stays as it is",
               wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{dlc}}, outcome + "; " + savedSaid());

        // Two DLC without their game with nothing to compress save nothing, so they're under Done as any game that saves nothing is, but they
        // don't count as compressed, as no one file holds them. Ticked, they make one file holding both, and the same files a second time make
        // nothing new.
        std::string small2 = from + "/dlc_small2.nsp";
        report("the DLC inputs have make_patch_test.py's dlc_small2.nsp", sys::exists(small2), small2);
        if (sys::exists(small2)) {
            u64 smallDlc2 = titlesIn(small2).at(0);
            fresh();
            copyTo(from + "/dlc_small.nsp", games + "/dlc_small.nsp");
            copyTo(small2, games + "/dlc_small2.nsp");
            settingsWith("installgamefiles=0\n");
            {
                SimConsole console(consoleHere, keyset);
                outcome = doTicked(console, 1, "dlcfile_plain");
            }
            Listed plain = gameIn(listedFirst);
            files = savedFiles();
            report("two DLC without their game with nothing to compress don't count as compressed, and ticked they make one file holding both",
                   plain.one && !plain.compressed && wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{smallDlc, smallDlc2}},
                   plain.said + outcome + "; " + savedSaid());
            // With no game to say its DLC aren't in its file, their line says why they're settled, as any other's does.
            report("and their line says they've nothing to gain", startsWith(plain.second, "Nothing to gain"), plain.said);
            {
                SimConsole console(consoleHere, keyset);
                outcome = doTicked(console, 1, "dlcfile_plain_again");
            }
            report("and the same files a second time make nothing new", savedFiles() == files, outcome + "; " + savedSaid());
        }

        // A file that holds both DLC without their game already, as another tool packs them, repacked here with compression off: one has something
        // to compress, and the file made of it holds the other one too. The same files a second time make nothing new.
        fresh();
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(from + "/dlc.nsp"));
            set.add(std::make_shared<FileArchive>(from + "/dlc_small.nsp"));
            set.group();
            std::vector<const TitleJob*> titles;
            int contents = 0;
            for (auto& job : set.jobs) {
                titles.push_back(&job);
                contents += (int)job.contents.size();
            }
            std::sort(titles.begin(), titles.end(), [](const TitleJob* a, const TitleJob* b) { return a->main->meta.titleId < b->main->meta.titleId; });
            ConvertOptions options;
            options.compress = false;
            NspOutput nsp(games + "/dlc pack.nsp", contents, 0, true, (int)titles.size());
            TitleConverter converter(options, keyset);
            for (auto* title : titles)
                converter.run(*title, nsp);
        }
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_pack");
        }
        files = savedFiles();
        report("a file holding both DLC without their game, one worth compressing, makes one file holding both",
               wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{dlc, smallDlc}}, outcome + "; " + savedSaid());
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_pack_again");
        }
        report("and the same files a second time make nothing new", savedFiles() == files, outcome + "; " + savedSaid());

        // A copy this tool made of the game and its update, without its DLC, given with a DLC and not the original: it's to do, saying its DLC
        // isn't in its file, and saving it makes the game's file again with the DLC. The same files a second time make nothing new.
        // Its file has a long name, as the copies people keep often do: the line on the list still shows that its DLC isn't in its file.
        fresh();
        copyOf(games + "/LZ Test Complete Edition with Every Extra and Bonus Content [0100ABCD12340000][v65536][LZ4].nsp", {});
        copyTo(from + "/dlc.nsp", games + "/dlc.nsp");
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_copy", false, true);
        }
        Listed copy = gameIn(listedFirst);
        report("a copy whose DLC isn't in its file is to do and ticked, and says so",
               copy.one && copy.toDo && copy.ticked && !copy.compressed && copy.second.find("1 DLC not in its file") != std::string::npos, copy.said);
        // As the line under its name is drawn, 500 wide at 14.5, a little smaller first, then cut short (Canvas::textFit), with the font that
        // stands in for the console's here.
        std::string drawn;
        {
            Bytes face = readWhole("C:/Windows/Fonts/segoeui.ttf");
            Font font;
            font.addFace(face.data(), face.size());
            float size = 14.5f;
            while (size > 14.5f * 0.82f && font.measure(copy.second, size) > 500)
                size -= 0.5f;
            drawn = fitText(font, copy.second, size, 500);
        }
        report("and with a long file name, its line still shows that", drawn.find("1 DLC not in its file") != std::string::npos, drawn);
        files = savedFiles();
        report("and saving it makes one file holding the game and the DLC", wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{game, dlc}},
               outcome + "; " + savedSaid());
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_copy_again");
        }
        report("and the same files a second time make nothing new", savedFiles() == files, outcome + "; " + savedSaid());

        // Given with a DLC with nothing to compress, the copy saves nothing, so it's under Done as any game that saves nothing is. It doesn't
        // count as compressed, and says its DLC isn't in its file, which turning Game and DLC in one file off changes and on again changes back.
        // Ticked, it makes the game's file again with the DLC.
        fresh();
        copyOf(games + "/a copy.nsp", {});
        copyTo(from + "/dlc_small.nsp", games + "/dlc_small.nsp");
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            Listed on = gameIn(app.snapshot()), off, back, installing, saving;
            openSettings(person, app);
            person.settle();
            if (optionValue(app, "Game and DLC in one file") != "(no such option)") {
                goToOption(person, app, "Game and DLC in one file");
                person.press(ButtonA);
                person.waitUntilIdle();
                person.settle();
                off = gameIn(app.snapshot());
                person.press(ButtonA);
                person.waitUntilIdle();
                person.settle();
                back = gameIn(app.snapshot());
            }
            // Game files installed, the DLC goes on the console apart from the game anyway, so the copy is ready to install, and saving
            // again, it's as it was.
            goToOption(person, app, "Game files and folders");
            person.press(ButtonA);
            person.waitUntilIdle();
            person.settle();
            installing = gameIn(app.snapshot());
            person.press(ButtonA);
            person.waitUntilIdle();
            person.settle();
            saving = gameIn(app.snapshot());
            auto saysSo = [](const Listed& got) { return got.one && !got.compressed && got.second.find("1 DLC not in its file") != std::string::npos; };
            report("a copy given with a DLC with nothing to compress doesn't count as compressed, and its line says its DLC isn't in its file", saysSo(on), on.said);
            report("turning Game and DLC in one file off makes it compressed, and on again it's as it was",
                   off.one && off.compressed && off.detail.find("not in its file") == std::string::npos && saysSo(back), "off: " + off.said + " on again: " + back.said);
            report("installing game files, it's ready to install as it is, and saving them again, it's as it was",
                   installing.one && installing.ticked && startsWith(installing.second, "Compressed, not installed yet") && saysSo(saving),
                   "installing: " + installing.said + " saving: " + saving.said);
        }
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_copy_small");
        }
        report("and ticked, it makes one file holding the game and the DLC", wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{game, smallDlc}},
               outcome + "; " + savedSaid());

        // A copy holding one of its DLC, with the other given beside it: two DLC, one not in its file, and saving makes one file holding both.
        fresh();
        copyOf(games + "/a copy.nsp", {"dlc_small.nsp"});
        copyTo(from + "/dlc.nsp", games + "/dlc.nsp");
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_copy_one_apart");
        }
        Listed oneApart = gameIn(listedFirst);
        report("a copy holding one of its two DLC says one isn't in its file, and saving makes one file holding the game and both",
               oneApart.one && oneApart.detail.find("2 DLC, 1 not in its file") != std::string::npos && wentThrough(outcome) &&
                   savedHeld() == std::vector<std::vector<u64>>{{game, dlc, smallDlc}},
               oneApart.said + outcome + "; " + savedSaid());

        // With compression off, a copy whose DLC isn't in its file is still a file this tool compressed, which repacking only makes bigger. Asked
        // to repack it before its first look is in, that's known already, and it isn't asked about as a game without an update would be. Its DLC
        // here is one this tool compressed in a file of its own.
        fresh();
        copyOf(games + "/a copy.nsp", {});
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(from + "/dlc.nsp"));
            set.group();
            ConvertOptions options;
            NspOutput nsp(games + "/" + outputFileName(set.jobs.at(0), set, options, 0), (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
        }
        settingsWith("installgamefiles=0\ncompress=0\n");
        _putenv_s("HBP_TEST_SLOW_LOOK", "20000");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().scanned[1] && gameIn(app.snapshot()).one; }, 60);
            Listed before = gameIn(app.snapshot());
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            std::string asked = app.snapshot().dialog;
            report("with compression off, a copy whose DLC isn't in its file isn't asked about as a game without an update", !asked.empty() && asked.find("no update") == std::string::npos,
                   before.said + "asked: " + asked);
            if (!asked.empty())
                person.press(ButtonB);
            person.settle();
        }
        _putenv_s("HBP_TEST_SLOW_LOOK", "");

        // Of two copies of the game as new, one without the DLC and one with it, the one with it is used, and it's done: nothing new is made.
        fresh();
        copyOf(games + "/a copy.nsp", {});
        copyOf(games + "/with dlc.nsp", {"dlc_small.nsp"});
        copyTo(from + "/dlc_small.nsp", games + "/dlc_small.nsp");
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_two_copies");
        }
        Listed both = gameIn(listedFirst);
        report("of a copy without the DLC and one with it, the one with it is used, and nothing new is made",
               both.one && both.mainFile == games + "/with dlc.nsp" && both.done && savedFiles().empty(), both.said + outcome + "; " + savedSaid());

        // A copy without the DLC, given with the merged original it was made from, where the DLC are, gives way to the original, and the game's
        // file is made with the DLC.
        fresh();
        copyOf(games + "/a copy.nsp", {});
        copyTo(from + "/merged.nsp", games + "/merged.nsp");
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_copy_original");
        }
        Listed original = gameIn(listedFirst);
        report("a copy without the DLC, given with its merged original, gives way to the original, and saving makes one file holding the game and the DLC",
               original.one && original.mainFile == games + "/merged.nsp" && wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{game, dlc, smallDlc}},
               original.said + outcome + "; " + savedSaid());

        // Given with its original and its DLC in a file of its own, as 1.5.0 left them, the copy is kept, saying its DLC isn't in its file. Making
        // it again saves nothing, so it's under Done and not ticked, and ticked, it makes one file holding the game and the DLC.
        fresh();
        copyOf(games + "/a copy.nsp", {});
        copyTo(from + "/base.nsp", games + "/base.nsp");
        copyTo(from + "/update.nsp", games + "/update.nsp");
        copyTo(from + "/dlc_small.nsp", games + "/dlc_small.nsp");
        settingsWith("installgamefiles=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_copy_loose");
        }
        Listed loose = gameIn(listedFirst);
        report("a copy given with its original and its DLC in a file of its own is kept, under Done and not ticked, saying its DLC isn't in its file",
               loose.one && loose.mainFile == games + "/a copy.nsp" && loose.done && !loose.ticked && loose.second.find("1 DLC not in its file") != std::string::npos, loose.said);
        report("and ticked, it makes one file holding the game and the DLC", wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{game, smallDlc}},
               outcome + "; " + savedSaid());

        // The same with a copy an older version made: compressing only gives that DLC a file of its own and leaves the copy as it is, so its line
        // doesn't say it's smaller if compressed again.
        fresh();
        _putenv_s("HBP_TEST_MADE_BY", "1.4.3");
        copyOf(games + "/a copy.nsp", {});
        _putenv_s("HBP_TEST_MADE_BY", "");
        copyTo(from + "/merged.nsp", games + "/merged.nsp");
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(from + "/dlc.nsp"));
            set.group();
            ConvertOptions options;
            NspOutput nsp(games + "/" + outputFileName(set.jobs.at(0), set, options, 0), (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
        }
        settingsWith("installgamefiles=0\ndlcingamefile=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_merged_off_older");
        }
        Listed olderApart = gameIn(listedFirst);
        report("off, an older copy that only gives its other DLC a file of its own doesn't say it's smaller if compressed again, and only that DLC's file is made",
               olderApart.one && olderApart.second.find("smaller if compressed again") == std::string::npos && wentThrough(outcome) &&
                   savedHeld() == std::vector<std::vector<u64>>{{smallDlc}},
               olderApart.said + outcome + "; " + savedSaid());

        // With Game and DLC in one file off, the copy given with this tool's file of one DLC and the merged original, where the other DLC is: that
        // DLC has no file of its own, so the row is to do and ticked after its first look, and doing it makes a file of that DLC. Opened again,
        // nothing is written, the row is done, and doing what's ticked makes nothing new.
        fresh();
        copyOf(games + "/a copy.nsp", {});
        copyTo(from + "/merged.nsp", games + "/merged.nsp");
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(from + "/dlc.nsp"));
            set.group();
            ConvertOptions options;
            NspOutput nsp(games + "/" + outputFileName(set.jobs.at(0), set, options, 0), (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
        }
        settingsWith("installgamefiles=0\ndlcingamefile=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_merged_off");
        }
        Listed apart = gameIn(listedFirst);
        report("off, a copy whose other DLC is only inside its merged original is to do and ticked after its first look",
               apart.one && apart.toDo && apart.ticked && !apart.compressed && apart.mainFile == games + "/a copy.nsp", apart.said);
        report("and doing it makes a file of that DLC", wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{smallDlc}}, outcome + "; " + savedSaid());
        // Every file in the games folder and the one files are saved in, with its size.
        auto filesHere = [&] {
            std::vector<std::string> all;
            for (auto& folder : {games, saved}) {
                for (auto& entry : sys::list(folder))
                    all.push_back(folder + "/" + entry.name + format(" %lld", (long long)entry.size));
            }
            std::sort(all.begin(), all.end());
            return all;
        };
        files = savedFiles();
        std::vector<std::string> before = filesHere();
        Listed apartAgain;
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            apartAgain = gameIn(app.snapshot());
        }
        report("opened again with that file, nothing is written and the row is done", filesHere() == before && apartAgain.one && apartAgain.done && !apartAgain.ticked,
               apartAgain.said);
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_merged_off_again");
        }
        report("and doing what's ticked makes nothing new", savedFiles() == files, outcome + "; " + savedSaid());

        // A refused read never means a file isn't there. The same files with the other DLC's own file too, which the card turns down: until
        // it's read, that DLC isn't taken to have no file of its own, so with the setting on the copy isn't given up for its original, and
        // with it off no file of that DLC is made. Doing what's ticked writes nothing, and once the read goes through, still nothing.
        copyTo(from + "/dlc_small.nsp", games + "/dlc_small.nsp");
        for (const char* setting : {"", "dlcingamefile=0\n"}) {
            std::string which = *setting ? "off" : "on";
            sys::removeTree(saved);
            settingsWith(std::string("installgamefiles=0\n") + setting);
            std::vector<std::string> was = filesHere();
            _putenv_s("HBP_TEST_REFUSE", (games + "/dlc_small.nsp").c_str());
            auto [refused, didRefused] = openedAgain("dlcfile_refused_" + which);
            _putenv_s("HBP_TEST_REFUSE", "");
            auto [read, didRead] = openedAgain("dlcfile_refused_read_" + which);
            report("with it " + which + ", a DLC's own file the card turns down doesn't count as missing: the copy stays as it is, and nothing is written",
                   refused.one && refused.mainFile == games + "/a copy.nsp" && !refused.ticked && didRefused.empty() && filesHere() == was,
                   refused.said + "done: " + didRefused + "; " + savedSaid());
            report("and with it " + which + ", once that file is read, still nothing is written",
                   read.one && read.mainFile == games + "/a copy.nsp" && didRead.empty() && filesHere() == was, read.said + "done: " + didRead + "; " + savedSaid());
        }

        // With it off, a DLC damaged inside the merged original, where it has no file of its own, fails as its file is written. That's
        // remembered, so each time the app opens again its row says it's damaged and isn't ticked, and the file isn't written and thrown away
        // once more.
        fresh();
        copyOf(games + "/a copy.nsp", {});
        {
            Bytes merged = readWhole(from + "/merged.nsp"), alone = readWhole(from + "/dlc.nsp");
            FileArchive dlcFile(from + "/dlc.nsp"), mergedFile(from + "/merged.nsp");
            const Archive::Entry* biggest = nullptr;
            for (auto& entry : dlcFile.entries())
                if (endsWithNoCase(entry.name, ".nca") && (!biggest || entry.size > biggest->size))
                    biggest = &entry;
            const Archive::Entry* inMerged = biggest ? mergedFile.find(biggest->name) : nullptr;
            bool found = inMerged && inMerged->size == biggest->size && inMerged->size > 60000 &&
                         memcmp(&merged[(size_t)inMerged->offset], &alone[(size_t)biggest->offset], (size_t)biggest->size) == 0;
            report("the DLC's game data is found in the merged original", found);
            if (found)
                merged[(size_t)(inMerged->offset + inMerged->size - 30000)] ^= 0xFF;
            sys::File out(games + "/merged.nsp", sys::File::Mode::Create);
            out.write(0, merged.data(), merged.size());
        }
        settingsWith("installgamefiles=0\ndlcingamefile=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_merged_damaged");
        }
        report("off, a DLC damaged in the merged original fails as its file is written, leaving nothing",
               outcome.find("damaged") != std::string::npos && savedFiles().empty(), outcome + "; " + savedSaid());
        for (int launch = 2; launch <= 3; launch++) {
            auto [again, did] = openedAgain(format("dlcfile_merged_damaged_%d", launch));
            report(format("opened a %s time, it's failed and unticked, saying it's damaged, and doing what's ticked writes nothing", launch == 2 ? "second" : "third"),
                   again.one && again.state == "Failed" && !again.ticked && again.second == "Damaged: dump or download it again." && did.empty() && savedFiles().empty(),
                   again.said + "done: " + did + "; " + savedSaid());
        }

        // The same with the other DLC damaged, which comes after the first by its title ID: the first one's file is made, and stays, before the
        // second fails, so from then on the row is made of that file. The failure is still remembered, as it goes by the file the damaged DLC
        // is in, and the second DLC's file isn't written and thrown away again.
        fresh();
        copyOf(games + "/a copy.nsp", {});
        {
            Bytes merged = readWhole(from + "/merged.nsp"), alone = readWhole(from + "/dlc_small.nsp");
            FileArchive dlcFile(from + "/dlc_small.nsp"), mergedFile(from + "/merged.nsp");
            const Archive::Entry* biggest = nullptr;
            for (auto& entry : dlcFile.entries())
                if (endsWithNoCase(entry.name, ".nca") && (!biggest || entry.size > biggest->size))
                    biggest = &entry;
            const Archive::Entry* inMerged = biggest ? mergedFile.find(biggest->name) : nullptr;
            bool found = inMerged && inMerged->size == biggest->size && inMerged->size > 0x8000 &&
                         memcmp(&merged[(size_t)inMerged->offset], &alone[(size_t)biggest->offset], (size_t)biggest->size) == 0;
            report("the second DLC's game data is found in the merged original", found && smallDlc > dlc, format("found %d, %016llx after %016llx", found, (unsigned long long)smallDlc, (unsigned long long)dlc));
            if (found)
                merged[(size_t)(inMerged->offset + inMerged->size - 0x2000)] ^= 0xFF;
            sys::File out(games + "/merged.nsp", sys::File::Mode::Create);
            out.write(0, merged.data(), merged.size());
        }
        settingsWith("installgamefiles=0\ndlcingamefile=0\n");
        {
            SimConsole console(consoleHere, keyset);
            outcome = doTicked(console, 1, "dlcfile_merged_second_damaged");
        }
        std::vector<std::string> madeFirst = savedFiles();
        report("off, with the second DLC damaged, the first one's file is made and stays, and the second fails",
               outcome.find("damaged") != std::string::npos && madeFirst.size() == 1, outcome + "; " + savedSaid());
        for (int launch = 2; launch <= 3; launch++) {
            auto [again, did] = openedAgain(format("dlcfile_merged_second_damaged_%d", launch));
            report(format("opened a %s time, made of the first DLC's file now, it's still failed and unticked, and doing what's ticked writes nothing", launch == 2 ? "second" : "third"),
                   again.one && again.state == "Failed" && !again.ticked && again.second == "Damaged: dump or download it again." && did.empty() && savedFiles() == madeFirst,
                   again.said + "done: " + did + "; " + savedSaid());
        }

        // With it off, saving beside this tool's copy of the game only gives a DLC a file of its own, and the copy stays as it is, so only that
        // file counts for room. On a nearly full card, and on a FAT32 drive that can't hold a file as big as the copy, the DLC's file is made,
        // with no warning and no refusal for the whole game's size. HBP_TEST_LARGEST_FILE stands in for FAT32's 4 GB, scaled to these games.
        i64 slack = 2 * (i64)readWhole(from + "/dlc_small.nsp").size() + (2LL << 20);
        for (bool fat32 : {false, true}) {
            fresh();
            copyOf(games + "/a copy.nsp", {});
            copyTo(from + "/merged.nsp", games + "/merged.nsp");
            {
                TitleSet set(keyset);
                set.add(std::make_shared<FileArchive>(from + "/dlc.nsp"));
                set.group();
                ConvertOptions options;
                NspOutput nsp(games + "/" + outputFileName(set.jobs.at(0), set, options, 0), (int)set.jobs.at(0).contents.size(), 0, true);
                TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
            }
            settingsWith("installgamefiles=0\ndlcingamefile=0\n");
            std::string where = fat32 ? "on a FAT32 drive" : "on a nearly full card";
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            i64 counted = 0;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1 && row.ticked)
                    counted = std::max(counted, row.afterBytes + row.marginBytes);
            }
            report("off, " + where + ", the copy and its DLC count for far more than the DLC alone", counted > slack + (4LL << 20), formatSize(counted));
            // Room for the DLC's file, or a file that size, and what's kept free, but not for the whole game.
            if (fat32) {
                _putenv_s("HBP_TEST_LARGEST_FILE", std::to_string(slack + (4LL << 20)).c_str());
            } else {
                console.setFree(Storage::Sd, roomToKeepOn(console.totalBytes(Storage::Sd)) + slack);
                _putenv_s("HBP_TEST_FREE_SPACE", std::to_string(RoomToKeep + slack).c_str());
            }
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            std::string asked = app.snapshot().dialog + ": " + app.snapshot().dialogText;
            bool going = app.snapshot().dialog.find("this game?") != std::string::npos;
            person.press(ButtonA);
            person.waitUntilIdle();
            person.shot(fat32 ? "dlcfile_merged_off_fat32" : "dlcfile_merged_off_nearly_full");
            outcome = app.snapshot().resultsTitle;
            for (auto& line : app.snapshot().results)
                outcome += " | " + line;
            _putenv_s("HBP_TEST_LARGEST_FILE", "");
            _putenv_s("HBP_TEST_FREE_SPACE", "");
            report("off, " + where + ", the DLC's file alone is made, as there's room for it",
                   going && wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{smallDlc}}, asked + " / " + outcome + "; " + savedSaid());
        }

        // A DLC that compresses well, bigger than this tool's small copy of its game beside it: saving its file never counts for more than the
        // copy and its DLC come to together, as 1.5.6 counted. With just that much room, or a FAT32 drive that can hold a file just that size,
        // its file is made, with no warning and no refusal. Both DLC are in one file another tool packed, so neither has a file of its own.
        std::string smallGame = root + "/dlc small game";
        for (bool fat32 : {false, true}) {
            fresh();
            sys::removeTree(smallGame);
            {
                TitleSet set(keyset);
                set.add(std::make_shared<FileArchive>(from + "/base.nsp"));
                set.group();
                std::string folder = extractTitle(set.jobs.at(0), set, smallGame).path;
                sys::removeTree(folder + "/romfs");
                sys::makeDirectories(folder + "/romfs");
                std::string text;
                for (int i = 0; i < 2000; i++)
                    text += "A small game. ";
                writeText(folder + "/romfs/small.txt", text);
                ExtractedGame smallGameFolder = ExtractedGame::open(folder);
                NspOutput nsp(games + "/a small copy.nsp", smallGameFolder.contentCount(), 0, true);
                TitleConverter(ConvertOptions(), keyset).build(smallGameFolder, nsp);
            }
            sys::removeTree(smallGame);
            {
                TitleSet set(keyset);
                set.add(std::make_shared<FileArchive>(from + "/dlc.nsp"));
                set.add(std::make_shared<FileArchive>(from + "/dlc_small.nsp"));
                set.group();
                std::vector<const TitleJob*> titles;
                int contents = 0;
                for (auto& job : set.jobs) {
                    titles.push_back(&job);
                    contents += (int)job.contents.size();
                }
                std::sort(titles.begin(), titles.end(), [](const TitleJob* a, const TitleJob* b) { return a->main->meta.titleId < b->main->meta.titleId; });
                ConvertOptions options;
                options.compress = false;
                NspOutput nsp(games + "/dlc pack.nsp", contents, 0, true, (int)titles.size());
                TitleConverter converter(options, keyset);
                for (auto* title : titles)
                    converter.run(*title, nsp);
            }
            settingsWith("installgamefiles=0\ndlcingamefile=0\n");
            std::string where = fat32 ? "on a FAT32 drive" : "on a nearly full card";
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            i64 counted = 0, now = 0;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1 && row.ticked) {
                    counted = std::max(counted, row.afterBytes + row.marginBytes);
                    now = std::max(now, row.nowBytes);
                }
            }
            i64 copyBytes = (i64)readWhole(games + "/a small copy.nsp").size(), dlcBytes = (i64)readWhole(from + "/dlc.nsp").size();
            std::string sizes = "counted " + formatSize(counted) + ", now " + formatSize(now) + ", the copy " + formatSize(copyBytes) + ", the DLC " + formatSize(dlcBytes);
            i64 room = counted + (64 << 10);
            if (fat32) {
                _putenv_s("HBP_TEST_LARGEST_FILE", std::to_string(room).c_str());
            } else {
                console.setFree(Storage::Sd, roomToKeepOn(console.totalBytes(Storage::Sd)) + room);
                _putenv_s("HBP_TEST_FREE_SPACE", std::to_string(RoomToKeep + room).c_str());
            }
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            std::string asked = app.snapshot().dialog + ": " + app.snapshot().dialogText;
            bool going = app.snapshot().dialog.find("this game?") != std::string::npos;
            person.press(ButtonA);
            person.waitUntilIdle();
            person.shot(fat32 ? "dlcfile_small_copy_fat32" : "dlcfile_small_copy_nearly_full");
            outcome = app.snapshot().resultsTitle;
            for (auto& line : app.snapshot().results)
                outcome += " | " + line;
            _putenv_s("HBP_TEST_LARGEST_FILE", "");
            _putenv_s("HBP_TEST_FREE_SPACE", "");
            report("off, " + where + ", a DLC that compresses well beside a smaller copy counts no more than both together, so its file is made",
                   counted > 0 && copyBytes < dlcBytes && going && wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{dlc}, {smallDlc}},
                   sizes + "; " + asked + " / " + outcome + "; " + savedSaid());
        }

        // The same before its first look, with a copy an older version made, which isn't known to stay as it is until then: the copy still
        // doesn't count, and the rest counts an eighth more, so X asks to go on rather than warn that the card is nearly full.
        fresh();
        _putenv_s("HBP_TEST_MADE_BY", "1.4.3");
        copyOf(games + "/a copy.nsp", {});
        _putenv_s("HBP_TEST_MADE_BY", "");
        copyTo(from + "/merged.nsp", games + "/merged.nsp");
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(from + "/dlc.nsp"));
            set.group();
            ConvertOptions options;
            NspOutput nsp(games + "/" + outputFileName(set.jobs.at(0), set, options, 0), (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
        }
        settingsWith("installgamefiles=0\ndlcingamefile=0\n");
        _putenv_s("HBP_TEST_SLOW_LOOK", "600000");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().scanned[1] && gameIn(app.snapshot()).one; }, 60);
            person.settle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            i64 now = 0;
            bool analyzed = false;
            for (auto& row : app.snapshot().all) {
                if (row.tab != 1 || !row.ticked)
                    continue;
                analyzed = analyzed || row.hasEstimate;
                now = std::max(now, row.nowBytes);
            }
            report("off, before its first look, an older copy and its DLC aren't analyzed yet, and come to far more than the DLC alone",
                   !analyzed && now > slack + (4LL << 20), formatSize(now));
            console.setFree(Storage::Sd, roomToKeepOn(console.totalBytes(Storage::Sd)) + slack);
            _putenv_s("HBP_TEST_FREE_SPACE", std::to_string(RoomToKeep + slack).c_str());
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            std::string asked = app.snapshot().dialog + ": " + app.snapshot().dialogText;
            report("and on a nearly full card, X asks to save it, as only the DLC is counted", app.snapshot().dialog.find("this game?") != std::string::npos, asked);
            person.press(ButtonB);
            person.settle();
            _putenv_s("HBP_TEST_FREE_SPACE", "");
        }
        _putenv_s("HBP_TEST_SLOW_LOOK", "");

        // An installed game with its DLC, saved as an NSP, the same: one file with it on, and with it off, a file each.
        fresh();
        std::string kept = root + "/sd/dlc one file";
        sys::removeTree(kept);
        sys::makeDirectories(kept);
        {
            SimConsole console(consoleHere, keyset);
            console.install({from + "/base.nsp", from + "/update.nsp", from + "/dlc.nsp", from + "/dlc_small.nsp"}, Storage::Sd);
            settingsWith("replace=0\n");
            outcome = doTicked(console, 0, "dlcfile_installed");
            files = savedFiles();
            report("saving an installed game with two DLC makes one file holding all three",
                   wentThrough(outcome) && files.size() == 1 && titlesIn(saved + "/" + files[0]) == std::vector<u64>{game, dlc, smallDlc}, outcome + "; " + savedSaid());
            std::string elsewhere = files.size() == 1 ? firstSectionsElsewhere(ncasInFile(saved + "/" + files[0])) : "no file";
            report("every NCA in that file starts its first section at 0x4000, as Nintendo's do", elsewhere.empty(), elsewhere);
            if (files.size() == 1)
                sys::renameFile(saved + "/" + files[0], kept + "/" + files[0]);
            sys::removeTree(saved);
            settingsWith("replace=0\ndlcingamefile=0\n");
            outcome = doTicked(console, 0, "dlcfile_installed_off");
            report("and with it off, three, each holding one of them",
                   wentThrough(outcome) && savedHeld() == std::vector<std::vector<u64>>{{game}, {dlc}, {smallDlc}}, outcome + "; " + savedSaid());
        }

        // An installed DLC that's damaged is named as the DLC, without a file name, as it isn't in a file.
        sys::removeTree(consoleHere);
        sys::removeTree(saved);
        {
            SimConsole console(consoleHere, keyset);
            console.install({from + "/base.nsp", from + "/update.nsp", from + "/dlc.nsp"}, Storage::Sd);
            const InstalledContent* largest = nullptr;
            InstalledGame installed = console.describe(game);
            for (auto& meta : installed.metas) {
                for (auto& content : meta.contents) {
                    if (meta.key.type == Cnmt::MetaAddOnContent && (!largest || content.size > largest->size))
                        largest = &content;
                }
            }
            if (largest) {
                std::string path = console.contentPath(Storage::Sd, largest->id);
                Bytes bytes = readWhole(path);
                bytes[bytes.size() - 30000] ^= 0xFF;
                sys::File out(path, sys::File::Mode::Create);
                out.write(0, bytes.data(), bytes.size());
            }
            settingsWith("replace=0\n");
            outcome = doTicked(console, 0, "dlcfile_installed_damaged");
            std::string itsDlc = format("Its DLC %016llX", (unsigned long long)dlc);
            report("an installed DLC that's damaged is named, with no file name, and nothing is left saved",
                   largest && outcome.find(itsDlc + ": ") != std::string::npos && outcome.find(itsDlc + " in '") == std::string::npos && savedFiles().empty(),
                   outcome + "; " + savedSaid());
        }

        // That one file installed puts the game and both DLC on a console that had none of it.
        sys::removeTree(consoleHere);
        {
            SimConsole console(consoleHere, keyset);
            settingsWith("installgamefiles=1\nfilesfolder=" + kept + "\n");
            outcome = doTicked(console, 1, "dlcfile_installed_again");
            int bases = 0, dlcs = 0;
            for (u64 id : console.listApplications()) {
                for (auto& meta : console.describe(id).metas) {
                    bases += meta.key.type == Cnmt::MetaApplication ? 1 : 0;
                    dlcs += meta.key.type == Cnmt::MetaAddOnContent ? 1 : 0;
                }
            }
            std::string problem = console.checkConsistent(keyset);
            report("that file installed puts the game and both DLC on the console, whole", wentThrough(outcome) && bases == 1 && dlcs == 2 && problem.empty(),
                   outcome + format("; %d games, %d DLC; ", bases, dlcs) + problem);
            std::string elsewhere = firstSectionsElsewhere(ncasOnConsole(console));
            report("and every NCA installed starts its first section at 0x4000", elsewhere.empty(), elsewhere);
        }

        // A copy saved where NSPs go, outside the folder the games are in, is this app's by what's in it, whatever its file is called. A file
        // named with [LZ4] that this app didn't make isn't taken for a copy.
        {
            std::string away = root + "/sd/dlc saved away";
            auto oneGame = [&](const std::string& name, bool made, const std::string& shot, bool refused = false) {
                fresh();
                sys::removeTree(away);
                sys::makeDirectories(away);
                copyTo(from + "/base.nsp", games + "/base.nsp");
                copyTo(from + "/update.nsp", games + "/update.nsp");
                if (made)
                    copyOf(away + "/" + name, {});
                else
                    copyTo(from + "/base.nsp", away + "/" + name);
                settingsWith("installgamefiles=0\nnspfolder=" + away + "\n");
                if (refused)
                    _putenv_s("HBP_TEST_REFUSE", (away + "/" + name).c_str());
                SimConsole console(consoleHere, keyset);
                HostPlatform platform(root, keys, &console);
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                goToTab(person, app, 1);
                person.waitUntilIdle();
                person.settle();
                person.shot(shot);
                _putenv_s("HBP_TEST_REFUSE", "");
                return gameIn(app.snapshot());
            };
            Listed mine = oneGame("my game.nsp", true, "dlcfile_renamed");
            report("a copy renamed to anything where NSPs are saved is still this app's copy of its game",
                   mine.one && mine.done && !mine.toDo && endsWithNoCase(mine.mainFile, "my game.nsp"), mine.said);
            Listed other = oneGame(format("Plain [%016llX][v0][LZ4].nsp", (unsigned long long)game), false, "dlcfile_decoy");
            report("and a file named with [LZ4] that this app didn't make isn't taken for a copy",
                   other.one && other.toDo && !other.done && !containsNoCase(other.mainFile, "[LZ4]"), other.said);
            // A refused read tells nothing of what's in a file: the game isn't offered to be made while a file where NSPs are saved can't be read.
            Listed turnedDown = oneGame("turned down.nsp", true, "dlcfile_copy_refused", true);
            report("and a file there the card turns down may be that game's copy, so the game isn't ticked to be made again",
                   turnedDown.one && !turnedDown.done && !turnedDown.ticked, turnedDown.said);
            Listed readAfter = oneGame("turned down.nsp", true, "dlcfile_copy_read_after");
            report("and once it's read, the game is done", readAfter.one && readAfter.done && !readAfter.ticked, readAfter.said);
            // Left on the card, the copy in it would be listed by the tests after this one.
            sys::removeTree(away);
        }

        // The setting is with the others that rarely need changing, and is saved.
        settingsWith("");
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            openSettings(person, app);
            person.settle();
            std::string before = optionValue(app, "Game and DLC in one file");
            if (before != "(no such option)") {
                goToOption(person, app, "Game and DLC in one file");
                person.press(ButtonA);
                person.settle();
                person.shot("dlcfile_setting");
            }
            report("Game and DLC in one file is in the settings, on to begin with, and turned off it's saved",
                   before == "On" && optionValue(app, "Game and DLC in one file") == "Off" && readText(root + "/data/settings.txt").find("dlcingamefile=0") != std::string::npos, before);
        }

        sys::removeTree(games);
        sys::removeTree(kept);
        sys::removeTree(consoleHere);
        startOver(root);
    };

    // A solid NSZ with its update, as big games come: read out of order, its streams are kept aside, in memory as far as there's room and the
    // rest in a temporary copy on the SD card. The question says so, and how much, unless all of it fits in memory; the room it needs counts
    // the copy; and once it's done, no copy is left. Its streams are kept here from the first time back, as a big game's are.
    auto solidCopyIsSaid = [&] {
        const char* solid = getenv("HBP_TEST_SOLID_FILES");
        if (!solid || !*solid) {
            printf("  (no solid NSZs to try: HBP_TEST_SOLID_FILES isn't set)\n");
            return;
        }
        wipeData(root);
        std::string games = root + "/sd/solid games", consoleHere = root + "/console_solid", temp = root + "/data/temp", logHere = root + "/data/log.txt";
        sys::removeTree(games);
        sys::removeTree(consoleHere);
        sys::makeDirectories(games);
        i64 streams = 0;
        for (const char* name : {"base.nsz", "update.nsz"}) {
            std::string from = std::string(solid) + "/" + name;
            Bytes bytes = readWhole(from);
            sys::File out(games + "/" + name, sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(from));
            for (auto& summary : set.summarize())
                streams += summary.solidBytes;
        }
        report("the solid NSZs have streams packed solid", streams > 0, format("%lld", (long long)streams));
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=1\ndeleteinstalled=0\nminimumsaving=0\n"
                                               "checkwritten=1\nhidecompressed=0\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\nfilesfolder=" + games + "\n");
        // What's set for the tests is put back as it was afterwards.
        auto setFor = [](const char* name, const char* value) {
            const char* was = getenv(name);
            std::string kept = was ? was : "";
            _putenv_s(name, value);
            return kept;
        };
        auto copiesLeft = [&] {
            std::string left;
            if (sys::isDirectory(temp)) {
                for (auto& entry : sys::list(temp))
                    left += (left.empty() ? "" : ", ") + entry.name;
            }
            return left;
        };

        // Opens the app on the list of game files, with this much free on the SD card, and asks to install what's ticked: the question,
        // and said yes to, what came of it.
        struct Asked {
            std::string question, outcome;
            i64 output = 0;
            size_t installed = 0;
            u32 version = 0;
        };
        auto ask = [&](const std::string& shot, i64 sdFree, bool install) {
            Asked asked;
            auto console = std::make_unique<SimConsole>(consoleHere, keyset);
            console->setFree(Storage::Sd, sdFree);
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1 && row.hasUpdate)
                    asked.output = row.afterBytes + row.marginBytes;
            }
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            asked.question = app.snapshot().dialog + ": " + app.snapshot().dialogText;
            person.shot(shot);
            bool going = app.snapshot().dialog.rfind("Install", 0) == 0;
            person.press(install && going ? ButtonA : ButtonB);
            if (install && going) {
                person.waitUntilIdle();
                person.shot(shot + "_done");
                asked.outcome = app.snapshot().resultsTitle;
                for (auto& line : app.snapshot().results)
                    asked.outcome += " | " + line;
                if (app.snapshot().screen == "Results")
                    person.press(ButtonA);
                for (u64 id : console->listApplications()) {
                    asked.installed++;
                    for (auto& meta : console->describe(id).metas)
                        asked.version = std::max(asked.version, meta.key.version);
                }
                healthy(*console, shot);
            }
            person.settle();
            return asked;
        };

        // With no memory to keep it in, as from the album: said, with how much.
        std::string said = format("can need a temporary copy of up to %s on the SD card", formatSize(streams).c_str());
        Asked roomy = ask("solid_question", -1, false);
        report("a solid NSZ with its update, too much for memory: the question says it can need a temporary copy on the SD card, and how much",
               roomy.question.rfind("Install", 0) == 0 && roomy.question.find("is packed solid") != std::string::npos && roomy.question.find(said) != std::string::npos,
               roomy.question);
        report("and what it comes to was found", roomy.output > 0, format("%lld", (long long)roomy.output));
        // Room for the game, and not for the copy as well.
        // The pretend card is 64 GB, of which 2% always stays free.
        i64 needed = roomy.output + roomToKeepOn(64LL << 30) + streams;
        // Short even keeping 64 MB, so there's no going on anyway.
        Asked tight = ask("solid_no_room_for_copy", roomy.output + RoomToKeep + streams / 2, false);
        report("without room for the copy as well, that's said before anything starts, and that it's for the copy",
               tight.question.rfind("There isn't enough room", 0) == 0 && tight.question.find("the SD card") != std::string::npos &&
                   tight.question.find("room for a temporary copy") != std::string::npos,
               tight.question);
        Asked enough = ask("solid_room_for_copy", needed + (1 << 20), false);
        report("with room for both, it goes ahead", enough.question.rfind("Install", 0) == 0, enough.question);
        // All of it fits in memory: nothing to say.
        std::string memoryWas = setFor("HBP_TEST_SPARE_MEMORY", "4000000000");
        Asked inMemory = ask("solid_fits_in_memory", -1, false);
        report("one that fits in memory isn't said to need a copy", inMemory.question.rfind("Install", 0) == 0 && inMemory.question.find("packed solid") == std::string::npos,
               inMemory.question);

        // Installed, with its streams kept from the first time back: in memory, with no file at all.
        std::string keptWas = setFor("HBP_TEST_MOST_KEPT_SECTION", "1"), rewindsWas = setFor("HBP_TEST_REWINDS_BEFORE_KEEPING", "0");
        sys::removeFile(logHere);
        Asked memory = ask("solid_installed_in_memory", -1, true);
        std::string log = readText(logHere);
        report("installed, kept in memory", memory.outcome.rfind("Finished |", 0) == 0 && memory.installed == 1 && memory.version == 65536 &&
                                                 log.find("kept in memory") != std::string::npos && log.find("temporary copy") == std::string::npos,
               memory.outcome + format("; %d installed, v%u", (int)memory.installed, memory.version));
        report("with no copy on the card", copiesLeft().empty(), copiesLeft());

        // And with no memory for it: a temporary copy on the card, gone once it's done.
        _putenv_s("HBP_TEST_SPARE_MEMORY", memoryWas.c_str());
        sys::removeTree(consoleHere);
        sys::removeFile(logHere);
        Asked file = ask("solid_installed_with_copy", -1, true);
        log = readText(logHere);
        report("installed again, going through a temporary copy on the card", file.outcome.rfind("Finished |", 0) == 0 && file.installed == 1 && file.version == 65536 &&
                                                                              log.find("temporary copy of up to") != std::string::npos,
               file.outcome + format("; %d installed, v%u", (int)file.installed, file.version));
        report("and the copy is gone once it's done", copiesLeft().empty(), copiesLeft());
        _putenv_s("HBP_TEST_MOST_KEPT_SECTION", keptWas.c_str());
        _putenv_s("HBP_TEST_REWINDS_BEFORE_KEEPING", rewindsWas.c_str());

        sys::removeTree(consoleHere);
        sys::removeTree(games);
    };

    // The log is closed and opened again once a second, and a card can turn opening it down now and then. What's said meanwhile is kept, and
    // goes in once the card lets it, a second later or so. It used to stop the log for good, so all a tester's log held was the app opening.
    auto logRefused = [&] {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        std::string logHere = root + "/data/log.txt";
        auto count = [](const std::string& text, const std::string& what) {
            int found = 0;
            for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
                found++;
            return found;
        };
        // Over a second after the last thing said, the log is closed and opened again with the next, so what comes after that waits on the card.
        auto lookAgain = [&](int tab) {
            goToTab(person, app, tab);
            person.waitUntilIdle();
            person.waitFor([] { return false; }, 1.2);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return app.snapshot().scanning; }, 10);
            person.waitUntilIdle();
        };
        const std::string filesLine = "game files and folders on this list", installedLine = "games installed, ";
        // Read past what turns the app down, as that's every file of this process the tests name.
        auto readPast = [](const std::string& path) {
            std::string text;
            FILE* file = nullptr;
            if (_wfopen_s(&file, std::filesystem::u8path(path).wstring().c_str(), L"rb") != 0 || !file)
                return text;
            char buffer[65536];
            for (size_t got; (got = fread(buffer, 1, sizeof buffer, file)) > 0;)
                text.append(buffer, got);
            fclose(file);
            return text;
        };
        std::string before = readText(logHere);
        report("the log is being kept", !before.empty(), format("%d bytes", (int)before.size()));
        // Turned down for a few seconds. What's said first still goes in, as the log is open then: it's closing it and opening it again
        // afterwards that's turned down. Then Game files is looked through again, which says so in the log.
        _putenv_s("HBP_TEST_REFUSE", logHere.c_str());
        lookAgain(0);
        lookAgain(1);
        person.waitFor([] { return false; }, 2.5);
        std::string refused = readPast(logHere);
        _putenv_s("HBP_TEST_REFUSE", "");
        // Let through, and once it's been asked for again, a few seconds on, Installed games looked through again.
        person.waitFor([] { return false; }, 5.5);
        lookAgain(0);
        person.waitFor([] { return false; }, 1.5);
        std::string after = readText(logHere);
        report("while the card turns the log down, what's said isn't written", count(refused, filesLine) == count(before, filesLine),
               format("%d then %d", count(before, filesLine), count(refused, filesLine)));
        report("what's said meanwhile goes in once the card lets it", count(after, filesLine) > count(before, filesLine),
               format("%d then %d", count(before, filesLine), count(after, filesLine)));
        report("and the log goes on after", count(after, installedLine) > count(refused, installedLine) && after.size() > refused.size(),
               format("%d then %d, %d bytes then %d", count(refused, installedLine), count(after, installedLine), (int)refused.size(), (int)after.size()));
    };

    // A tester's console turned log.txt down each time the app opened, so the log was log-other.txt, which nobody knew to look for. It gets the
    // usual name once the system lets it, and an old log.txt the system held on to as the app opened goes then.
    auto logNamed = [&] {
        std::string logHere = root + "/data/log.txt", otherHere = root + "/data/log-other.txt";
        // Past what turns the app down, and shared, as the app has the log open.
        auto rawText = [](const std::string& path) {
            std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
            if (!file)
                return std::string("(not there)");
            return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        };
        auto console = freshConsole();
        writeText(logHere, "An old log\n");
        _putenv_s("HBP_TEST_REFUSE", ("!" + logHere).c_str());
        // Every game has a newer version, as far as the console knows, which isn't worth a line for a game not known to be compressed, as none
        // is the first time the app opens.
        for (u64 application : console->listApplications())
            console->versionList[application] = {0x7FFF0000, 0};
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        auto moreToSay = [&] {
            person.waitFor([] { return false; }, 1.2);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return app.snapshot().scanning; }, 10);
            person.waitUntilIdle();
        };
        moreToSay();
        // The console says it couldn't create it, and the made-up one that it couldn't open it, both with the system's code.
        const std::string turnedDown = "'" + logHere + "' (2001-0106)", installedLine = "games installed, ", renamed = "Renamed log-other.txt to log.txt";
        std::string other = rawText(otherHere), old = rawText(logHere);
        report("with log.txt turned down as the app opens, the log is kept as log-other.txt, which says why",
               other.find(turnedDown) != std::string::npos && other.find(installedLine) != std::string::npos, other.substr(0, 300));
        report("and log.txt is left as it was meanwhile", old == "An old log\n", old.substr(0, 100));
        _putenv_s("HBP_TEST_REFUSE", "");
        // It's asked for every few seconds, as each time it's turned down is a refused request.
        person.waitFor([] { return false; }, 5.5);
        moreToSay();
        moreToSay();
        std::string named = rawText(logHere);
        report("once the system lets it, the log is log.txt, with everything since the app opened in it",
               named.find(turnedDown) != std::string::npos && named.find(renamed) != std::string::npos && named.find("An old log") == std::string::npos &&
               named.find(installedLine) != std::string::npos, named.substr(0, 300));
        report("and log-other.txt is gone", !std::filesystem::exists(std::filesystem::u8path(otherHere)));
        size_t at = named.find(renamed);
        report("and the log goes on in it", at != std::string::npos && named.find(installedLine, at) != std::string::npos,
               at == std::string::npos ? std::string("not renamed") : named.substr(at, 300));
        report("a game not known to be compressed, which the console only offers a newer version of, isn't named in the log",
               named.find("offers a newer version") == std::string::npos && named.find(installedLine) != std::string::npos);
    };

    // Keep a log turned off and on again while the log is log-other.txt, as the system turned log.txt down when the app opened, and lets it now:
    // the new log is log.txt, which giving log-other.txt that name later used to delete, losing the rest of the log.
    auto logToggled = [&] {
        std::string logHere = root + "/data/log.txt";
        auto console = freshConsole();
        _putenv_s("HBP_TEST_REFUSE", ("!" + logHere).c_str());
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        _putenv_s("HBP_TEST_REFUSE", "");
        goToOption(person, app, "Keep a log");
        person.press(ButtonA);
        person.settle();
        std::string off = optionValue(app, "Keep a log");
        person.press(ButtonA);
        person.settle();
        std::string on = optionValue(app, "Keep a log");
        while (app.snapshot().screen != "Main")
            person.press(ButtonB);
        person.settle();
        // Past when log-other.txt would have been given its name, then more said.
        person.waitFor([] { return false; }, 6.5);
        chooseInMenu(person, app, "Refresh the list");
        person.waitFor([&] { return app.snapshot().scanning; }, 10);
        person.waitUntilIdle();
        person.waitFor([] { return false; }, 1.5);
        chooseInMenu(person, app, "Refresh the list");
        person.waitFor([&] { return app.snapshot().scanning; }, 10);
        person.waitUntilIdle();
        std::ifstream file(std::filesystem::u8path(logHere), std::ios::binary);
        std::string log = file ? std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()) : std::string("(not there)");
        int installed = 0;
        for (size_t at = log.find("games installed, "); at != std::string::npos; at = log.find("games installed, ", at + 1))
            installed++;
        report("Keep a log turned off and on while the log was log-other.txt, the new log.txt stays, and goes on", off != on && installed >= 2,
               off + " then " + on + ", " + format("%d refreshes in it: ", installed) + log.substr(0, 200));
    };

    // The log of the time before is kept as "log before.txt", as opening the app again lost the log of whatever had gone wrong: once, when
    // the app opens, replacing an older one, and a report has the end of it. Turning Keep a log off and on doesn't take this time's log for
    // it, and the system turning the rename down leaves one log, as before.
    auto logKeptBefore = [&] {
        std::string logHere = root + "/data/log.txt", beforeHere = root + "/data/log before.txt";
        auto rawText = [](const std::string& path) {
            std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
            if (!file)
                return std::string("(not there)");
            return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        };
        auto console = freshConsole();
        std::filesystem::remove(std::filesystem::u8path(beforeHere));
        std::filesystem::remove(std::filesystem::u8path(logHere));
        {
            // No log at all before: nothing is made for it.
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            report("with no log before, no log before.txt is made", !std::filesystem::exists(std::filesystem::u8path(beforeHere)));
        }
        writeText(logHere, "The run where it went wrong\n");
        writeText(beforeHere, "An older run\n");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            std::string before = rawText(beforeHere), now = rawText(logHere);
            report("the last log is kept as log before.txt when the app opens, over an older one", before == "The run where it went wrong\n", before.substr(0, 100));
            report("and this time's log is a new log.txt", now.find("The run where it went wrong") == std::string::npos && now.find("games installed, ") != std::string::npos,
                   now.substr(0, 200));
            goToOption(person, app, "Keep a log");
            person.press(ButtonA);
            person.settle();
            person.press(ButtonA);
            person.settle();
            while (app.snapshot().screen != "Main")
                person.press(ButtonB);
            person.settle();
            before = rawText(beforeHere);
            report("turning Keep a log off and on keeps log before.txt as it was", before == "The run where it went wrong\n", before.substr(0, 100));
            // Saved, as Report a problem does where nothing goes online.
            sys::removeFile(root + "/data/report.txt");
            chooseInMenu(person, app, "Report a problem");
            if (app.snapshot().dialog == "Save this report?")
                person.press(ButtonA);
            person.settle();
            if (app.snapshot().dialog == "Report saved")
                person.press(ButtonA);
            person.settle();
            std::string text = rawText(root + "/data/report.txt");
            size_t at = text.find("== The end of the log of the time before");
            report("a report has the end of the log before", at != std::string::npos && text.find("The run where it went wrong", at) != std::string::npos,
                   at == std::string::npos ? std::string("no such part") : text.substr(at, 200));
        }
        // The system turning the rename down: the app goes on, with the one log, and says why.
        writeText(logHere, "Another run\n");
        _putenv_s("HBP_TEST_REFUSE", ("!" + beforeHere).c_str());
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            _putenv_s("HBP_TEST_REFUSE", "");
            person.waitFor([] { return false; }, 1.2);
            std::string now = rawText(logHere);
            report("the rename turned down, the app goes on with one log, which says so",
                   now.find("Couldn't keep the last log as log before.txt") != std::string::npos && now.find("games installed, ") != std::string::npos, now.substr(0, 300));
        }
        _putenv_s("HBP_TEST_REFUSE", "");
        // The card turning down whether the last log is there, which never means it's missing: it's kept all the same.
        writeText(logHere, "A run the card wouldn't answer about\n");
        writeText(beforeHere, "An older run\n");
        _putenv_s("HBP_TEST_REFUSE", logHere.c_str());
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            _putenv_s("HBP_TEST_REFUSE", "");
            std::string before = rawText(beforeHere);
            report("a last log the card won't answer about is kept all the same", before == "A run the card wouldn't answer about\n", before.substr(0, 100));
        }
        _putenv_s("HBP_TEST_REFUSE", "");
    };

    // A console that runs from emuMMC is told nothing before a job (the owner, 2026-11-24, after a note was tried): Help says it instead.
    auto emummcNote = [&] {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        platform.emummc = true;
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        if (app.snapshot().tickHint == "Tick all")
            person.press(ButtonY);
        person.press(ButtonX);
        person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
        auto s = app.snapshot();
        report("on emuMMC the question before a job is the usual one, with no note first", s.dialog.rfind("Compress", 0) == 0, s.dialog + ": " + s.dialogText);
        person.press(ButtonB);
        person.settle();
        bool said = false;
        for (size_t i = 0; i < app::HelpTopicCount; i++) {
            std::string topic = app::HelpTopics[i].text;
            said = said || (topic.find("emuMMC") != std::string::npos && topic.find("Hekate") != std::string::npos);
        }
        report("and Help says that with emuMMC the console's memory is on the SD card, and to back it up with Hekate", said);
    };

    // A job that would leave less than 2% of the card free says first that it's nearly full: Not now starts nothing, and Go on anyway goes
    // on keeping 64 MB free, for that job only. One that doesn't fit even then gets no way past it (the owner, 2026-11-24).
    auto nearlyFull = [&] {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        if (app.snapshot().tickHint == "Tick all")
            person.press(ButtonY);
        person.settle();
        // The most any one ticked game can take while it's made, as the room plan has it.
        i64 most = 0;
        for (auto& row : app.snapshot().all) {
            if (row.tab == 0 && row.ticked)
                most = std::max(most, row.hasEstimate ? row.afterBytes + row.marginBytes : row.nowBytes + row.nowBytes / 100);
        }
        report("there are ticked games to try it with", most > 0);
        std::map<u64, i64> before;
        for (u64 id : console->listApplications())
            before[id] = console->describe(id).totalBytes();
        auto unchanged = [&] {
            for (auto& [id, bytes] : before)
                if (console->describe(id).totalBytes() != bytes)
                    return false;
            return true;
        };

        // Room keeping 64 MB, not 2% of the 64 GB pretend card.
        console->setFree(Storage::Sd, most + RoomToKeep + (32LL << 20));
        person.press(ButtonX);
        person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
        auto s = app.snapshot();
        report("it says first that the SD card is nearly full, how much stays free, and that going on keeps 64 MB",
               s.dialog == "The SD card is nearly full" && s.dialogText.find("(2% of it) would be left free on the SD card") != std::string::npos &&
                   s.dialogText.find("Going on still keeps " + formatSize(RoomToKeep) + " free") != std::string::npos,
               s.dialog + ": " + s.dialogText);
        person.shot("nearly_full");
        person.press(ButtonA);
        person.settle();
        s = app.snapshot();
        report("Not now, the main choice, starts nothing", s.dialog.empty() && s.screen == "Main" && unchanged(), s.dialog + " " + s.screen);

        person.press(ButtonX);
        person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
        report("asked again, it says it again", app.snapshot().dialog == "The SD card is nearly full", app.snapshot().dialog);
        person.press(ButtonRight);
        person.press(ButtonA);
        person.settle();
        s = app.snapshot();
        report("Go on anyway leads to the usual question, with nothing left out", s.dialog.rfind("Compress", 0) == 0 && s.dialogText.find("left out") == std::string::npos,
               s.dialog + ": " + s.dialogText);
        person.press(ButtonA);
        person.waitUntilIdle();
        s = app.snapshot();
        report("and the job runs to the end", s.screen == "Results" && s.resultsTitle == "Finished", s.screen + " " + s.resultsTitle + " " + s.resultsDetail);
        report("keeping at least 64 MB free all the way", console->lowestFree(Storage::Sd) >= RoomToKeep, formatSize(console->lowestFree(Storage::Sd)));
        report("and the next job goes by 2% again", !keepingTheLeast.load());
        report("and so does what any other job asks", roomToKeepOn(64LL << 30) == (64LL << 30) / 50);
        person.press(ButtonA);
        person.waitUntilIdle();

        // Without even 64 MB to spare there's no going on.
        auto tight = freshConsole();
        HostPlatform platform2(root, keys, tight.get());
        App app2(platform2);
        app2.start();
        Person person2(app2, shots);
        person2.waitUntilIdle();
        if (app2.snapshot().tickHint == "Tick all")
            person2.press(ButtonY);
        person2.settle();
        tight->setFree(Storage::Sd, most + (32LL << 20));
        person2.press(ButtonX);
        person2.waitFor([&] { return !app2.snapshot().dialog.empty(); }, 30);
        report("one that wouldn't fit keeping 64 MB says there isn't enough room, with no way past it", app2.snapshot().dialog == "There isn't enough room",
               app2.snapshot().dialog + ": " + app2.snapshot().dialogText);
        person2.press(ButtonA);
        tight->setFree(Storage::Sd, -1);

        // A game not analyzed yet counts as its size and 1% more, as a copy of one with nothing compressed in it stores what doesn't shrink
        // as it is, and what's said names that figure, so the sum can be checked (the owner, 2026-11-25). Its first look is held back.
        _putenv_s("HBP_TEST_SLOW_LOOK", "600000");
        {
            auto held = freshConsole();
            HostPlatform platform3(root, keys, held.get());
            App app3(platform3);
            app3.start();
            Person person3(app3, shots);
            person3.waitFor([&] {
                for (auto& row : app3.snapshot().all)
                    if (row.tab == 0 && !row.blocked)
                        return true;
                return false;
            }, 60);
            person3.settle();
            if (app3.snapshot().tickHint == "Tick all")
                person3.press(ButtonY);
            person3.settle();
            i64 counted = 0;
            bool analyzed = false;
            for (auto& row : app3.snapshot().all) {
                if (row.tab != 0 || !row.ticked || row.blocked)
                    continue;
                analyzed = analyzed || row.hasEstimate;
                counted = std::max(counted, row.nowBytes + row.nowBytes / 100);
            }
            report("with first looks held back, the ticked games aren't analyzed yet", counted > 0 && !analyzed, formatSize(counted));
            held->setFree(Storage::Sd, 32LL << 20);
            person3.press(ButtonX);
            person3.waitFor([&] { return !app3.snapshot().dialog.empty(); }, 30);
            auto s3 = app3.snapshot();
            i64 missing = counted + roomToKeepOn(64LL << 30) - (32LL << 20);
            report("not analyzed yet, its copy counts as its size and 1% more, which is said, with what more needs to be free adding up to it",
                   s3.dialog == "There isn't enough room" && s3.dialogText.find("counted at up to " + formatSize(counted)) != std::string::npos &&
                       s3.dialogText.find(formatSize(missing) + " more needs to be free") != std::string::npos &&
                       s3.dialogText.find("Try again once it's analyzed") != std::string::npos,
                   s3.dialog + ": " + s3.dialogText);
            person3.shot("room_not_analyzed");
            person3.press(ButtonA);
            person3.settle();
        }
        _putenv_s("HBP_TEST_SLOW_LOOK", "");
        startOver(root);
    };

    // Check the SD card's check itself, on pretend cards: a good one, fake ones of both kinds, failing parts, one that stops taking writes,
    // turned-down requests, a damaged file system, too little room, being stopped, and a 2 TB card.
    auto cardCheckCore = [&] {
        // A pretend card: its files laid end to end from where what's on it ends, as a fresh card's are. What each block holds is kept as
        // the pattern written there, so even a 2 TB card takes little memory.
        struct Pretend : CardCheckFiles {
            enum class Kind { Good, Wraps, Loses, BadBlock, StopsTaking, Refuses, Damaged };
            Kind kind = Kind::Good;
            i64 block, used, real;
            i64 bad = -1, stopAt = -1;
            std::map<i64, std::pair<i64, u64>> held;
            std::map<int, i64> fileAt;
            i64 next = 0, writes = 0, overWhatWasThere = 0;
            Pretend(Kind kind, i64 block, i64 used, i64 real) : kind(kind), block(block), used(used), real(real), next(used / block) {}
            // Where a block really goes: past its real end, a card that wraps puts it back at the start.
            i64 where(i64 at) const { return kind == Kind::Wraps ? at % (real / block) : at; }
            void create(int file, i64 size) override {
                if (kind == Kind::Refuses)
                    throw ToolError("Couldn't create 'test.bin' (2001-0106)");
                fileAt[file] = next;
                next += (size + block - 1) / block;
            }
            void write(int file, i64 at, const u8* data, size_t size) override {
                i64 place = fileAt[file] + at / block;
                if (kind == Kind::Damaged && file == 2)
                    throw DamagedFileSystem("Couldn't write 'test.bin' (2002-4685)");
                if (kind == Kind::StopsTaking && place >= stopAt)
                    throw ToolError("Couldn't write 'test.bin' (2002-3005)");
                writes++;
                if (kind == Kind::Loses && place >= real / block)
                    return;
                i64 to = where(place);
                if (to < used / block)
                    overWhatWasThere++;
                u64 pattern = 0, seed = 0;
                memcpy(&pattern, data + 8, 8);
                memcpy(&seed, data + 16, 8);
                held[to] = {(i64)pattern, seed};
            }
            void close(int) override {}
            void read(int file, i64 at, u8* data, size_t size) override {
                i64 place = fileAt[file] + at / block;
                auto found = held.find(where(place));
                if ((kind == Kind::Loses && place >= real / block) || place == bad || found == held.end()) {
                    memset(data, 0, size);
                    return;
                }
                cardCheckPattern(found->second.first, found->second.second, data, size);
            }
        };
        // Small pieces: 4 KB blocks in 64 KB files, 16 KB kept free.
        CardCheckSizes pieces;
        pieces.block = 4096;
        pieces.file = 64 << 10;
        pieces.keep = 16 << 10;
        const i64 Mb = 1 << 20;
        double clock = 0;
        auto now = [&] { return clock += 0.001; };
        auto run = [&](Pretend& card, i64 free, std::function<bool()> stop = nullptr) {
            return checkCard(card, free, card.used, 0x1234567890ULL, stop, nullptr, now, pieces);
        };

        {
            Pretend card(Pretend::Kind::Good, pieces.block, 1 * Mb, 5 * Mb);
            CardCheckResult r = run(card, 4 * Mb);
            CardCheckPlan plan = planCardCheck(4 * Mb, pieces);
            report("a good card is good", r.kind == CardCheckResult::Kind::Good, r.detail);
            report("having written the first file whole and the first block of every other", r.written == plan.written && plan.written == pieces.file + (plan.files - 1) * pieces.block &&
                   plan.files == (int)((4 * Mb - pieces.keep + pieces.file - 1) / pieces.file),
                   format("%lld of %lld written, %d files", (long long)r.written, (long long)plan.written, plan.files));
            report("reaching all the free space but what's kept", r.tested == 4 * Mb - pieces.keep, formatSize(r.tested));
            report("and what was on the card is untouched", card.overWhatWasThere == 0);
            report("with both speeds", r.writeRate > 0 && r.readRate > 0);
        }
        {
            // 2 MB really there, 1 MB used, and 4 MB more said to be free.
            Pretend card(Pretend::Kind::Wraps, pieces.block, 1 * Mb, 2 * Mb);
            CardCheckResult r = run(card, 4 * Mb);
            report("a fake card that wraps round is found to be fake", r.kind == CardCheckResult::Kind::Fake, r.detail);
            report("and how much it really holds", r.realBytes == 2 * Mb, formatSize(r.realBytes));
            // Writing past its end lands on what's at its start before it reaches the first test file: a block for every file's step through
            // what was on it, which is the risk the question says.
            i64 steps = card.used / pieces.file;
            report("it stops writing as soon as the first test file shows it", card.writes <= pieces.file / pieces.block + (2 * Mb - card.used) / pieces.file + steps + 1,
                   format("%lld writes", (long long)card.writes));
            report("having written over at most a block a step of what was on it", card.overWhatWasThere <= steps + 1, format("%lld blocks", (long long)card.overWhatWasThere));
        }
        {
            Pretend card(Pretend::Kind::Loses, pieces.block, 1 * Mb, 2 * Mb);
            CardCheckResult r = run(card, 4 * Mb);
            report("a fake card that loses what's past its end is found to be fake", r.kind == CardCheckResult::Kind::Fake && r.realBytes == 2 * Mb,
                   r.detail + "; " + formatSize(r.realBytes));
            report("and it stops writing there", card.writes <= pieces.file / pieces.block + (2 * Mb - card.used) / pieces.file + 1, format("%lld writes", (long long)card.writes));
        }
        {
            Pretend card(Pretend::Kind::BadBlock, pieces.block, 1 * Mb, 5 * Mb);
            card.bad = card.used / pieces.block + 5;
            CardCheckResult r = run(card, 4 * Mb);
            report("a block that comes back different is a part that fails", r.kind == CardCheckResult::Kind::Failing && r.badBytes == pieces.block && r.at == 5 * pieces.block,
                   r.detail);
        }
        {
            Pretend card(Pretend::Kind::StopsTaking, pieces.block, 1 * Mb, 5 * Mb);
            card.stopAt = card.used / pieces.block + 30 * (pieces.file / pieces.block);
            CardCheckResult r = run(card, 4 * Mb);
            report("a card that stops taking writes says where", r.kind == CardCheckResult::Kind::StoppedTakingWrites && r.at == 30 * pieces.file, r.detail + "; " + formatSize(r.at));
        }
        {
            Pretend card(Pretend::Kind::Refuses, pieces.block, 1 * Mb, 5 * Mb);
            CardCheckResult r = run(card, 4 * Mb);
            report("requests turned down again and again are never said to be the card's fault", r.kind == CardCheckResult::Kind::Refused, r.detail);
        }
        {
            Pretend card(Pretend::Kind::Damaged, pieces.block, 1 * Mb, 5 * Mb);
            CardCheckResult r = run(card, 4 * Mb);
            report("a damaged file system stops it there, as failing", r.kind == CardCheckResult::Kind::Failing && r.badBytes == 0 && card.writes <= pieces.file / pieces.block + 1,
                   r.detail);
        }
        {
            Pretend card(Pretend::Kind::Good, pieces.block, 1 * Mb, 5 * Mb);
            CardCheckResult r = run(card, pieces.file + pieces.keep - 1);
            report("without room for the first file and what's kept, nothing is written", r.kind == CardCheckResult::Kind::TooFull && card.writes == 0, r.detail);
            r = run(card, pieces.file + pieces.keep);
            report("with exactly that, it goes", r.kind == CardCheckResult::Kind::Good && card.writes > 0, r.detail);
        }
        {
            Pretend card(Pretend::Kind::Good, pieces.block, 1 * Mb, 5 * Mb);
            int asked = 0;
            CardCheckResult r = run(card, 4 * Mb, [&] { return ++asked > 40; });
            report("stopped part of the way, it says so", r.kind == CardCheckResult::Kind::Stopped, r.detail);
        }
        {
            // A 2 TB card with 100 GB on it, at the real sizes: about 1 GB and 1 MB for each GB free.
            const i64 Gb = 1LL << 30;
            Pretend card(Pretend::Kind::Good, 1 << 20, 100 * Gb, 2048 * Gb);
            CardCheckSizes real;
            CardCheckPlan plan = planCardCheck(1948 * Gb, real);
            CardCheckResult r = checkCard(card, 1948 * Gb, card.used, 99, nullptr, nullptr, now, real);
            report("a 2 TB card is checked in about 1,950 files", r.kind == CardCheckResult::Kind::Good && plan.files >= 1940 && plan.files <= 1950, format("%d files", plan.files));
            report("writing about 1 GB and 1 MB for each GB free", r.written == Gb + (i64)(plan.files - 1) * (1 << 20), formatSize(r.written));
            report("in a few minutes, as the question says", plan.seconds > 60 && plan.seconds < 15 * 60, format("%.0f s", plan.seconds));
        }
    };

    // Check the SD card in the app: the question, a good card, too little room, being stopped, the test files always gone afterwards, and
    // those a power cut left behind gone when the app opens.
    auto cardCheckApp = [&] {
        std::string folder = root + "/data/card check";
        auto setFor = [](const char* name, const std::string& value) { _putenv_s(name, value.c_str()); };
        setFor("HBP_TEST_CARD_FILE", "65536");
        setFor("HBP_TEST_CARD_TOTAL", std::to_string(64LL << 30));
        setFor("HBP_TEST_CARD_FREE", std::to_string(2LL << 20));
        auto console = freshConsole();
        sys::makeDirectories(folder);
        writeText(folder + "/test 00001.bin", "left by a power cut");
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        report("test files a power cut left behind are gone when the app opens", !sys::exists(folder));

        chooseInMenu(person, app, "Check the SD card");
        person.settle();
        auto s = app.snapshot();
        report("Check the SD card says what it does, how long and how much it writes, and what it can do to a fake card",
               s.dialog == "Check the SD card" && s.dialogText.find("fake card") != std::string::npos && s.dialogText.find("It writes about") != std::string::npos &&
                   s.dialogText.find("Back it up on a PC first") != std::string::npos,
               s.dialog + ": " + s.dialogText);
        person.shot("card_check_question");
        person.press(ButtonB);
        person.settle();
        report("Not now writes nothing", app.snapshot().dialog.empty() && !sys::exists(folder));

        chooseInMenu(person, app, "Check the SD card");
        person.settle();
        person.press(ButtonA);
        person.waitUntilIdle();
        s = app.snapshot();
        report("Start checks the card, and a good one says so with its speeds", s.screen == "Results" && s.resultsTitle == "The card is good" &&
                   s.resultsDetail.find("It holds what it says.") == 0 && s.resultsDetail.find("MB/s") != std::string::npos,
               s.screen + " " + s.resultsTitle + ": " + s.resultsDetail);
        person.shot("card_check_good");
        report("and every test file is gone", !sys::exists(folder));
        person.press(ButtonA);
        person.settle();

        setFor("HBP_TEST_CARD_FREE", std::to_string(64 << 10));
        chooseInMenu(person, app, "Check the SD card");
        person.settle();
        s = app.snapshot();
        report("with too little free it says how much it needs, and writes nothing", s.dialog == "Not enough free space to check" && !sys::exists(folder), s.dialog + ": " + s.dialogText);
        person.press(ButtonA);
        person.settle();

        setFor("HBP_TEST_CARD_FREE", "-1");
        chooseInMenu(person, app, "Check the SD card");
        person.settle();
        s = app.snapshot();
        report("a card that won't say what's free is told so, and nothing is written", s.dialog == "The SD card won't say how much is free" && !sys::exists(folder),
               s.dialog + ": " + s.dialogText);
        person.press(ButtonA);
        person.settle();

        // Big enough to be stopped part of the way.
        setFor("HBP_TEST_CARD_FREE", std::to_string(1LL << 30));
        chooseInMenu(person, app, "Check the SD card");
        person.settle();
        person.press(ButtonA);
        person.waitFor([&] { return app.snapshot().screen == "Job"; }, 30);
        person.shot("card_check_running");
        person.press(ButtonB);
        person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 10);
        report("B asks whether to stop, saying the test files go", app.snapshot().dialog == "Stop checking?", app.snapshot().dialog);
        person.press(ButtonRight);
        person.press(ButtonA);
        person.waitUntilIdle();
        s = app.snapshot();
        report("stopped, it says nothing was left on the card", s.resultsTitle == "Stopped" && s.resultsDetail == "Nothing was left on the card.", s.resultsTitle + ": " + s.resultsDetail);
        report("and it wasn't", !sys::exists(folder));
        person.press(ButtonA);
        person.settle();

        // The card turning a test file down again and again: never the card's fault.
        setFor("HBP_TEST_CARD_FREE", std::to_string(2LL << 20));
        setFor("HBP_TEST_REFUSE", "!" + folder + "/test 00003.bin");
        chooseInMenu(person, app, "Check the SD card");
        person.settle();
        person.press(ButtonA);
        person.waitUntilIdle();
        s = app.snapshot();
        report("a request the console keeps turning down isn't said to be the card's fault", s.resultsTitle == "The check couldn't finish" &&
                   s.resultsAdvice.find("Nothing points to the card") == 0,
               s.resultsTitle + ": " + s.resultsDetail + " " + s.resultsAdvice);
        setFor("HBP_TEST_REFUSE", "");
        report("and its test files are gone too", !sys::exists(folder));
        person.press(ButtonA);
        person.settle();
        for (const char* name : {"HBP_TEST_CARD_FILE", "HBP_TEST_CARD_TOTAL", "HBP_TEST_CARD_FREE"})
            setFor(name, "");
        startOver(root);
    };

    // The list says what went wrong in a few plain words, worked out from the failure, which is in its details. Fed with failures as
    // testers' logs and these tests have had them.
    auto plainReasons = [&] {
        const std::pair<const char*, const char*> seen[] = {
            {"f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0x12e0000. The file is damaged. Dump or download it again, "
             "and check that an update is for this game's version.", "Damaged: dump or download it again."},
            {"Couldn't create 'sdmc:/config/hacBrewPackLZ/analysis.txt' (2001-0123)", "The SD card stopped answering. Open the app again."},
            {"Couldn't create 'sdmc:/switch/hacBrewPackLZ/journal/journal.new' (2001-0106)", "The SD card was busy. Try again."},
            {"Couldn't write 'sdmc:/hacBrewPackLZ/x.nsp' (2002-4517). The system says the file system it was writing to is damaged, so nothing more "
             "was written. Back up the SD card on a PC, check it there, and test it with H2testw or F3 before using it again.",
             "The SD card's file system is damaged. Check it on a PC."},
            {"What was written to the SD card doesn't read back the same (0123abcd). The card may be failing", "The SD card may be failing. Check it on a PC."},
            {"Couldn't read 'data/a.bin' of the new copy (2002-4508). What was just written came back damaged, so nothing more was written. Back up the "
             "SD card on a PC, check it there, and test it with H2testw or F3 before using it again.", "The SD card may be failing. Check it on a PC."},
            {"The new copy reads data/a.bin differently from the original, so the original stays", "The new copy didn't come out right, so the original stays."},
            {"'Game.nsp' isn't a readable NCA3. Your keys file may not be this console's, or may be damaged: dump it again with Lockpick_RCM.",
             "Your keys can't open this game."},
            {"key_area_key_application_10 is not in your keys file. Update the console's system version, then dump your keys again with Lockpick_RCM.",
             "Your keys are too old for this game."},
            {"0100A00019C1A000 needs a title key, and its ticket isn't there", "This game's ticket is missing."},
            {"8d5340a7ab803fef0a84f3cb8da468fb.nca section 1: hash check failed at offset 0x20c96c000. The file is damaged, or this update doesn't belong "
             "to this base game. If the game was compressed with an earlier update in it before version 1.5, or its developer compressed it, the "
             "original game is needed for this update.", "Damaged, or the update is for a different copy: check both."},
            // Which of the two it is, where an update laid over its game fails its hash check (NcaFile::whyMismatch).
            {"f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0x18c000. The game's data there doesn't match its own hashes, "
             "so the game is damaged. Dump or download the game again.", "The game is damaged: dump or download it again."},
            {"f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0x1344000. The update's own data there doesn't match its "
             "hashes, so the update is damaged. Download the update again.", "The update is damaged: download it again."},
            // An update whose table leaves part of its section out.
            {"f110b369185b0cf03a501931939e5dd1.nca: offset 0x0 isn't covered by the update's table", "The update is damaged: download it again."},
            {"f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0xd4000. The game's data there is whole, but this update was "
             "made for a different copy of the game. This one is v65536, not the original. Give the original game, or the earlier update's file too.",
             "The update is for a different copy of the game: use the original game."},
            {"f110b369185b0cf03a501931939e5dd1.nca section 1: hash check failed at offset 0xd4000. The game's data there is whole, but this update was "
             "made for a different copy of the game. This one is the original. Get the update made for this one.",
             "The update is for a different copy of the game: get the update for this one."},
            // A game smaller than the one the update was made for.
            {"f110b369185b0cf03a501931939e5dd1.nca section 1: this update reads the game's data up to 0x2eec30, past where it ends, so the update "
             "was made for a different copy of the game. This one is v65536, not the original",
             "The update is for a different copy of the game: use the original game."},
            {"This update can't be added to the game that's installed. The game's data there is whole, but this update was made for a different copy "
             "of the game. This one is the original", "The update is for a different copy of the game: get the update for this one."},
            {"Program: the update needs a part of the original game that the cut-down game doesn't have", "Needs the original game: put its file on the SD card."},
            {"Program: the update needs a part of the original game that the compressed game doesn't have", "Needs the original game: put its file on the SD card."},
            {"Program: the update needs a part of the original game that the repacked game doesn't have", "Needs the original game: put its file on the SD card."},
            // An update that can't be made part of an installed game (checkUpdateFits), as it says it now.
            {"This compressed game has update v65536 in it already, so it doesn't have all of the original game the new update needs, and the game "
             "won't start. Remove the new update, and put its file on Game files with update v65536's file or the original game",
             "This update needs the earlier update, or the original game."},
            {"The installed repacked game has update v65536 in it already, so it doesn't have all of the original game this update needs. Put update "
             "v65536's file on Game files too, or the original game", "This update needs the earlier update, or the original game."},
            {"This update needs parts of the original game that the repacked game doesn't have, so the game won't start. Remove the update, and put its "
             "file on Game files with the original game", "Needs the original game: put its file on the SD card."},
            {"This update needs parts of the original game that the compressed game doesn't have, so the game won't start. Remove the update, and put "
             "its file on Game files with the original game", "Needs the original game: put its file on the SD card."},
            {"The repacked game that's installed doesn't have all of the original game this update needs. Put the original game on Game files with it",
             "Needs the original game: put its file on the SD card."},
            {"This update can't be added to the game that's installed: the game is damaged, or the update is for a different copy of it",
             "The game is damaged, or this update is for a different copy."},
            // As errors saved by a version before still say them.
            {"This update can't be added to the game that's installed: the game is damaged, or the update is for another version of it",
             "The game is damaged, or this update is for a different copy."},
            {"Program: the update needs a part of the original game that the compressed copy doesn't have", "Needs the original game: put its file on the SD card."},
            {"This copy has update v65536 in it already, and the new update doesn't fit it by itself, so the game won't start. Remove the new update, "
             "and put its file on Game files with update v65536's file or the original game", "This update needs the earlier update, or the original game."},
            {"This update doesn't fit the compressed copy that's installed. Put the original game on Game files with it", "Needs the original game: put its file on the SD card."},
            {"This update doesn't fit the game that's installed, so it can't be made part of it", "The game is damaged, or this update is for a different copy."},
            {"There isn't enough room on the SD card: this needs 1.20 GB more, and 300.00 MB is free", "There isn't enough free space."},
            {"There isn't enough room on the SD card: the new copy came to more than expected, and 64.00 MB has to stay free there. Nothing was changed",
             "There isn't enough free space."},
            {"Couldn't tell how much room is left on the SD card (2002-3005), so nothing more was written. Nothing was changed",
             "The console didn't say how much room is left. Try again."},
            {"There isn't enough memory for this one here. Hold R while starting a game to open this app with all the memory there is",
             "There isn't enough memory."},
            {"The PC can't be found any more. Is hacbrewpacklz send still running on it?", "The PC it was on stopped sharing it."},
            // A DLC that stops its game's file being made, unless what's wrong is more particular than that.
            {"Its DLC 0100ABCD12341001 in 'dlc.nsp': f110b369185b0cf03a501931939e5dd1.nca section 0: hash check failed at offset 0x150000. The file is "
             "damaged. Dump or download it again, and check that an update is for this game's version.",
             "A DLC is damaged: get it again, or turn off Game and DLC in one file."},
            {"Its DLC 0100ABCD12341001: 0100ABCD12341001 needs a title key, and its ticket isn't there", "This game's ticket is missing."},
            {"Its DLC 0100ABCD12341001 in 'dlc.nsp': Couldn't read 'sdmc:/games/dlc.nsp' (2002-2001)", "The SD card couldn't be reached. Check it's in properly."},
            {"Something unexpected went wrong: bad cast. Please report it, from + and then Help.", "Something went wrong. Its details say what."},
            {"It didn't work for some reason", "Something went wrong. Its details say what."},
            {"Couldn't open 'sdmc:/games/Game.nsp' (2002-0001)", "A file it needed isn't there any more."},
            {"Couldn't delete 'sdmc:/games/Game.nsp' (2002-0007)", "A file it needed was in use. Try again."},
            {"Couldn't write to 'sdmc:/switch/hacBrewPackLZ/x.nsp': the card may be full (2002-0030)", "There isn't enough free space."},
            {"Couldn't mount the new copy (2002-1004)", "This game's ticket is missing."},
            {"Couldn't read 'sdmc:/games/Game.nsp' (2002-2001)", "The SD card couldn't be reached. Check it's in properly."},
            {"Couldn't read the game card's game (2002-2520)", "The game card couldn't be read. Check it's in properly."},
            {"Couldn't open a game's record (2002-3201)", "There isn't enough memory."},
            {"Couldn't write the new copy (2002-3501)", "The console's own storage couldn't be reached. Restart it."},
            {"Couldn't read 'sdmc:/games/Game.nsp' (2002-4687)", "The SD card's file system is damaged. Check it on a PC."},
            {"Couldn't read the installed game (2002-4517)", "Damaged: dump or download it again."},
            {"Couldn't rename 'sdmc:/games/a.nsp' (2002-0002)", "Another file has that name already. Try again."},
            {"This console can't start compressed games yet, so nothing was changed. It needs sigpatches, and system version 12.0.0 or newer. The firmware reads /random.bin differently from what was written, so the original stays", "This console can't start compressed games yet."},
            {"This console can't start compressed games yet, so nothing was changed. It needs sigpatches, and system version 12.0.0 or newer. Couldn't mount the test copy (2002-4604)", "This console can't start compressed games yet."},
            {"This console's firmware won't read compressed games, so nothing was changed. It needs firmware 12.0.0 or newer and sigpatches. Couldn't mount the test copy (2002-4604)", "This console can't start compressed games yet."},
        };
        int wrong = 0;
        std::string first;
        for (auto& failure : seen) {
            std::string said = app::plainReason(failure.first);
            if (said != failure.second) {
                wrong++;
                if (first.empty())
                    first = std::string(failure.first).substr(0, 60) + "... gave " + said;
            }
        }
        report("each failure comes out in the plain words it should", wrong == 0, format("%d wrong, first: ", wrong) + first);
        // A DLC that stops its game's file makes the game one that can't be used when it's damaged, or its keys or its ticket can't open it.
        // The card or a drive not answering, which the system's code says, may go another way next time.
        const std::pair<const char*, bool> dlcFailures[] = {
            {"Its DLC 0100ABCD12341001 in 'dlc.nsp': Program section 0: hash check failed at offset 0x10000. The file is damaged", true},
            {"Its DLC 0100ABCD12341001 in 'dlc.nsp': 0100ABCD12341001 needs a title key, and its ticket isn't there", true},
            {"Its DLC 0100ABCD12341001 in 'dlc.nsp': Couldn't read 'sdmc:/games/dlc.nsp' (2002-2001)", false},
        };
        for (auto& [failure, cant] : dlcFailures)
            report(format("a DLC that stopped its game's file with \"%s\" %s", strstr(failure, ": ") + 2, cant ? "can't be used" : "may go another way"), app::cantBeUsed(failure) == cant);
        // And each fits the line under a game's name, 500 wide at 14.5 as app_draw.cpp draws it, measured with the font that stands in for
        // the console's here. The console's own isn't to be had on the PC, so this is close rather than exact.
        {
            Bytes face = readWhole("C:/Windows/Fonts/segoeui.ttf");
            Font font;
            font.addFace(face.data(), face.size());
            float most = 0;
            std::string widest;
            for (auto& failure : seen) {
                float width = font.measure(failure.second, 14.5f);
                if (width > most) {
                    most = width;
                    widest = failure.second;
                }
            }
            printf("  widest plain reason: %.0f of 500, \"%s\"\n", most, widest.c_str());
            report("each plain reason fits the line under a game's name", font.hasFaces() && most <= 500, format("%.0f wide: ", most) + widest);
        }
        // An error that already says what to do gets nothing more on top; one about a part a compressed or repacked game doesn't have gets what to
        // do, in this wording or the one before.
        std::string saysWhat = "This update needs parts of the original game that the compressed game doesn't have, so the game won't start. Remove the update, "
                               "and put its file on Game files with the original game";
        report("an error that already says what to do gets no next step on top", app::withNextStep(saysWhat) == saysWhat, app::withNextStep(saysWhat));
        std::string part = "Program: the update needs a part of the original game that the repacked game doesn't have";
        std::string partBefore = "Program: the update needs a part of the original game that the compressed copy doesn't have";
        report("one about a part a compressed or repacked game doesn't have gets what to do, in either wording",
            app::withNextStep(part).find("original game is needed") != std::string::npos && app::withNextStep(partBefore).find("original game is needed") != std::string::npos,
            app::withNextStep(part));
    };

    // On the SD card, game files are found however far down they are, but for the folders games aren't kept in: the system's, hidden ones, and
    // apps' own things deep in switch, which have tests of their own. For a while it went no further than three levels down, outside a folder at
    // the top where game files had been found, which was more than anyone could be expected to know about where to put them.
    // In a function of its own, so the apps in it aren't on the stack for the whole of the test, which they'd overflow.
    auto walkLevels = [&] {
        if (nsps.size() < 4)
            return;
        bool gamesAside = sys::isDirectory(root + "/sd/games");
        if (gamesAside)
            sys::renameFile(root + "/sd/games", root + "/games kept aside");
        if (sys::isDirectory(root + "/output"))
            sys::renameFile(root + "/output", root + "/output kept aside");
        std::string tree = root + "/sd/Emulator";
        sys::removeTree(tree);
        auto put = [&](const std::string& path) {
            sys::makeDirectories(path.substr(0, path.rfind('/')));
            Bytes bytes = readWhole(nsps[2]);
            sys::File out(path, sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        };
        wipeData(root);
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\ncheckwritten=0\n"
                                               "hidecompressed=0\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\n");
        sys::removeTree(root + "/console15");
        SimConsole console(root + "/console15", keyset);
        // The app opened and left to go through everything, then what its log says the walk found and left out.
        auto walk = [&](int& gameFiles, int& leftOut) {
            {
                HostPlatform platform(root, keys, &console);
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                goToTab(person, app, 1);
                person.waitUntilIdle();
            }
            std::string log = readText(root + "/data/log.txt");
            gameFiles = leftOut = -1;
            size_t at = log.rfind("Went through ");
            if (at == std::string::npos)
                return std::string("not in the log");
            std::string line = log.substr(at, log.find('\n', at) - at);
            size_t left = line.find(" left out "), found = line.find(" and found ");
            if (left != std::string::npos)
                leftOut = atoi(line.c_str() + left + 10);
            if (found != std::string::npos)
                gameFiles = atoi(line.c_str() + found + 11);
            return line;
        };
        int none = 0, noneLeft = 0, files = 0, left = 0;
        walk(none, noneLeft);
        put(tree + "/a/b/c/d/Deep Game.nsp");
        std::string said = walk(files, left);
        report("on the card, a game file five folders down, with nothing else in its folder at the top, is found", none >= 0 && files == none + 1 && left == noneLeft,
               format("%d then %d game files, %d then %d left out: ", none, files, noneLeft, left) + said);
        sys::removeTree(tree);
        // Where NSPs are saved, four folders down under a folder at the top with nothing else in it, which is how a copy saved there is found.
        std::string kept = root + "/sd/Kept/a/b/c/out";
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\ncheckwritten=0\n"
                                               "hidecompressed=0\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\nnspfolder=" + kept + "\n");
        put(kept + "/Saved Here [LZ4].nsp");
        said = walk(files, left);
        report("so is one where NSPs are saved, however far down that is", files == none + 1, format("%d then %d game files: ", none, files) + said);
        sys::removeTree(root + "/sd/Kept");
        if (gamesAside)
            sys::renameFile(root + "/games kept aside", root + "/sd/games");
        sys::removeTree(root + "/output");
        if (sys::isDirectory(root + "/output kept aside"))
            sys::renameFile(root + "/output kept aside", root + "/output");
        sys::removeTree(root + "/console15");
        startOver(root);
    };

    // Opened and closed with nothing new worked out, what's been worked out isn't written again. An answer from the version before that waits
    // for its game to come up, or one that wanted keys for a game that isn't there, used to have both copies written each time the app was
    // opened and closed, as loading them counted as a change.
    auto answersKeptAsTheyAre = [&] {
        auto console = freshConsole();
        std::string answers = root + "/data/analysis.txt", backup = root + "/config/analysis.txt";
        auto openAndClose = [&] {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
        };
        // What it works out the first time.
        openAndClose();
        std::string waiting = "4|0100000000000bad|0123456789abcdef|9|65536\t1000000 500000 0 0 0 0 0\n"
                              "5|0100000000000bad|fedcba9876543210|9|65536\tfailed The key area key for generation 0b is not in your keys, it is needed for x.nca\n";
        writeText(answers, waiting + readText(answers));
        auto written = [](const std::string& path) {
            std::error_code error;
            return std::filesystem::last_write_time(std::filesystem::u8path(path), error);
        };
        auto answersBefore = written(answers), backupBefore = written(backup);
        openAndClose();
        std::string log = readText(root + "/data/log.txt");
        size_t saved = log.find("analysis.txt saved");
        bool same = written(answers) == answersBefore && written(backup) == backupBefore;
        report("opened and closed with nothing new worked out, what's been worked out isn't written again", saved == std::string::npos && same,
               (saved == std::string::npos ? std::string("no save in the log") : log.substr(saved, 60)) + (same ? ", both copies as they were" : ", a copy was written"));
        std::string kept = readText(answers);
        report("and the answers waiting for their games are still there", kept.find("4|0100000000000bad|0123456789abcdef|") != std::string::npos &&
                                                                           kept.find("5|0100000000000bad|fedcba9876543210|") != std::string::npos);
        startOver(root);
    };

    // A game asked to be worked out again from Done has no answer, which puts it under To do, and it used to wait there until To do was
    // gone to: what got its first look went by the view on the screen.
    auto analyzedAgainFromDone = [&] {
        auto console = freshConsole();
        // Compressed, and the app opened again, the games are under Done for what they are, as anyone opening it later finds them.
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 0);
            person.waitUntilIdle();
            person.press(ButtonX);
            for (int i = 0; i < 4 && !app.snapshot().dialog.empty(); i++)
                person.press(ButtonA);
            person.waitUntilIdle();
            for (int i = 0; i < 4 && app.snapshot().screen == "Results"; i++)
                person.press(ButtonA);
            person.waitUntilIdle();
        }
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToTab(person, app, 0);
        person.waitUntilIdle();
        for (int i = 0; i < 2 && app.snapshot().views[0] != "Done"; i++)
            person.press(app.snapshot().views[0] == "To do" ? ButtonRight : ButtonLeft);
        App::Snapshot done = app.snapshot();
        report("Installed games shows Done, with a game in it", done.views[0] == "Done" && !done.rows.empty(), done.views[0]);
        if (done.views[0] != "Done" || done.rows.empty()) {
            startOver(root);
            return;
        }
        int at = (int)done.rows.size() - 1;
        std::string name = done.rows[(size_t)at].name;
        for (int i = 0; i < 40 && app.snapshot().focus != at; i++)
            person.press(app.snapshot().focus < at ? ButtonDown : ButtonUp);
        chooseInMenu(person, app, "Analyze this game again");
        person.waitUntilIdle();
        person.shot("real_analyzed_again_from_done");
        App::Snapshot after = app.snapshot();
        const App::FullRow* row = nullptr;
        for (auto& each : after.all) {
            if (each.tab == 0 && each.name == name)
                row = &each;
        }
        report("analyzed again from Done, '" + name + "' is worked out with Done still shown", row && row->hasEstimate, row ? row->state : "not on the list");
        report("and it's back under Done", row && row->visible && after.views[0] == "Done", row ? format("%s, %s", row->visible ? "listed" : "not listed", after.views[0].c_str()) : "");

        // Worked out again a second time, it comes to just what it did the first time, which both copies of what's been worked out already
        // say. (The first time can differ from what the job that compressed it kept, by a few bytes of what it freed.)
        std::string answers = root + "/data/analysis.txt", backup = root + "/config/analysis.txt";
        auto written = [](const std::string& path) {
            std::error_code error;
            return std::filesystem::last_write_time(std::filesystem::u8path(path), error);
        };
        auto answersBefore = written(answers), backupBefore = written(backup);
        std::string textBefore = readText(answers);
        std::string logPath = root + "/data/log.txt";
        size_t logMark = readText(logPath).size();
        App::Snapshot again = app.snapshot();
        for (int i = 0; i < (int)again.rows.size(); i++) {
            if (again.rows[(size_t)i].name == name)
                at = i;
        }
        for (int i = 0; i < 40 && app.snapshot().focus != at; i++)
            person.press(app.snapshot().focus < at ? ButtonDown : ButtonUp);
        chooseInMenu(person, app, "Analyze this game again");
        person.waitUntilIdle();
        bool said = person.waitFor([&] { return readText(logPath).find("analysis.txt not saved: it would come out the same as on the card", logMark) != std::string::npos; }, 5);
        // What it said about working it out and saving, for when it doesn't hold.
        std::string log = readText(logPath), lines;
        for (size_t pos = std::min(logMark, log.size()); pos < log.size();) {
            size_t end = log.find('\n', pos);
            std::string line = log.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
            if (line.find("analysis.txt") != std::string::npos || line.find("Analyzing") != std::string::npos || line.find("Measuring") != std::string::npos)
                lines += "; " + line;
            pos = end == std::string::npos ? log.size() : end + 1;
        }
        bool same = written(answers) == answersBefore && written(backup) == backupBefore && readText(answers) == textBefore;
        report("worked out again the same, what's been worked out isn't written again", same, (written(answers) == answersBefore && written(backup) == backupBefore ? "a copy changed" : "a copy was written") + lines);
        report("and the log says why", said);
        bool listed = false;
        for (auto& each : app.snapshot().all)
            listed = listed || (each.tab == 0 && each.name == name && each.visible && each.hasEstimate);
        report("and it's worked out and under Done again", listed);
        startOver(root);
    };

    // Analyzed again, a game keeps its place until its new answer, and the list stays in order around it. It used to go by name until every
    // game on it had an answer again, which with Thorough analysis on could be a long while (your console, 2026-11-10).
    auto orderKeptWhenAnalyzedAgain = [&] {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToTab(person, app, 0);
        person.waitUntilIdle();
        for (int i = 0; i < 2 && app.snapshot().views[0] != "Everything"; i++)
            person.press(ButtonRight);
        person.waitUntilIdle();
        auto names = [](const App::Snapshot& s) {
            std::vector<std::string> list;
            for (auto& row : s.rows)
                list.push_back(row.name);
            return list;
        };
        auto said = [](const std::vector<std::string>& list) {
            std::string text;
            for (auto& name : list)
                text += (text.empty() ? "" : ", ") + name;
            return text;
        };
        App::Snapshot before = app.snapshot();
        std::vector<std::string> order = names(before), byName = order;
        std::sort(byName.begin(), byName.end(), [](const std::string& a, const std::string& b) { return hbp::app::lessNoCase(a, b); });
        // By name would look the same if the best saving came in the same order, which would prove nothing.
        report("Everything lists the installed games best saving first, not in the order of their names", before.views[0] == "Everything" &&
               order.size() >= 2 && before.sortedBy == "best saving first" && order != byName, before.views[0] + ", " + before.sortedBy + ": " + said(order));
        if (order.size() < 2 || order == byName) {
            startOver(root);
            return;
        }
        int at = (int)order.size() / 2;
        std::string name = order[(size_t)at];
        for (int i = 0; i < 40 && app.snapshot().focus != at; i++)
            person.press(app.snapshot().focus < at ? ButtonDown : ButtonUp);
        _putenv_s("HBP_TEST_SLOW_LOOK", "3000");
        chooseInMenu(person, app, "Analyze this game again");
        bool looking = person.waitFor([&] {
            for (auto& row : app.snapshot().all) {
                if (row.tab == 0 && row.name == name && row.state == "Working")
                    return true;
            }
            return false;
        }, 10);
        App::Snapshot during = app.snapshot();
        person.shot("real_order_kept_analyzing_again");
        report("analyzed again, '" + name + "' keeps its place while it's looked at, and the rest stay in order", looking && names(during) == order,
               (looking ? "" : "not seen being looked at; ") + said(names(during)));
        report("and the list still says it's best saving first", during.sortedBy == "best saving first", during.sortedBy);
        _putenv_s("HBP_TEST_SLOW_LOOK", "");
        person.waitUntilIdle();
        App::Snapshot after = app.snapshot();
        report("with its answer again, the list is as it was", names(after) == order, said(names(after)));
        startOver(root);
    };

    // Every answer in both copies of analysis.txt cut to the thirteen figures 1.5.1 wrote.
    auto answersAs151 = [&] {
        for (const char* where : {"/data/", "/config/"}) {
            std::string text = readText(root + where + "analysis.txt"), cut;
            for (size_t at = 0; at < text.size();) {
                size_t end = text.find('\n', at);
                std::string line = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
                at = end == std::string::npos ? text.size() : end + 1;
                size_t tab = line.find('\t');
                if (tab != std::string::npos) {
                    std::string answer = line.substr(tab + 1);
                    size_t cutAt = 0;
                    for (int field = 0; field < 13 && cutAt != std::string::npos; field++)
                        cutAt = answer.find(' ', cutAt + (field > 0 ? 1 : 0));
                    if (cutAt != std::string::npos && answer[0] >= '0' && answer[0] <= '9')
                        line = line.substr(0, tab + 1) + answer.substr(0, cutAt);
                }
                cut += line + "\n";
            }
            writeText(root + where + "analysis.txt", cut);
        }
    };

    // A compressed game file is analyzed for what making it again saves, whoever made it, unless its mark says it was made as it would be now:
    // by this version's way of storing, for this game, at the level chosen or higher, with the same block size.
    auto compressedFilesAnalyzed = [&] {
        std::string games = root + "/sd/again games", consoleHere = root + "/console_again", logPath = root + "/data/log.txt";
        std::string source = nsps.size() > 2 ? nsps[2] : nsps[0];
        auto clear = [&] {
            sys::removeTree(games);
            sys::makeDirectories(games);
        };
        // A copy of the game as this tool makes it, at that level and block size, saying the version given made it.
        auto makeCopy = [&](const std::string& name, int level, int blockSize, const char* madeBy) {
            _putenv_s("HBP_TEST_MADE_BY", madeBy);
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(source));
            set.group();
            ConvertOptions options;
            options.level = level;
            options.blockSize = blockSize;
            NspOutput nsp(games + "/" + name, (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
            _putenv_s("HBP_TEST_MADE_BY", "");
        };
        auto settings = [&](int level, bool install = false, bool wipe = true) {
            if (wipe)
                wipeData(root);
            sys::removeFile(root + "/config/settings.txt");
            writeText(root + "/data/settings.txt", format("welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=%d\nminimumsaving=0\ncheckwritten=0\n"
                                                          "hidecompressed=0\nmoresettings=1\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\nlevel=%d\nfilesfolder=%s\nnspfolder=%s\n",
                                                          install ? 1 : 0, level, games.c_str(), games.c_str()));
        };
        // The app opened on the list of game files, with what's there worked out, and its log, which each start begins afresh.
        struct Opened {
            App::FullRow row;
            int rows = 0;
            std::string log, details;
        };
        auto open = [&](bool details) {
            Opened seen;
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1) {
                    seen.row = row;
                    seen.rows++;
                }
            }
            if (details && chooseInMenu(person, app, "Details") && person.waitFor([&] { return app.snapshot().insideReady; }, 60)) {
                person.shot("real_compressed_before_details");
                for (auto& line : app.snapshot().details)
                    seen.details += line + "; ";
                person.press(ButtonB);
            }
            seen.log = readText(logPath);
            return seen;
        };
        auto says = [](const Opened& seen) {
            return format("%d rows, %s: estimate %d, compressed %d, to do %d, done %d, ticked %d, \"%s\"", seen.rows, app::fileNameOf(seen.row.mainFile).c_str(), seen.row.hasEstimate,
                          seen.row.alreadyCompressed, seen.row.inToDo, seen.row.inDone, seen.row.ticked, seen.row.second.c_str());
        };
        auto analyzed = [](const Opened& seen) { return seen.log.find("Analyzing ") != std::string::npos; };
        sys::removeTree(consoleHere);

        // Made by an older version at a low level: analyzed, and to do, as made again it comes out smaller. Its row says what to do, and who made
        // it is for the log and Details.
        clear();
        makeCopy("A copy.nsp", 1, 4096, "1.4.3");
        settings(9);
        Opened older = open(true);
        report("a game file compressed by an older version is analyzed and to do", older.rows == 1 && analyzed(older) && older.row.hasEstimate && !older.row.alreadyCompressed &&
               older.row.inToDo && older.row.ticked && startsWith(older.row.second, "Smaller if compressed again"), says(older));
        report("the log says who compressed it before", older.log.find("compressed before, by hacBrewPackLZ 1.4.3") != std::string::npos);
        report("and so do its details", older.details.find("Compressed before: By hacBrewPackLZ 1.4.3 (Smaller if compressed again)") != std::string::npos, older.details);
        // Made again, the new copy sits beside it, and is what the list goes by from then on.
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            for (int i = 0; i < 4 && !app.snapshot().dialog.empty(); i++)
                person.press(ButtonA);
            person.waitUntilIdle();
            for (int i = 0; i < 4 && app.snapshot().screen == "Results"; i++)
                person.press(ButtonA);
            person.waitUntilIdle();
        }
        Opened again = open(false);
        report("made again, the new copy is what the list goes by, done without being read", again.rows == 1 && endsWithNoCase(again.row.mainFile, "[LZ4].nsp") &&
               again.row.alreadyCompressed && again.row.inDone && !analyzed(again), says(again));

        // At the level chosen, there's nothing to gain, which the mark says without anything being read.
        clear();
        makeCopy("LZ Test [0100ABCD12340000][v0][LZ4].nsp", 9, 65536, "");
        settings(9);
        Opened current = open(false);
        report("a file compressed at the chosen level is Done without being read", current.rows == 1 && current.row.alreadyCompressed && current.row.inDone && !analyzed(current) &&
               current.log.find("compressed before") == std::string::npos, says(current));

        // The same copy with a mark that names another game, as an edited one's can: the mark says nothing about this game, which is analyzed.
        clear();
        _putenv_s("HBP_TEST_MARK_FOR", "0100ABCD56780000");
        makeCopy("LZ Test [0100ABCD12340000][v0][LZ4].nsp", 9, 65536, "");
        _putenv_s("HBP_TEST_MARK_FOR", "");
        CopyMark written;
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(games + "/LZ Test [0100ABCD12340000][v0][LZ4].nsp"));
            set.group();
            for (auto& content : set.jobs.at(0).contents) {
                NcaFile& nca = content.primary();
                const NcaFsSection* section = content.type == Cnmt::ContentTypeControl ? nca.section(0) : nullptr;
                if (!section)
                    continue;
                SourcePtr image = nca.openRomFsImage(*section, nullptr, false);
                for (auto& file : RomFsArchive::open(image, "control").files) {
                    if (file.path != CopyMark::FileName)
                        continue;
                    Bytes data((size_t)file.size);
                    image->read(file.offset, data.data(), data.size());
                    CopyMark::parse(data, written);
                }
            }
        }
        settings(9);
        Opened foreign = open(false);
        report("a file whose mark names another game is analyzed", written.titleId == 0x0100ABCD56780000ULL && foreign.rows == 1 && analyzed(foreign) && foreign.row.hasEstimate &&
               !foreign.row.alreadyCompressed, format("the mark names %016llX; ", (unsigned long long)written.titleId) + says(foreign));
        // The level changed on the settings screen, the list is judged again from what's known about the file, and it's analyzed.
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToOption(person, app, "Compression level");
            person.press(ButtonRight);
            person.press(ButtonRight);
            std::string level = optionValue(app, "Compression level");
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            Opened changed;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1) {
                    changed.row = row;
                    changed.rows++;
                }
            }
            changed.log = readText(logPath);
            report("with the level changed to 11 on the settings screen, it's analyzed", level == "11" && changed.rows == 1 && analyzed(changed) && changed.row.hasEstimate &&
                   !changed.row.alreadyCompressed, "level " + level + ", " + says(changed));
        }
        settings(11);
        Opened higher = open(false);
        report("with level 11 chosen it's analyzed", higher.rows == 1 && analyzed(higher) && higher.row.hasEstimate && !higher.row.alreadyCompressed, says(higher));

        // Made at a higher level than the one chosen, it can't come out smaller either.
        clear();
        makeCopy("LZ Test [0100ABCD12340000][v0][LZ4].nsp", 12, 65536, "");
        settings(9);
        Opened twelve = open(false);
        report("a level 12 copy with level 9 chosen is Done without being read", twelve.rows == 1 && twelve.row.alreadyCompressed && twelve.row.inDone && !analyzed(twelve),
               says(twelve));

        // Made by an older version at the level chosen, making it again gains nothing, so it's settled under Done. The line over the list there
        // counts it as compressed, with what it freed, as the PC's Done does.
        clear();
        makeCopy("A copy.nsp", 9, 65536, "1.4.3");
        settings(9);
        {
            SimConsole console(consoleHere, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            for (int i = 0; i < 3 && app.snapshot().views[1] != "Done"; i++)
                person.press(app.snapshot().views[1] == "Everything" ? ButtonLeft : ButtonRight);
            person.settle();
            person.shot("real_older_copy_done");
            Opened settled;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1) {
                    settled.row = row;
                    settled.rows++;
                }
            }
            std::string line = app.snapshot().listTitle;
            report("an older copy that gains nothing made again is under Done, and the line over the list counts it as compressed, with what it freed",
                   settled.rows == 1 && settled.row.inDone && !settled.row.ticked && startsWith(line, "1 game compressed") && line.find("freed in all") != std::string::npos,
                   "\"" + line + "\", " + says(settled));
        }

        // Beside a DLC that isn't compressed, an older copy is analyzed while game files are installed, which copies it across as it is. That
        // answer isn't what saving an NSP of it comes to, so it isn't kept: saving NSPs instead, it's analyzed again.
        if (nsps.size() > 4) {
            clear();
            makeCopy("A copy.nsp", 1, 4096, "1.4.3");
            {
                Bytes bytes = readWhole(nsps[4]);
                sys::File out(games + "/dlc.nsp", sys::File::Mode::Create);
                out.write(0, bytes.data(), bytes.size());
            }
            settings(9, true);
            Opened installing = open(false);
            settings(9, false, false);
            Opened saving = open(false);
            report("analyzed while game files are installed, an older copy beside a DLC is analyzed again when saving NSPs", installing.rows == 1 && analyzed(installing) &&
                   installing.row.hasEstimate && saving.rows == 1 && analyzed(saving) && saving.row.hasEstimate, says(installing) + "; then " + says(saving));
            // What 1.5.1 worked out for it took the older copy as it was, under-stating what making it again saves: it's worked out once more,
            // then remembered.
            answersAs151();
            Opened from151 = open(false);
            Opened after151 = open(false);
            report("an answer 1.5.1 saved for an older copy beside a DLC is worked out once more, then remembered", from151.rows == 1 && analyzed(from151) &&
                   after151.rows == 1 && !analyzed(after151) && after151.row.hasEstimate, says(from151) + "; then " + says(after151));
        } else {
            printf("  skipped: an older copy beside a DLC needs the DLC among the inputs\n");
        }

        sys::removeTree(games);
        sys::removeTree(consoleHere);
        startOver(root);
    };

    // This tool's DLC, compressed already, is left as it is when its game is compressed on the console: made again, it would only be written
    // over with the same bytes.
    auto ownDlcLeft = [&] {
        if (nsps.size() < 5) {
            printf("  skipped: this tool's DLC beside its game needs the game and its DLC among the inputs\n");
            return;
        }
        std::string consoleHere = root + "/console_own_dlc", made = root + "/own dlc";
        sys::removeTree(consoleHere);
        sys::removeTree(made);
        sys::makeDirectories(made);
        wipeData(root);
        std::string dlcCopy = made + "/dlc [LZ4].nsp";
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps[4]));
            set.group();
            NspOutput nsp(dlcCopy, (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(ConvertOptions(), keyset).run(set.jobs.at(0), nsp);
        }
        SimConsole console(consoleHere, keyset);
        console.install({nsps[2], dlcCopy}, Storage::Sd);
        appearance(console);
        // The DLC's contents as they are on the card, and when each was written.
        auto dlcContents = [&] {
            std::map<std::string, std::filesystem::file_time_type> found;
            for (u64 id : console.listApplications()) {
                for (auto& meta : console.describe(id).metas) {
                    if (meta.key.type != Cnmt::MetaAddOnContent)
                        continue;
                    for (auto& content : meta.contents) {
                        std::error_code error;
                        found[content.id.hex()] = std::filesystem::last_write_time(std::filesystem::u8path(console.contentPath(meta.storage, content.id)), error);
                    }
                }
            }
            return found;
        };
        auto before = dlcContents();
        std::string outcome;
        {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 0);
            person.waitUntilIdle();
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            for (int i = 0; i < 4 && !app.snapshot().dialog.empty(); i++)
                person.press(ButtonA);
            person.waitUntilIdle();
            outcome = app.snapshot().resultsTitle;
            for (auto& line : app.snapshot().results)
                outcome += " | " + line;
            for (int i = 0; i < 4 && app.snapshot().screen == "Results"; i++)
                person.press(ButtonA);
            person.waitUntilIdle();
        }
        // Made again, the DLC would come to the same bytes, which the console's copy keeps after writing them all aside.
        std::string log = readText(root + "/data/log.txt");
        bool sameAgain = log.find("Part of the new copy is the same as what was there") != std::string::npos;
        report("compressing a game beside this tool's DLC leaves the DLC as it is", outcome.rfind("Finished |", 0) == 0 && !before.empty() && dlcContents() == before && !sameAgain,
               outcome + format(", %d DLC contents before", (int)before.size()) + (sameAgain ? ", the DLC was made again to the same bytes" : ""));
        std::string problem = console.checkConsistent(keyset);
        report("and everything is whole", problem.empty(), problem);

        sys::removeTree(consoleHere);
        sys::removeTree(made);
        startOver(root);
    };

    // What 1.5.1 saved as already compressed was for any game all compressed, whoever made it. Each is analyzed again once, then remembered.
    auto answersFrom151 = [&] {
        std::string consoleHere = root + "/console_again", logPath = root + "/data/log.txt";
        sys::removeTree(consoleHere);
        wipeData(root);
        SimConsole console(consoleHere, keyset);
        console.install({nsps.size() > 2 ? nsps[2] : nsps[0]}, Storage::Sd);
        appearance(console);
        // Opened, and with Compress pressed, the game X does.
        auto open = [&](bool compress) {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 0);
            person.waitUntilIdle();
            if (compress) {
                person.press(ButtonX);
                person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
                for (int i = 0; i < 4 && !app.snapshot().dialog.empty(); i++)
                    person.press(ButtonA);
                person.waitUntilIdle();
                for (int i = 0; i < 4 && app.snapshot().screen == "Results"; i++)
                    person.press(ButtonA);
                person.waitUntilIdle();
            }
            bool compressed = false;
            for (auto& row : app.snapshot().all)
                compressed = compressed || (row.tab == 0 && row.alreadyCompressed);
            return std::make_pair(compressed, readText(logPath).find("Analyzing ") != std::string::npos);
        };
        open(true);
        answersAs151();
        auto first = open(false);
        report("an analysis saved by 1.5.1 that said already compressed is made again once", first.second && first.first, format("analyzed %d, compressed %d", first.second, first.first));
        auto second = open(false);
        report("and the next time, nothing is read", !second.second && second.first, format("analyzed %d, compressed %d", second.second, second.first));
        sys::removeTree(consoleHere);
        startOver(root);
    };

    // A game asked to be worked out again while another is read in full gets its first look in the middle of it, which waits and goes on
    // from where it was. Giving way, as it used to, the game being read started over.
    auto measuringWaitsForFirstLooks = [&] {
        auto console = freshConsole();
        writeText(root + "/data/settings.txt", readText(root + "/data/settings.txt") + "measureall=1\n");
        _putenv_s("HBP_TEST_SLOW_MEASURE", "4000");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 0);
            bool measuring = person.waitFor([&] {
                App::Snapshot now = app.snapshot();
                return now.measuring && std::any_of(now.all.begin(), now.all.end(), [](auto& row) { return row.tab == 0 && row.state == "Working"; });
            }, 120);
            App::Snapshot s = app.snapshot();
            std::string measured, other;
            int at = -1;
            for (auto& row : s.all) {
                if (row.tab == 0 && row.state == "Working")
                    measured = row.name;
            }
            for (int i = 0; i < (int)s.rows.size() && at < 0; i++) {
                if (s.rows[(size_t)i].name != measured && s.rows[(size_t)i].hasEstimate) {
                    other = s.rows[(size_t)i].name;
                    at = i;
                }
            }
            report("with Thorough analysis a game is read in full, and another on the list has an answer", measuring && !measured.empty() && at >= 0, measured + " / " + other);
            if (measuring && !measured.empty() && at >= 0) {
                std::string logPath = root + "/data/log.txt";
                size_t mark = readText(logPath).size();
                for (int i = 0; i < 40 && app.snapshot().focus != at; i++)
                    person.press(app.snapshot().focus < at ? ButtonDown : ButtonUp);
                // How many the reading has to go through, from what the corner says ("Measuring X, 1 of 2"), and whether the other was read
                // in full already, as then it's to be read again once it's been looked at.
                auto countIn = [](const std::string& line) {
                    size_t of = line.rfind(" of ");
                    return of == std::string::npos ? -1 : atoi(line.c_str() + of + 4);
                };
                bool otherMeasured = false;
                for (auto& row : app.snapshot().all) {
                    if (row.tab == 0 && row.name == other)
                        otherMeasured = row.measured;
                }
                int countBefore = countIn(app.snapshot().analysisLine);
                _putenv_s("HBP_TEST_SLOW_LOOK", "2000");
                chooseInMenu(person, app, "Analyze this game again");
                // While its first look is taken in the middle of the reading, the corner goes on showing the reading, rather than flicking to
                // a look that takes a second (your console, 2026-11-10), and the game itself says it's being looked at.
                bool lookSeen = person.waitFor([&] {
                    for (auto& row : app.snapshot().all) {
                        if (row.tab == 0 && row.name == other && row.state == "Working")
                            return true;
                    }
                    return false;
                }, 10);
                std::string during = app.snapshot().analysisLine;
                person.shot("real_corner_while_looking");
                report("while '" + other + "' gets its first look, the corner still says '" + measured + "' is being measured",
                       lookSeen && startsWith(during, "Measuring " + measured + ","), during);
                _putenv_s("HBP_TEST_SLOW_LOOK", "");
                // Then it joins the reading, right after the game being read, and the count says so: it used to say 1 of 1 while it waited.
                bool goneOn = person.waitFor([&] { return readText(logPath).find("Measuring " + measured + " goes on", mark) != std::string::npos; }, 15);
                std::string after = app.snapshot().analysisLine;
                report("and once it's been looked at, the count takes it in", goneOn && countBefore > 0 && countIn(after) == countBefore + (otherMeasured ? 1 : 0),
                       format("%d before, %s after", countBefore, after.c_str()) + (otherMeasured ? ", measured before" : ", not measured yet"));
                person.waitUntilIdle();
                person.waitFor([&] { return readText(logPath).find(measured + " took", mark) != std::string::npos; }, 10);
                std::string log = readText(logPath);
                log = log.substr(std::min(mark, log.size()));
                size_t waits = log.find("Measuring " + measured + " waits for a first look"), looked = log.find("Analyzing " + other),
                       goesOn = log.find("Measuring " + measured + " goes on"), took = log.find(measured + " took");
                // Started over, it would say it stopped, and that it's measuring it again.
                bool again = log.find("Stopped measuring") != std::string::npos || log.find("] Measuring " + measured + "\n") != std::string::npos ||
                             log.find("] Measuring " + measured + "\r") != std::string::npos;
                std::string said;
                for (size_t pos = 0; pos < log.size();) {
                    size_t end = log.find('\n', pos);
                    std::string line = log.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
                    if (line.find("Measuring") != std::string::npos || line.find("Analyzing") != std::string::npos || line.find(" took") != std::string::npos)
                        said += "; " + line;
                    pos = end == std::string::npos ? log.size() : end + 1;
                }
                report("'" + other + "' analyzed again while '" + measured + "' is read in full gets its first look in the middle of it",
                       waits != std::string::npos && looked != std::string::npos && goesOn != std::string::npos && took != std::string::npos && waits < looked &&
                           looked < goesOn && goesOn < took,
                       said);
                report("and '" + measured + "' goes on from where it was, rather than starting over", !again && took != std::string::npos, said);
                // What was asked for goes first: the game looked at is read in full next.
                size_t next = took == std::string::npos ? std::string::npos : log.find("] Measuring ", took);
                std::string nextLine = next == std::string::npos ? "" : log.substr(next + 2, log.find('\n', next) - next - 2);
                report("and '" + other + "' is read in full right after it", startsWith(nextLine, "Measuring " + other), nextLine + said);
                bool both = true;
                for (auto& row : app.snapshot().all) {
                    if (row.tab == 0 && (row.name == measured || row.name == other))
                        both = both && row.hasEstimate;
                }
                report("and both have their answers", both);
            }
        }
        _putenv_s("HBP_TEST_SLOW_MEASURE", "");
        startOver(root);
    };

    // A game read in full already, analyzed again while another is read in full, joins that reading right after it, and the count in the
    // corner takes it in. It used to wait for a reading of its own, the corner saying 1 of 1 meanwhile (your console, 2026-11-10).
    auto analyzedAgainJoinsTheReading = [&] {
        auto console = freshConsole();
        writeText(root + "/data/settings.txt", readText(root + "/data/settings.txt") + "measureall=1\n");
        _putenv_s("HBP_TEST_SLOW_MEASURE", "4000");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 0);
            // One game read in full already, and another being read.
            std::string done, measured;
            bool ready = person.waitFor([&] {
                App::Snapshot now = app.snapshot();
                done.clear();
                measured.clear();
                for (auto& row : now.all) {
                    if (row.tab != 0)
                        continue;
                    if (row.measured && row.state != "Working")
                        done = row.name;
                    if (row.state == "Working" && now.measuring)
                        measured = row.name;
                }
                return !done.empty() && !measured.empty();
            }, 180);
            App::Snapshot s = app.snapshot();
            report("with Thorough analysis one game is read in full already and another is being read", ready, done + " / " + measured);
            if (ready) {
                auto countIn = [](const std::string& line) {
                    size_t of = line.rfind(" of ");
                    return of == std::string::npos ? -1 : atoi(line.c_str() + of + 4);
                };
                int countBefore = countIn(s.analysisLine);
                int at = -1;
                for (int i = 0; i < (int)s.rows.size(); i++) {
                    if (s.rows[(size_t)i].name == done)
                        at = i;
                }
                for (int i = 0; i < 40 && at >= 0 && app.snapshot().focus != at; i++)
                    person.press(app.snapshot().focus < at ? ButtonDown : ButtonUp);
                std::string logPath = root + "/data/log.txt";
                size_t mark = readText(logPath).size();
                chooseInMenu(person, app, "Analyze this game again");
                bool goneOn = person.waitFor([&] { return readText(logPath).find("Measuring " + measured + " goes on", mark) != std::string::npos; }, 20);
                std::string after = app.snapshot().analysisLine;
                report("'" + done + "', read in full already and analyzed again, joins the reading of '" + measured + "', and the count takes it in",
                       goneOn && countBefore > 0 && countIn(after) == countBefore + 1 && startsWith(after, "Measuring " + measured + ","),
                       format("%s before, %s after", s.analysisLine.c_str(), after.c_str()));
                person.waitUntilIdle();
                std::string log = readText(logPath);
                log = log.substr(std::min(mark, log.size()));
                size_t took = log.find(measured + " took");
                size_t next = took == std::string::npos ? std::string::npos : log.find("] Measuring ", took);
                std::string nextLine = next == std::string::npos ? "" : log.substr(next + 2, log.find('\n', next) - next - 2);
                report("and it's read in full right after it", startsWith(nextLine, "Measuring " + done), nextLine);
            }
        }
        _putenv_s("HBP_TEST_SLOW_MEASURE", "");
        startOver(root);
    };

    // Thorough turned off while the game being read in full waits for a first look stops the reading there, as it does at any other time,
    // rather than letting it go on once the look is done.
    auto turnedOffWhileLooking = [&] {
        auto console = freshConsole();
        writeText(root + "/data/settings.txt", readText(root + "/data/settings.txt") + "measureall=1\n");
        _putenv_s("HBP_TEST_SLOW_MEASURE", "8000");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 0);
            bool measuring = person.waitFor([&] {
                App::Snapshot now = app.snapshot();
                return now.measuring && std::any_of(now.all.begin(), now.all.end(), [](auto& row) { return row.tab == 0 && row.state == "Working"; });
            }, 120);
            App::Snapshot s = app.snapshot();
            std::string measured, other;
            int at = -1;
            for (auto& row : s.all) {
                if (row.tab == 0 && row.state == "Working")
                    measured = row.name;
            }
            for (int i = 0; i < (int)s.rows.size() && at < 0; i++) {
                if (s.rows[(size_t)i].name != measured && s.rows[(size_t)i].hasEstimate) {
                    other = s.rows[(size_t)i].name;
                    at = i;
                }
            }
            report("with Thorough analysis a game is read in full, and another on the list has an answer to work out again", measuring && !measured.empty() && at >= 0,
                   measured + " / " + other);
            if (measuring && !measured.empty() && at >= 0) {
                std::string logPath = root + "/data/log.txt";
                size_t mark = readText(logPath).size();
                for (int i = 0; i < 40 && app.snapshot().focus != at; i++)
                    person.press(app.snapshot().focus < at ? ButtonDown : ButtonUp);
                _putenv_s("HBP_TEST_SLOW_LOOK", "6000");
                chooseInMenu(person, app, "Analyze this game again");
                bool waiting = person.waitFor([&] { return readText(logPath).find("Measuring " + measured + " waits for a first look", mark) != std::string::npos; }, 10);
                goToOption(person, app, "Analysis");
                person.press(ButtonRight);
                std::string chosen = optionValue(app, "Analysis");
                bool looking = readText(logPath).find("Measuring " + measured + " goes on", mark) == std::string::npos;
                _putenv_s("HBP_TEST_SLOW_LOOK", "");
                goToTab(person, app, 0);
                report("Analysis set to Quick while '" + measured + "' waits for '" + other + "' to have its first look", waiting && looking && chosen == "Quick",
                       format("waiting %d, still looking %d, ", waiting, looking) + chosen);
                bool stopped = person.waitFor([&] { return readText(logPath).find("Stopped measuring", mark) != std::string::npos && !app.snapshot().measuring; }, 15);
                bool again = person.waitFor([&] { return app.snapshot().measuring; }, 12);
                std::string log = readText(logPath);
                log = log.substr(std::min(mark, log.size()));
                std::string said;
                for (size_t pos = 0; pos < log.size();) {
                    size_t end = log.find('\n', pos);
                    std::string line = log.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
                    if (line.find("Measuring") != std::string::npos || line.find("Analyzing") != std::string::npos || line.find("Stopped") != std::string::npos)
                        said += "; " + line;
                    pos = end == std::string::npos ? log.size() : end + 1;
                }
                report("the reading stops there, and nothing is read in full again", stopped && !again && log.find(measured + " took") == std::string::npos &&
                                                                                         readText(root + "/data/settings.txt").find("measureall=0") != std::string::npos,
                       format("stopped %d, started again %d", stopped, again) + said);
                bool answered = person.waitFor([&] {
                    for (auto& row : app.snapshot().all) {
                        if (row.tab == 0 && row.name == other)
                            return row.hasEstimate;
                    }
                    return false;
                }, 60);
                report("and '" + other + "' still gets its answer", answered);
            }
        }
        _putenv_s("HBP_TEST_SLOW_MEASURE", "");
        _putenv_s("HBP_TEST_SLOW_LOOK", "");
        startOver(root);
    };

    // Ticks stay yours: once a game on a list is ticked or unticked, nothing on that list is ticked or unticked by itself, and every game ticked
    // there is done whatever it saves. Worth it only hands ticking back. A note says so once, when something would have ticked itself.
    const std::string ticksNote = "Nothing else gets ticked by itself now. Worth it only turns that back on.";
    auto tickedOn = [](App& app, int tab) {
        std::set<std::string> ticked;
        for (auto& row : app.snapshot().all) {
            if (row.tab == tab && row.ticked)
                ticked.insert(row.name);
        }
        return ticked;
    };
    auto measuredOn = [](App& app, int tab) {
        int measured = 0;
        for (auto& row : app.snapshot().all)
            measured += row.tab == tab && row.measured ? 1 : 0;
        return measured;
    };
    auto listOf = [](const std::set<std::string>& names) {
        std::string all;
        for (auto& name : names)
            all += (all.empty() ? "" : ", ") + name;
        return all.empty() ? std::string("none") : all;
    };
    auto fullRow = [](App& app, int tab, const std::string& name) {
        for (auto& row : app.snapshot().all) {
            if (row.tab == tab && row.name == name)
                return row;
        }
        return App::FullRow();
    };
    // Every answer in analysis.txt changed as given, field by field, or only those whose key has only in it. With no change, they're left out,
    // so the game is analyzed again.
    auto changeAnswers = [&](const std::function<void(std::vector<long long>&)>& change, const std::string& only = std::string()) {
        std::string answers = readText(root + "/data/analysis.txt"), changed;
        size_t position = 0;
        while (position < answers.size()) {
            size_t end = answers.find('\n', position);
            std::string line = answers.substr(position, end == std::string::npos ? std::string::npos : end - position);
            position = end == std::string::npos ? answers.size() : end + 1;
            size_t tab = line.find('\t');
            if (!only.empty() && line.substr(0, tab).find(only) == std::string::npos) {
                changed += line + "\n";
                continue;
            }
            if (!change)
                continue;
            std::vector<long long> fields;
            if (tab != std::string::npos) {
                const char* at = line.c_str() + tab + 1;
                char* next = nullptr;
                for (long long value = strtoll(at, &next, 10); next != at; value = strtoll(at, &next, 10)) {
                    fields.push_back(value);
                    at = next;
                }
            }
            if (fields.size() >= 7) {
                change(fields);
                line = line.substr(0, tab + 1);
                for (size_t i = 0; i < fields.size(); i++)
                    line += (i ? " " : "") + std::to_string(fields[i]);
            }
            changed += line + "\n";
        }
        writeText(root + "/data/analysis.txt", changed);
    };
    auto pressUntilHint = [](Person& person, App& app, const std::string& hint) {
        for (int i = 0; i < 4 && app.snapshot().tickHint != hint; i++)
            person.press(ButtonY);
        return app.snapshot().tickHint == hint;
    };
    // X, and yes to whatever it asks, until the results are up.
    auto doTheTicked = [](Person& person, App& app) {
        person.press(ButtonX);
        person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
        App::Snapshot asked = app.snapshot();
        for (int i = 0; i < 4 && !app.snapshot().dialog.empty() && app.snapshot().screen == "Main"; i++)
            person.press(ButtonA);
        person.waitFor([&] { return app.snapshot().screen == "Results"; }, 600);
        return asked;
    };
    auto linkOrCopy = [](const std::string& from, const std::string& to) {
        std::error_code error;
        std::filesystem::create_hard_link(std::filesystem::u8path(from), std::filesystem::u8path(to), error);
        if (error)
            std::filesystem::copy_file(std::filesystem::u8path(from), std::filesystem::u8path(to), error);
    };

    // Hundreds of game folders on Game files that a first look can't vouch for, read in full one by one: one ticked by hand is all that's done.
    auto ticksWhileMeasured = [&] {
        std::string games = root + "/sd/ticks", saved = root + "/sd/ticks saved", model = root + "/ticks_model", consoleHere = root + "/console_ticks";
        for (auto& folder : {games, saved, model, consoleHere})
            sys::removeTree(folder);
        // However it ends, once the app has closed.
        struct Tidy {
            std::function<void()> then;
            ~Tidy() { then(); }
        } tidy{[&] {
            _putenv_s("HBP_TEST_SLOW_MEASURE", "");
            for (auto& folder : {games, saved, model, consoleHere})
                sys::removeTree(folder);
            startOver(root);
        }};
        sys::makeDirectories(games);
        sys::makeDirectories(saved);
        wipeData(root);
        // Without the copy the app saved last, which it would go by, as this one has no end line.
        auto settingsWith = [&](const std::string& more) {
            sys::removeFile(root + "/config/settings.txt");
            writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\ncheckwritten=0\nhidecompressed=0\n"
                                                   "moresettings=1\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\nfilesfolder=" + games + "\nnspfolder=" + saved + "\n" + more);
        };
        // Each a folder as an extracted game is, made from one, with its own title ID and name, and 2 MB of game data that compresses well. What
        // they share is linked rather than copied.
        constexpr int Many = 200;
        std::string from;
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps.size() > 2 ? nsps[2] : nsps[0]));
            set.group();
            from = extractTitle(set.jobs.at(0), set, model).path;
        }
        sys::removeTree(from + "/romfs");
        sys::makeDirectories(from + "/romfs");
        {
            Bytes data(2 << 20);
            u64 state = 0x9E3779B97F4A7C15ull;
            for (size_t at = 0; at < data.size(); at++) {
                state ^= state << 13;
                state ^= state >> 7;
                state ^= state << 17;
                data[at] = at < data.size() / 2 ? (u8)"Ticks stay yours. "[at % 18] : (u8)state;
            }
            sys::File out(from + "/romfs/data.bin", sys::File::Mode::Create);
            out.write(0, data.data(), data.size());
        }
        Bytes npdm = readWhole(from + "/exefs/main.npdm"), nacp = readWhole(from + "/control/control.nacp");
        size_t aci0 = (size_t)rdi32(&npdm[0x70]);
        auto makeGame = [&](int i) {
            std::string name = format("Ticks Game %03d", i), folder = games + "/" + name;
            for (auto& entry : std::filesystem::recursive_directory_iterator(std::filesystem::u8path(from))) {
                std::string inside = std::filesystem::relative(entry.path(), std::filesystem::u8path(from)).generic_u8string();
                std::string to = folder + "/" + inside;
                if (entry.is_directory())
                    sys::makeDirectories(to);
                else if (inside != "exefs/main.npdm" && inside != "control/control.nacp")
                    linkOrCopy(entry.path().u8string(), to);
            }
            Bytes id = npdm, named = nacp;
            wr64(&id[aci0 + 0x10], 0x0100ABCDE0000000ULL + ((u64)i << 16));
            // Sixteen languages, each a name of 0x200 bytes and a publisher of 0x100.
            for (size_t language = 0; language < 16; language++) {
                u8* title = named.data() + language * 0x300;
                if (title[0]) {
                    memset(title, 0, 0x200);
                    memcpy(title, name.data(), name.size());
                }
            }
            sys::File(folder + "/exefs/main.npdm", sys::File::Mode::Create).write(0, id.data(), id.size());
            sys::File(folder + "/control/control.nacp", sys::File::Mode::Create).write(0, named.data(), named.size());
            return name;
        };
        for (int i = 0; i < Many; i++)
            makeGame(i);
        auto console = std::make_unique<SimConsole>(consoleHere, keyset);

        // A first look at each, Quick, and then each answer made into one that can't vouch for it: it would save nothing.
        settingsWith("measureall=0\n");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            int looked = 0;
            for (auto& row : app.snapshot().all)
                looked += row.tab == 1 && row.hasEstimate ? 1 : 0;
            report(format("ticks: %d game folders on Game files, each with a first look", Many), looked == Many, format("%d", looked));
        }
        changeAnswers([](std::vector<long long>& f) {
            f[1] = f[0];
            f[6] = 0;
        });

        // Thorough, each read in full slowly enough to tick a game while the rest wait.
        settingsWith("measureall=1\n");
        _putenv_s("HBP_TEST_SLOW_MEASURE", "1500");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            bool measuring = person.waitFor([&] { return app.snapshot().measuring && app.snapshot().tab == 1; }, 240);
            App::Snapshot s = app.snapshot();
            report("ticks: hundreds of games a first look can't vouch for are being measured, none ticked yet", measuring && (int)s.rows.size() == Many && tickedOn(app, 1).empty(),
                   format("measuring %d, %d rows, ticked: ", measuring, (int)s.rows.size()) + listOf(tickedOn(app, 1)));
            if (!measuring || s.rows.empty())
                return;
            std::string chosen = s.rows[(size_t)std::max(s.focus, 0)].name;
            person.press(ButtonA);
            App::Snapshot noted = app.snapshot();
            person.shot("ticks_note");
            report("ticks: ticking a game while others are measured says that nothing else gets ticked by itself", noted.toast == ticksNote, noted.toast);
            report("ticks: and Y says Worth it only, as the note does", noted.tickHint == "Worth it only", noted.tickHint);
            // Another ticked and unticked again: nothing more is said.
            person.waitFor([&] { return app.snapshot().toast.empty(); }, 15);
            person.press(ButtonDown);
            person.press(ButtonA);
            std::string second = app.snapshot().toast;
            person.press(ButtonA);
            std::string third = app.snapshot().toast;
            report("ticks: the note is said once, not for each game ticked or unticked after it", second.empty() && third.empty(), second + " / " + third);

            int measuredBefore = measuredOn(app, 1);
            bool more = person.waitFor([&] { return measuredOn(app, 1) >= measuredBefore + 4; }, 120);
            // Measured worth it, other than the two ticked or unticked by hand.
            int worth = 0;
            for (auto& row : app.snapshot().all)
                worth += row.tab == 1 && row.measured && row.inToDo && row.state == "Ready" && !row.byHand ? 1 : 0;
            std::set<std::string> ticked = tickedOn(app, 1);
            report("ticks: while hundreds are measured, only the game ticked by hand is ticked, though others measured since are worth it",
                   more && worth >= 2 && ticked == std::set<std::string>{chosen}, format("%d measured since, %d others worth it; ticked: ", measuredOn(app, 1) - measuredBefore, worth) + listOf(ticked));

            App::Snapshot asked = doTheTicked(person, app);
            report("ticks: compressing asks about that one game, and doesn't say more may get ticked",
                   asked.dialog == "Compress this game?" && asked.dialogText.find("still to be measured") == std::string::npos, asked.dialog + ": " + asked.dialogText);
            App::Snapshot done = app.snapshot();
            report("ticks: and the job is that one game", done.screen == "Results" && done.results.size() == 1 && startsWith(done.results[0], chosen + ": Saved as "),
                   hbp::app::joined(done.results, "; "));
            person.press(ButtonB);
            person.settle();
            report("ticks: a game the job has done is unticked afterwards, and nothing else was ticked meanwhile", tickedOn(app, 1).empty(), listOf(tickedOn(app, 1)));

            // Worth it only ticks what's worth compressing now, and hands ticking back.
            bool offered = pressUntilHint(person, app, "Worth it only");
            person.press(ButtonY);
            App::Snapshot back = app.snapshot();
            std::set<std::string> expected, tickedNow;
            for (auto& row : back.all) {
                if (row.tab != 1)
                    continue;
                if (row.measured && row.inToDo && row.state == "Ready")
                    expected.insert(row.name);
                if (row.ticked)
                    tickedNow.insert(row.name);
            }
            report("ticks: Worth it only ticks what's measured worth it, and nothing else", offered && !expected.empty() && tickedNow == expected,
                   format("offered %d; ticked %d, worth it %d", offered, (int)tickedNow.size(), (int)expected.size()));
            int measuredAt = measuredOn(app, 1);
            bool later = person.waitFor([&] { return measuredOn(app, 1) >= measuredAt + 2; }, 120);
            report("ticks: and from then on, games measured tick themselves again", later && tickedOn(app, 1).size() >= tickedNow.size() + 2,
                   format("%d ticked, %d before", (int)tickedOn(app, 1).size(), (int)tickedNow.size()));

            // Ticked by hand again, the list is the person's again, and stays so when it's looked for again and its rows are made anew.
            person.press(ButtonA);
            std::string toast = app.snapshot().toast;
            std::set<std::string> held = tickedOn(app, 1);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return !app.snapshot().scanning; }, 120);
            int measuredThen = measuredOn(app, 1);
            bool measuredMore = person.waitFor([&] { return measuredOn(app, 1) >= measuredThen + 2; }, 120);
            report("ticks: ticking by hand again, the note isn't said a second time", toast != ticksNote, toast);
            report("ticks: the list looked for again keeps whose ticks they are, and games measured afterwards aren't ticked",
                   measuredMore && tickedOn(app, 1) == held, format("measured %d more; ticked ", measuredMore) + listOf(tickedOn(app, 1)) + "; held " + listOf(held));

            // A game that comes onto the list afterwards comes unticked, though its first look finds it worth it, and the list holds it so.
            std::string added = makeGame(Many);
            chooseInMenu(person, app, "Refresh the list");
            bool looked = person.waitFor([&] { return fullRow(app, 1, added).hasEstimate; }, 120);
            person.settle();
            App::FullRow addedRow = fullRow(app, 1, added);
            report("ticks: a game that comes onto the list later comes unticked and held, though its first look finds it worth it, and the rest stay as they were",
                   looked && addedRow.inToDo && tickedOn(app, 1) == held && addedRow.yours,
                   format("looked at %d, to do %d, yours %d; ", looked, addedRow.inToDo, addedRow.yours) + addedRow.second + "; ticked " + listOf(tickedOn(app, 1)));
        }
    };

    // Installed games: no note with nothing to tick by itself; the minimum raised on a list that's yours; compression off; a job that fails for
    // the card's sake; a game found damaged; Untick all and a few ticked to extract while the rest are measured.
    auto ticksOnInstalled = [&] {
        std::string files = root + "/sd/ticks files", saved = root + "/sd/ticks saved";
        // What's extracted goes in the app's output folder, which the list of game files takes in, so that's put back as it was afterwards.
        std::string output = root + "/output", keptAside = root + "/output kept aside for ticks";
        sys::removeTree(keptAside);
        if (sys::isDirectory(output))
            sys::renameFile(output, keptAside);
        auto settingsWith = [&](const std::string& more) {
            sys::removeTree(files);
            sys::makeDirectories(files);
            linkOrCopy(nsps.size() > 2 ? nsps[2] : nsps[0], files + "/Ticks File.nsp");
            sys::removeFile(root + "/config/settings.txt");
            writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\ncheckwritten=0\nhidecompressed=0\n"
                                                   "moresettings=1\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\nfilesfolder=" + files + "\nnspfolder=" + saved + "\n" + more);
        };
        auto bothTabs = [&](Person& person, App& app) {
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            goToTab(person, app, 0);
            person.settle();
        };
        // The game that has the focus, and another.
        auto twoGames = [](App& app, std::string& first, std::string& other) {
            App::Snapshot s = app.snapshot();
            int focus = std::max(s.focus, 0);
            first = s.rows.size() > (size_t)focus ? s.rows[(size_t)focus].name : "";
            other = s.rows.size() > 1 ? s.rows[focus == 0 ? 1 : 0].name : "";
            return !first.empty() && !other.empty();
        };

        // Each game made to save 20%, as measured, and then the minimum raised to 50%.
        {
            auto console = freshConsole();
            settingsWith("measureall=0\n");
            {
                HostPlatform platform(root, keys, console.get());
                App app(platform);
                app.start();
                Person person(app, shots);
                bothTabs(person, app);
            }
            changeAnswers([](std::vector<long long>& f) {
                f[1] = f[0] * 8 / 10;
                f[6] = 1;
            });
            // The lists on To do, as they open the first time.
            settingsWith("measureall=0\nviewinstalled=0\nviewfiles=0\n");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            bothTabs(person, app);
            std::string first, other;
            bool two = twoGames(app, first, other);
            report("ticks: untouched, the app ticks what's worth it on both lists", two && tickedOn(app, 0).size() == 2 && tickedOn(app, 1).size() == 1,
                   listOf(tickedOn(app, 0)) + " / " + listOf(tickedOn(app, 1)));
            person.press(ButtonA);
            std::string said = app.snapshot().toast;
            person.press(ButtonA);
            report("ticks: with nothing measured or waiting for a first look, ticking says nothing", said.empty() && app.snapshot().toast.empty(), said + " / " + app.snapshot().toast);
            report("ticks: on a list that's yours, Y offers Worth it only, though every tick is as it would be", app.snapshot().tickHint == "Worth it only", app.snapshot().tickHint);
            goToOption(person, app, "Minimum saving");
            for (int i = 0; i < 8; i++)
                person.press(ButtonRight);
            std::string minimum = optionValue(app, "Minimum saving");
            goToTab(person, app, 0);
            person.settle();
            App::FullRow theirs = fullRow(app, 0, other), file;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1)
                    file = row;
            }
            report("ticks: the minimum raised, a game the app ticked on a list that's yours stays ticked, saying why it isn't worth it",
                   minimum == "50%" && theirs.ticked && startsWith(theirs.second, "Not worth it"), minimum + ": " + theirs.name + format(" ticked %d, ", theirs.ticked) + theirs.second);
            report("ticks: and the other list, untouched, unticks its game by itself", !file.ticked && startsWith(file.second, "Not worth it"), file.name + ": " + file.second);
            App::FullRow mineNow = fullRow(app, 0, first);
            bool toDo = mineNow.inToDo && theirs.inToDo && app.snapshot().rows.size() == 2;
            report("ticks: found not worth it, both stay in To do, where X does them", toDo,
                   format("to do %d and %d, %d shown", mineNow.inToDo, theirs.inToDo, (int)app.snapshot().rows.size()));
            if (toDo)
                doTheTicked(person, app);
            person.press(ButtonB);
            person.settle();
            App::FullRow mine = fullRow(app, 0, first);
            theirs = fullRow(app, 0, other);
            report("ticks: compressing does both, whatever they save, and they're unticked once done", mine.state == "Done" && theirs.state == "Done" && !mine.ticked && !theirs.ticked,
                   mine.state + " / " + theirs.state + " / " + hbp::app::joined(app.snapshot().results, "; "));
        }

        // Compression off: Untick all, and every game analyzed again, leaves the list as it was.
        {
            auto console = freshConsole();
            settingsWith("measureall=0\ncompress=0\n");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            bothTabs(person, app);
            bool both = tickedOn(app, 0).size() == 2;
            bool offered = pressUntilHint(person, app, "Untick all");
            person.press(ButtonY);
            std::string said = app.snapshot().toast;
            report("ticks: with compression off, Untick all says only that, as there's no Worth it only", both && offered && said == "Nothing ticked", said);
            chooseInMenu(person, app, "Analyze every game again");
            person.waitUntilIdle();
            report("ticks: with compression off, every game analyzed again leaves them unticked, as they were left", tickedOn(app, 0).empty(), listOf(tickedOn(app, 0)));
            // Compression turned on with the list already the person's: Y offers Worth it only, as the note would have said.
            goToOption(person, app, "Compression");
            person.press(ButtonRight);
            std::string compression = optionValue(app, "Compression");
            goToTab(person, app, 0);
            person.waitUntilIdle();
            std::string hint = app.snapshot().tickHint;
            report("ticks: compression turned on once the list is the person's, Y offers Worth it only", compression == "On" && hint == "Worth it only", compression + ", Y says " + hint);
        }

        // A job that fails for the card's sake leaves its games ticked, for X to try them again, the list looked for again or not.
        auto console = freshConsole();
        {
            settingsWith("measureall=0\n");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            bothTabs(person, app);
            std::string first, other;
            twoGames(app, first, other);
            person.press(ButtonA);
            person.press(ButtonA);
            _putenv_s("HBP_TEST_PROBLEM", "job");
            doTheTicked(person, app);
            _putenv_s("HBP_TEST_PROBLEM", "");
            std::string results = hbp::app::joined(app.snapshot().results, "; ");
            person.press(ButtonB);
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            App::FullRow theirs = fullRow(app, 0, other);
            report("ticks: a game whose job failed for the card's sake stays ticked on a list that's yours, saying why", theirs.state == "Failed" && theirs.ticked && !theirs.second.empty() &&
                   theirs.second.find("amaged") == std::string::npos, theirs.name + format(": %s, ticked %d, ", theirs.state.c_str(), theirs.ticked) + theirs.second + " / " + results);
        }

        // Untick all while both are measured, then both ticked by hand: the one found damaged loses its tick, and extracting does the other. That
        // one is a game alone, without its update, with a byte in the middle of its game data changed, which a first look reads past and reading
        // it in full doesn't.
        std::string damagedHere = root + "/console_ticks";
        sys::removeTree(damagedHere);
        if (nsps.size() > 2) {
            auto gamesHere = std::make_unique<SimConsole>(damagedHere, keyset);
            gamesHere->install({nsps[0], nsps[1]}, Storage::Sd);
            gamesHere->install({nsps[2]}, Storage::Sd);
            appearance(*gamesHere);
            u64 damagedId = 0;
            {
                TitleSet set(keyset);
                set.add(std::make_shared<FileArchive>(nsps[2]));
                set.group();
                damagedId = set.jobs.at(0).main->meta.titleId;
            }
            for (auto& meta : gamesHere->describe(damagedId).metas) {
                for (auto& content : meta.contents) {
                    if (meta.key.type != Cnmt::MetaApplication || content.type != Cnmt::ContentTypeProgram)
                        continue;
                    sys::File file(gamesHere->contentPath(meta.storage, content.id), sys::File::Mode::Update);
                    u8 byte = 0;
                    file.read(content.size / 2, &byte, 1);
                    byte ^= 0x40;
                    file.write(content.size / 2, &byte, 1);
                }
            }
            settingsWith("measureall=1\n");
            _putenv_s("HBP_TEST_SLOW_MEASURE", "4000");
            HostPlatform platform(root, keys, gamesHere.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 0);
            bool measuring = person.waitFor([&] { return app.snapshot().measuring && app.snapshot().tab == 0; }, 120);
            bool offered = pressUntilHint(person, app, "Untick all");
            person.press(ButtonY);
            std::string said = app.snapshot().toast;
            report("ticks: Untick all while games are measured gives the note", measuring && offered && said == ticksNote, said);
            int rows = (int)app.snapshot().rows.size();
            for (int i = 0; i < rows; i++)
                person.press(ButtonUp);
            for (int i = 0; i < rows; i++) {
                person.press(ButtonA);
                person.press(ButtonDown);
            }
            std::string damaged, whole;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 0)
                    (row.key == format("%016llx", (unsigned long long)damagedId) ? damaged : whole) = row.name;
            }
            bool read = person.waitFor([&] { return fullRow(app, 0, damaged).state == "Failed" && fullRow(app, 0, whole).measured; }, 180);
            App::FullRow broken = fullRow(app, 0, damaged), fine = fullRow(app, 0, whole);
            report("ticks: a game ticked by hand that's found damaged loses its tick, and says why", read && !broken.ticked && broken.second == "Damaged: dump or download it again.",
                   broken.name + format(": %s, ticked %d, ", broken.state.c_str(), broken.ticked) + broken.second);
            report("ticks: the other, measured, stays ticked as it was left", fine.ticked && fine.measured, fine.name + format(": ticked %d, measured %d", fine.ticked, fine.measured));
            chooseInMenu(person, app, "Extract the ticked games");
            for (int i = 0; i < 4 && !app.snapshot().dialog.empty() && app.snapshot().screen == "Main"; i++)
                person.press(ButtonA);
            person.waitFor([&] { return app.snapshot().screen == "Results"; }, 600);
            std::vector<std::string> results = app.snapshot().results;
            report("ticks: extracting does only the game still ticked", results.size() == 1 && startsWith(results[0], whole + ": "), hbp::app::joined(results, "; "));
            person.press(ButtonB);
            _putenv_s("HBP_TEST_SLOW_MEASURE", "");
        }
        sys::removeTree(damagedHere);
        sys::removeTree(files);
        sys::removeTree(saved);
        sys::removeTree(output);
        if (sys::isDirectory(keptAside))
            sys::renameFile(keptAside, output);
        startOver(root);
    };

    // What else holds ticks that are the person's, and what doesn't: the rest of the ticks spec's worst cases, each from the audit of every
    // place the app changes a tick.
    std::string ticksFolders = root + "/sd/ticks more", ticksSaved = root + "/sd/ticks more saved", ticksModel = root + "/ticks_more_model";
    auto ticksSettings = [&](const std::string& more) {
        sys::removeFile(root + "/config/settings.txt");
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\ncheckwritten=0\nhidecompressed=0\n"
                                               "moresettings=1\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\nfilesfolder=" + ticksFolders + "\nnspfolder=" + ticksSaved + "\n" + more);
    };
    // Game folders as extracted games are, made from one, each with its own title ID and name, and game data of the size given: a quarter that
    // compresses well and the rest not, or none of it.
    std::string ticksFrom;
    auto ticksGame = [&](const std::string& in, int i, size_t bytes, bool compresses) {
        if (ticksFrom.empty()) {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps.size() > 2 ? nsps[2] : nsps[0]));
            set.group();
            ticksFrom = extractTitle(set.jobs.at(0), set, ticksModel).path;
        }
        std::string name = format("Ticks More %03d", i), folder = in + "/" + name;
        for (auto& entry : std::filesystem::recursive_directory_iterator(std::filesystem::u8path(ticksFrom))) {
            std::string inside = std::filesystem::relative(entry.path(), std::filesystem::u8path(ticksFrom)).generic_u8string();
            if (startsWith(inside, "romfs"))
                continue;
            std::string to = folder + "/" + inside;
            if (entry.is_directory())
                sys::makeDirectories(to);
            else if (inside != "exefs/main.npdm" && inside != "control/control.nacp")
                linkOrCopy(entry.path().u8string(), to);
        }
        sys::makeDirectories(folder + "/romfs");
        Bytes data(bytes);
        u64 state = 0x9E3779B97F4A7C15ull + (u64)i;
        for (size_t at = 0; at < data.size(); at++) {
            state ^= state << 13;
            state ^= state >> 7;
            state ^= state << 17;
            data[at] = compresses && at < data.size() / 4 ? (u8)"Ticks are yours. "[at % 17] : (u8)state;
        }
        sys::File(folder + "/romfs/data.bin", sys::File::Mode::Create).write(0, data.data(), data.size());
        Bytes npdm = readWhole(ticksFrom + "/exefs/main.npdm"), nacp = readWhole(ticksFrom + "/control/control.nacp");
        wr64(&npdm[(size_t)rdi32(&npdm[0x70]) + 0x10], 0x0100ABCDF0000000ULL + ((u64)i << 16));
        for (size_t language = 0; language < 16; language++) {
            u8* title = nacp.data() + language * 0x300;
            if (title[0]) {
                memset(title, 0, 0x200);
                memcpy(title, name.data(), name.size());
            }
        }
        sys::File(folder + "/exefs/main.npdm", sys::File::Mode::Create).write(0, npdm.data(), npdm.size());
        sys::File(folder + "/control/control.nacp", sys::File::Mode::Create).write(0, nacp.data(), nacp.size());
        return name;
    };
    auto ticksFresh = [&] {
        for (auto& folder : {ticksFolders, ticksSaved})
            sys::removeTree(folder);
        sys::makeDirectories(ticksFolders);
        sys::makeDirectories(ticksSaved);
        wipeData(root);
    };
    // Down or up to the game, on the list as it's shown.
    auto ticksOnGame = [](Person& person, App& app, const std::string& name) {
        for (int i = 0; i < 400; i++) {
            App::Snapshot s = app.snapshot();
            int at = -1;
            for (int r = 0; r < (int)s.rows.size(); r++)
                at = s.rows[(size_t)r].name == name ? r : at;
            if (at < 0 || s.focus == at)
                return at >= 0;
            person.press(s.focus < at ? ButtonDown : ButtonUp);
        }
        return false;
    };
    // Yes to whatever's asked, until the results are up, then back to the list: what they said.
    auto ticksResults = [](Person& person, App& app) {
        person.waitFor([&] { return !app.snapshot().dialog.empty() || app.snapshot().screen == "Results"; }, 60);
        for (int i = 0; i < 4 && !app.snapshot().dialog.empty() && app.snapshot().screen != "Results"; i++)
            person.press(ButtonA);
        if (!person.waitFor([&] { return app.snapshot().screen == "Results"; }, 300))
            return std::string("no results: ") + app.snapshot().screen + ", " + app.snapshot().dialog + ": " + app.snapshot().dialogText;
        std::string results = hbp::app::joined(app.snapshot().results, "; ");
        person.press(ButtonB);
        person.settle();
        return results;
    };
    auto ticksTidy = [&] {
        _putenv_s("HBP_TEST_SLOW_MEASURE", "");
        _putenv_s("HBP_TEST_SLOW_LOOK", "");
        _putenv_s("HBP_TEST_SLOW_LIST_MS", "");
        for (auto& folder : {ticksFolders, ticksSaved, ticksModel})
            sys::removeTree(folder);
        ticksFrom.clear();
        startOver(root);
    };

    // Installed games, doing just one game: the other ticks are put back afterwards, but not on a game that job did or that can't be done any
    // more. A re-sort keeps the pointer on its game, so does a game read again above it, and X on Details does the game on the screen. A game
    // its makers compressed needs a tick by hand. This tool's older copy, ticked, stays in To do with the minimum raised.
    auto ticksPutBack = [&] {
        ticksFresh();
        auto open = [&](SimConsole& console, const std::function<void(Person&, App&)>& then) {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 0);
            person.waitUntilIdle();
            person.settle();
            then(person, app);
        };
        auto details = [&](Person& person, App& app, const std::string& name) {
            if (!ticksOnGame(person, app, name) || !goToMenuRow(person, app, "Details"))
                return std::string("not opened");
            person.press(ButtonA);
            person.waitFor([&] { return app.snapshot().insideReady; }, 60);
            person.press(ButtonX);
            return ticksResults(person, app);
        };

        // Each game saving 20%, measured, so both are ticked: one saved as an NSP from its Details is unticked, the other ticked again.
        {
            auto console = freshConsole();
            ticksSettings("measureall=0\nreplace=0\n");
            open(*console, [](Person&, App&) {});
            changeAnswers([](std::vector<long long>& f) {
                f[1] = f[0] * 8 / 10;
                f[6] = 1;
            });
            open(*console, [&](Person& person, App& app) {
                std::set<std::string> before = tickedOn(app, 0);
                std::string game = app.snapshot().rows.empty() ? std::string() : app.snapshot().rows[0].name;
                std::string results = details(person, app, game);
                person.waitUntilIdle();
                person.settle();
                std::set<std::string> after = tickedOn(app, 0), expected = before;
                expected.erase(game);
                report("ticks: an installed game saved as an NSP from its Details is unticked afterwards, as the job did it, and the other is ticked again",
                       before.size() == 2 && startsWith(results, game + ": ") && after == expected, results + "; ticked " + listOf(after) + ", before " + listOf(before));
            });
        }

        // One game at the top of the list, a first look unable to vouch for it, and the other still to have its first look, which puts it at
        // the top. Ticked by hand, sorted again while nothing's pressed, the pointer stays on the game it was on. Ticked by nobody, the pointer
        // stays at the top, on the other game, and X on the first game's Details does the first game all the same.
        {
            auto console = freshConsole();
            ticksSettings("measureall=0\nreplace=0\n");
            std::string top, below, belowKey;
            open(*console, [&](Person&, App& app) {
                for (auto& row : app.snapshot().all) {
                    if (row.tab != 0)
                        continue;
                    // The LZ Test game, whose first look puts it above one it can't vouch for.
                    bool lz = row.name.find("LZ") != std::string::npos;
                    (lz ? below : top) = row.name;
                    belowKey = lz ? row.key : belowKey;
                }
            });
            // Opened with the other's first look slow, and the pointer at the top, on the game a first look couldn't vouch for.
            auto racing = [&](bool details, bool held, std::string& said) {
                changeAnswers([](std::vector<long long>& f) {
                    f[1] = f[0];
                    f[6] = 0;
                });
                changeAnswers(nullptr, belowKey);
                _putenv_s("HBP_TEST_SLOW_LOOK", "3000");
                HostPlatform platform(root, keys, console.get());
                App app(platform);
                app.start();
                Person person(app, shots);
                goToTab(person, app, 0);
                person.waitFor([&] { return app.snapshot().scanned[0] && app.snapshot().rows.size() == 2; }, 120);
                bool atTop = app.snapshot().rows.size() == 2 && app.snapshot().rows[0].name == top && app.snapshot().focus == 0;
                // Ticked by hand, so the list is the person's.
                if (held) {
                    if (fullRow(app, 0, top).ticked)
                        person.press(ButtonA);
                    person.press(ButtonA);
                    atTop = atTop && fullRow(app, 0, top).ticked && fullRow(app, 0, top).byHand;
                }
                bool opened = !details;
                if (details && goToMenuRow(person, app, "Details")) {
                    person.press(ButtonA);
                    opened = person.waitFor([&] { return app.snapshot().insideReady; }, 60);
                }
                bool looked = person.waitFor([&] { return fullRow(app, 0, below).hasEstimate; }, 60);
                _putenv_s("HBP_TEST_SLOW_LOOK", "");
                person.settle(180);
                App::Snapshot s = app.snapshot();
                bool moved = !s.rows.empty() && s.rows[0].name == below;
                std::string onIt = s.focus >= 0 && s.focus < (int)s.rows.size() ? s.rows[(size_t)s.focus].name : std::string();
                said = format("at the top %d, opened %d, looked at %d, moved %d; ", atTop, opened, looked, moved);
                bool ready = atTop && opened && looked && moved;
                said += "on " + onIt + ", was " + top + "; ";
                if (!details)
                    return ready && onIt == top;
                person.press(ButtonX);
                std::string results = ticksResults(person, app);
                said += results;
                person.waitUntilIdle();
                // Where the pointer is doesn't decide it: on a list nobody has ticked, it's on the other game.
                return ready && (held || onIt == below) && startsWith(results, top + ": ") && results.find("; ") == std::string::npos;
            };
            std::string said;
            bool kept = racing(false, true, said);
            report("ticks: on a list that's yours, sorted again while nothing's pressed, the pointer stays on the game it was on, at the top as well", kept, said);
            bool done = racing(true, false, said);
            report("ticks: X on a game's Details does that game, wherever the list has moved it meanwhile and wherever the pointer is", done, top + ": " + said);
        }

        // A game its makers compressed is made again only when it's ticked by hand. Ticked by the app with compression off, with the list
        // the person's, it stays ticked once compression is turned on and its answer says its makers compressed it, and X leaves it as it is.
        {
            auto console = freshConsole();
            ticksSettings("measureall=0\nreplace=0\ncompress=0\n");
            open(*console, [](Person&, App&) {});
            ticksSettings("measureall=0\nreplace=0\n");
            std::string makers, makersKey, other;
            open(*console, [&](Person&, App& app) {
                for (auto& row : app.snapshot().all) {
                    if (row.tab != 0)
                        continue;
                    bool lz = row.name.find("LZ") != std::string::npos;
                    (lz ? makers : other) = row.name;
                    makersKey = lz ? row.key : makersKey;
                }
            });
            changeAnswers([](std::vector<long long>& f) {
                f[1] = f[0] * 8 / 10;
                f[6] = 1;
                if (f.size() > 8)
                    f[8] = 1;
            }, makersKey + "|");
            // Its answers with compression off say nothing of its makers.
            changeAnswers([](std::vector<long long>& f) {
                if (f.size() > 8)
                    f[8] = 0;
            }, "|0|0");
            ticksSettings("measureall=0\nreplace=0\ncompress=0\n");
            open(*console, [&](Person& person, App& app) {
                bool bothTicked = fullRow(app, 0, makers).ticked && fullRow(app, 0, other).ticked;
                ticksOnGame(person, app, other);
                person.press(ButtonA);
                person.press(ButtonA);
                goToOption(person, app, "Compression");
                person.press(ButtonRight);
                std::string compression = optionValue(app, "Compression");
                goToTab(person, app, 0);
                person.waitUntilIdle();
                person.settle();
                App::FullRow row = fullRow(app, 0, makers);
                person.press(ButtonX);
                std::string asked = app.snapshot().dialogText;
                std::string results = ticksResults(person, app);
                bool madeAgain = results.find(makers + ": Saved") != std::string::npos || results.find(makers + ": Compressed") != std::string::npos;
                report("ticks: a game its makers compressed, ticked by the app on a list that's yours, isn't made again: X leaves it as it is, saying why",
                       bothTicked && compression == "On" && row.ticked && row.yours && !row.byHand && !madeAgain && results.find(other + ": ") != std::string::npos &&
                           asked.find(makers + " is left as it is. Its updates would then need the original game") != std::string::npos,
                       format("both ticked %d, compression ", bothTicked) + compression + format(", ticked %d, yours %d, by hand %d; ", row.ticked, row.yours, row.byHand) + asked +
                           " / " + results);
            });
        }

        // This tool's older copy, whose first look is sure that compressing it again is worth it, is to do and ticked. With the list made the
        // person's and the minimum raised past what that look vouches for, it stays ticked and in To do, and X does it. The other game saves 20%,
        // measured.
        {
            auto console = freshConsole();
            ticksSettings("measureall=0\nreplace=0\n");
            std::string older, olderKey, other;
            open(*console, [&](Person&, App& app) {
                for (auto& row : app.snapshot().all) {
                    if (row.tab != 0)
                        continue;
                    bool lz = row.name.find("LZ") != std::string::npos;
                    (lz ? other : older) = row.name;
                    olderKey = lz ? olderKey : row.key;
                }
            });
            changeAnswers([](std::vector<long long>& f) {
                f[1] = f[0] * 8 / 10;
                f[6] = 1;
            });
            // A first look sure of 20%, made by this tool and compressed again.
            changeAnswers([](std::vector<long long>& f) {
                f[2] = 0;
                f[5] = 0;
                f[6] = 0;
                f[7] = f[0] / 5;
                f[8] = 0;
                f[9] = 1;
            }, olderKey + "|");
            open(*console, [&](Person& person, App& app) {
                App::FullRow was = fullRow(app, 0, older);
                ticksOnGame(person, app, other);
                person.press(ButtonA);
                person.press(ButtonA);
                bool yours = fullRow(app, 0, older).yours;
                goToOption(person, app, "Minimum saving");
                for (int i = 0; i < 8; i++)
                    person.press(ButtonRight);
                std::string minimum = optionValue(app, "Minimum saving");
                goToTab(person, app, 0);
                person.settle();
                App::FullRow now = fullRow(app, 0, older);
                report("ticks: this tool's older copy, ticked on a list that's yours, stays ticked and in To do once the minimum is past what its first look vouches for",
                       was.olderCopy && was.inToDo && was.ticked && !was.notSure && yours && minimum == "50%" && now.ticked && now.inToDo && now.notSure,
                       older + format(": older %d, to do %d, ticked %d, not sure %d, yours %d; ", was.olderCopy, was.inToDo, was.ticked, was.notSure, yours) + minimum +
                           format(": to do %d, ticked %d, not sure %d, ", now.inToDo, now.ticked, now.notSure) + now.second);
                std::string results = "not in To do";
                if (now.inToDo) {
                    person.press(ButtonX);
                    results = ticksResults(person, app);
                }
                report("ticks: and X from To do does it", results.find(older + ": ") != std::string::npos, results);
            });
        }

        // Done, measured as not worth it before games under 1 GB were measured exactly, the LZ Test game is measured again after the other,
        // which a first look can't vouch for. Its Details open meanwhile, it moves out of Done, and X there does it all the same, from
        // Everything. Measuring has to be going on already: it doesn't start while Details is open.
        {
            auto console = freshConsole();
            ticksSettings("measureall=0\nreplace=0\n");
            std::string moving, movingKey, otherKey;
            open(*console, [&](Person&, App& app) {
                for (auto& row : app.snapshot().all) {
                    if (row.tab != 0)
                        continue;
                    bool lz = row.name.find("LZ") != std::string::npos;
                    moving = lz ? row.name : moving;
                    (lz ? movingKey : otherKey) = row.key;
                }
            });
            changeAnswers([](std::vector<long long>& f) {
                f[1] = f[0] * 9 / 10;
                f[6] = 1;
            });
            changeAnswers([](std::vector<long long>& f) {
                f[1] = f[0] * 99 / 100;
                f.resize(11);
            }, movingKey + "|");
            changeAnswers([](std::vector<long long>& f) {
                f[1] = f[0];
                f[6] = 0;
            }, otherKey + "|");
            ticksSettings("measureall=1\nreplace=0\nviewinstalled=1\nminimumsaving=5\n");
            _putenv_s("HBP_TEST_SLOW_MEASURE", "4000");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 0);
            std::string seen;
            bool done = person.waitFor([&] {
                App::FullRow row = fullRow(app, 0, moving);
                if (seen.empty() && !row.name.empty())
                    seen = format("first seen %s, to do %d, done %d, estimate %d, measured %d, not sure %d, measuring %d, ", row.state.c_str(), row.inToDo, row.inDone,
                                  row.hasEstimate, row.measured, row.notSure, app.snapshot().measuring) + row.second + "; ";
                return row.inDone && row.state == "Ready" && app.snapshot().measuring;
            }, 60);
            bool opened = done && ticksOnGame(person, app, moving) && goToMenuRow(person, app, "Details");
            if (opened) {
                person.press(ButtonA);
                opened = person.waitFor([&] { return app.snapshot().insideReady; }, 60);
            }
            bool moved = person.waitFor([&] {
                App::FullRow row = fullRow(app, 0, moving);
                return row.state == "Ready" && row.inToDo && !row.inDone;
            }, 120);
            std::string view = app.snapshot().views[0];
            person.press(ButtonX);
            std::string results = person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 10) ? ticksResults(person, app) : std::string("nothing asked");
            _putenv_s("HBP_TEST_SLOW_MEASURE", "");
            report("ticks: X on the Details of a game that measuring has moved out of the view does that game, from Everything",
                   opened && moved && view == "Done" && startsWith(results, moving + ": ") && results.find("; ") == std::string::npos && app.snapshot().views[0] == "Everything",
                   moving + ": " + seen + format("done %d, opened %d, moved %d, from ", done, opened, moved) + view + ": " + results + "; now on " + app.snapshot().views[0]);
        }

        // An installed game read again as the list comes up, as its update has been installed since, above the game the pointer's on: the
        // pointer stays on that game.
        std::string updatedHere = root + "/console_ticks_more";
        sys::removeTree(updatedHere);
        if (nsps.size() > 3) {
            // The LZ Test game on its own, which can be done without its update.
            auto gamesHere = std::make_unique<SimConsole>(updatedHere, keyset);
            gamesHere->install({nsps[0], nsps[1]}, Storage::Sd);
            gamesHere->install({nsps[2]}, Storage::Sd);
            appearance(*gamesHere);
            u64 updatedId = 0;
            {
                TitleSet set(keyset);
                set.add(std::make_shared<FileArchive>(nsps[2]));
                set.group();
                updatedId = set.jobs.at(0).main->meta.titleId;
            }
            std::string updatedKey = format("%016llx", (unsigned long long)updatedId), updated, other;
            wipeData(root);
            ticksSettings("measureall=0\n");
            open(*gamesHere, [&](Person&, App& app) {
                for (auto& row : app.snapshot().all) {
                    if (row.tab == 0)
                        (row.key == updatedKey ? updated : other) = row.name;
                }
            });
            // The one to be read again saving the most, so it's at the top.
            changeAnswers([&](std::vector<long long>& f) {
                f[1] = f[0] * 9 / 10;
                f[6] = 1;
            });
            changeAnswers([&](std::vector<long long>& f) { f[1] = f[0] / 2; }, updatedKey + "|");
            gamesHere->install({nsps[3]}, Storage::Sd);
            gamesHere->slowControlMs = 3000;
            HostPlatform platform(root, keys, gamesHere.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 0);
            bool shown = person.waitFor([&] { return app.snapshot().rows.size() == 2; }, 60);
            App::Snapshot s = app.snapshot();
            bool atTop = shown && s.rows[0].name == updated && !s.scanned[0];
            std::string first = shown ? s.rows[0].name + format(", scanned %d, names read %d; ", s.scanned[0], gamesHere->controlReads.load()) : std::string("not shown; ");
            // The pointer on the other game, ticked by hand, so the list is the person's.
            person.press(ButtonDown);
            person.press(ButtonA);
            bool read = person.waitFor([&] { return app.snapshot().scanned[0]; }, 120);
            gamesHere->slowControlMs = 0;
            person.waitUntilIdle();
            person.settle(180);
            s = app.snapshot();
            std::string onIt = s.focus >= 0 && s.focus < (int)s.rows.size() ? s.rows[(size_t)s.focus].name : std::string();
            report("ticks: an installed game read again above the pointer, its update installed since, leaves the pointer on the game it was on",
                   atTop && read && onIt == other && fullRow(app, 0, other).byHand,
                   "first " + first + format("at the top %d, read %d, names read %d; on ", atTop, read, gamesHere->controlReads.load()) + onIt + ", was " + other);
        }
        sys::removeTree(updatedHere);
        wipeData(root);

        // The checkers' rule: a game that can't be done isn't left ticked, whoever's list it's on, though one whose job failed for the card's
        // sake can be.
        {
            App::Snapshot madeUp;
            App::FullRow row;
            row.name = "Made Up";
            row.state = "Failed";
            row.ticked = row.yours = true;
            row.second = "Damaged: dump or download it again.";
            madeUp.all.push_back(row);
            row.name = "Made Up Too";
            row.second = "The SD card was busy. Try again.";
            madeUp.all.push_back(row);
            report("ticks: the checkers find a damaged game left ticked on a list that's yours, and not one that failed for the card's sake",
                   tickedButCantBeDone(madeUp) == "Made Up (Damaged: dump or download it again.)", tickedButCantBeDone(madeUp));
        }

        // A game found damaged, compressed from its Details, isn't ticked again afterwards: a byte in the middle of its game data changed, which
        // a first look reads past and compressing doesn't.
        std::string damagedHere = root + "/console_ticks_more";
        sys::removeTree(damagedHere);
        if (nsps.size() > 2) {
            auto gamesHere = std::make_unique<SimConsole>(damagedHere, keyset);
            gamesHere->install({nsps[0], nsps[1]}, Storage::Sd);
            gamesHere->install({nsps[2]}, Storage::Sd);
            appearance(*gamesHere);
            u64 damagedId = 0;
            {
                TitleSet set(keyset);
                set.add(std::make_shared<FileArchive>(nsps[2]));
                set.group();
                damagedId = set.jobs.at(0).main->meta.titleId;
            }
            for (auto& meta : gamesHere->describe(damagedId).metas) {
                for (auto& content : meta.contents) {
                    if (meta.key.type != Cnmt::MetaApplication || content.type != Cnmt::ContentTypeProgram)
                        continue;
                    sys::File file(gamesHere->contentPath(meta.storage, content.id), sys::File::Mode::Update);
                    u8 byte = 0;
                    file.read(content.size / 2, &byte, 1);
                    byte ^= 0x40;
                    file.write(content.size / 2, &byte, 1);
                }
            }
            wipeData(root);
            ticksSettings("measureall=0\n");
            open(*gamesHere, [&](Person& person, App& app) {
                std::string damaged;
                for (auto& row : app.snapshot().all) {
                    if (row.tab == 0 && row.key == format("%016llx", (unsigned long long)damagedId))
                        damaged = row.name;
                }
                // Ticked by hand, so the list is the person's.
                ticksOnGame(person, app, damaged);
                if (fullRow(app, 0, damaged).ticked)
                    person.press(ButtonA);
                person.press(ButtonA);
                std::string results = details(person, app, damaged);
                person.waitUntilIdle();
                person.settle();
                App::FullRow broken = fullRow(app, 0, damaged);
                std::string left = tickedButCantBeDone(app.snapshot());
                report("ticks: a game found damaged, compressed from its Details, isn't ticked again afterwards, and the checkers find nothing ticked that can't be done",
                       broken.state == "Failed" && !broken.ticked && left.empty(), results + format("; %s, ticked %d, ", broken.state.c_str(), broken.ticked) + broken.second + "; " + left);
            });
        }
        sys::removeTree(damagedHere);
        ticksTidy();
    };

    // Game folders: one ticked as the person's, found not worth it or that it would grow, stays in To do, where X does it, and the overview
    // counts it. Lent to just one game while measuring goes on, the ticks are put back straight away, after a second such game too, and once
    // its question is backed out of.
    auto ticksOnFolders = [&] {
        ticksFresh();
        // Six that compress a quarter and two of 300 KB that don't compress at all, a first look at each, Quick, and then each answer made into
        // one that can't vouch for it.
        std::vector<std::string> names;
        for (int i = 0; i < 8; i++)
            names.push_back(ticksGame(ticksFolders, i, i < 6 ? (2u << 20) : 300u << 10, i < 6));
        auto console = std::make_unique<SimConsole>(root + "/console_ticks_more", keyset);
        auto firstLooks = [&] {
            ticksSettings("measureall=0\nhidesmall=0\n");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            int looked = 0;
            for (auto& row : app.snapshot().all)
                looked += row.tab == 1 && row.hasEstimate ? 1 : 0;
            return looked;
        };
        int looked = firstLooks();
        changeAnswers([](std::vector<long long>& f) {
            f[1] = f[0];
            f[6] = 0;
        });

        // On To do, with a minimum of 50%: Tick all as they're being measured.
        {
            ticksSettings("measureall=1\nhidesmall=0\nminimumsaving=50\nviewfiles=0\n");
            _putenv_s("HBP_TEST_SLOW_MEASURE", "1500");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            bool measuring = person.waitFor([&] { return app.snapshot().measuring && app.snapshot().tab == 1; }, 120);
            bool offered = pressUntilHint(person, app, "Tick all");
            person.press(ButtonY);
            bool all = tickedOn(app, 1).size() == names.size();
            report("ticks: eight game folders being measured, all ticked with Tick all", looked == 8 && measuring && offered && all, format("%d looked at, ticked ", looked) + listOf(tickedOn(app, 1)));
            bool measured = person.waitFor([&] { return measuredOn(app, 1) == (int)names.size(); }, 120);
            _putenv_s("HBP_TEST_SLOW_MEASURE", "");
            person.settle(150);
            std::string wrong, grows;
            for (auto& row : app.snapshot().all) {
                if (row.tab != 1)
                    continue;
                if (!row.ticked || !row.inToDo || (!startsWith(row.second, "Nothing to gain") && !startsWith(row.second, "Not worth it")))
                    wrong += row.name + format(" (ticked %d, to do %d, ", row.ticked, row.inToDo) + row.second + "); ";
                grows += row.second.find("would grow") != std::string::npos ? row.name + "; " : "";
            }
            report("ticks: measured and found not worth it, or that they'd grow, they stay ticked and in To do, saying why",
                   measured && wrong.empty() && app.snapshot().rows.size() == names.size(), wrong + "would grow: " + grows);
            report("ticks: the two that don't compress at all would grow", grows == names[6] + "; " + names[7] + "; ", grows);
            int counted = -1;
            for (auto& line : app.snapshot().overviewLines)
                counted = line.tab == 1 && line.kind == "ToDo" ? line.count : counted;
            report("ticks: and the overview counts them all, as its X does them", counted == (int)names.size(), format("%d counted", counted));
            if (wrong.empty()) {
                person.press(ButtonX);
                std::string results = ticksResults(person, app);
                int done = 0;
                for (auto& row : app.snapshot().all)
                    done += row.tab == 1 && row.state == "Done" ? 1 : 0;
                report("ticks: and X from To do does all of them, whatever they save", done == (int)names.size(), results);
            }
        }

        // Thorough, one game measured at a time: ticks lent to doing just one game while measuring goes on are put back straight away.
        changeAnswers([](std::vector<long long>& f) {
            f[1] = f[0];
            f[6] = 0;
        });
        for (auto& folder : {ticksSaved})
            sys::removeTree(folder);
        {
            ticksSettings("measureall=1\nhidesmall=0\n");
            _putenv_s("HBP_TEST_SLOW_MEASURE", "4000");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().measuring && app.snapshot().tab == 1; }, 120);
            // Any game but the one being read, whose reading would start over.
            auto notMeasured = [&](const std::string& but) {
                std::string line = app.snapshot().analysisLine;
                for (auto& name : names) {
                    if (name != but && line.find(name) == std::string::npos && ticksOnGame(person, app, name))
                        return name;
                }
                return std::string();
            };
            std::string mine = notMeasured(""), other = notMeasured(mine), third;
            for (auto& name : names)
                third = third.empty() && name != mine && name != other ? name : third;
            ticksOnGame(person, app, mine);
            person.press(ButtonA);
            std::set<std::string> before = tickedOn(app, 1);
            // Another analyzed again on its own: the ticks are back straight away, while measuring goes on. Then the game ticked by hand is
            // unticked and ticked again, and another ticked.
            ticksOnGame(person, app, other);
            chooseInMenu(person, app, "Analyze this game again");
            // Still analyzing, which used to hold the ticks back. It can be taking a first look in the middle of measuring.
            bool measuring = app.busy();
            std::set<std::string> back = tickedOn(app, 1);
            ticksOnGame(person, app, mine);
            person.press(ButtonA);
            person.press(ButtonA);
            ticksOnGame(person, app, third);
            person.press(ButtonA);
            // Measuring ended, which Quick does, puts nothing back over them.
            goToOption(person, app, "Analysis");
            if (optionValue(app, "Analysis") != "Quick")
                person.press(ButtonRight);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            std::set<std::string> after = tickedOn(app, 1);
            report("ticks: one game analyzed again while measuring goes on puts the ticks back straight away, and what's ticked or unticked after that stays as it was left",
                   before == std::set<std::string>{mine} && measuring && back == before && after == std::set<std::string>{mine, third},
                   format("measuring %d; before ", measuring) + listOf(before) + ", straight after " + listOf(back) + ", after " + listOf(after));

            // Two games analyzed again on their own, one after the other while measuring goes on: the ticks are as they were before either.
            _putenv_s("HBP_TEST_SLOW_MEASURE", "4000");
            goToOption(person, app, "Analysis");
            person.press(ButtonRight);
            std::string thorough = optionValue(app, "Analysis");
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().measuring && app.snapshot().tab == 1; }, 120);
            // One game ticked by hand, and two others each done on its own.
            std::string kept = notMeasured(""), one = notMeasured(kept), two;
            for (auto& name : names)
                two = two.empty() && name != kept && name != one && app.snapshot().analysisLine.find(name) == std::string::npos ? name : two;
            pressUntilHint(person, app, "Untick all");
            person.press(ButtonY);
            ticksOnGame(person, app, kept);
            person.press(ButtonA);
            before = tickedOn(app, 1);
            ticksOnGame(person, app, one);
            chooseInMenu(person, app, "Analyze this game again");
            ticksOnGame(person, app, two);
            chooseInMenu(person, app, "Analyze this game again");
            measuring = app.busy();
            goToOption(person, app, "Analysis");
            person.press(ButtonRight);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            after = tickedOn(app, 1);
            report("ticks: after two games analyzed again on their own while measuring goes on, the ticks are as they were before either",
                   thorough == "Thorough" && measuring && before == std::set<std::string>{kept} && after == before, "before " + listOf(before) + ", after " + listOf(after));
        }

        // Installing another game on its own, backed out of at the question while a game is measured, puts the ticks back straight away, with
        // measuring still going on, and X then does the games that were ticked.
        changeAnswers([](std::vector<long long>& f) {
            f[1] = f[0];
            f[6] = 0;
        });
        sys::removeTree(ticksSaved);
        {
            ticksSettings("measureall=1\nhidesmall=0\n");
            _putenv_s("HBP_TEST_SLOW_MEASURE", "4000");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().measuring && app.snapshot().tab == 1; }, 120);
            // Games still to be measured.
            auto waiting = [&](const std::string& but) {
                std::string line = app.snapshot().analysisLine;
                for (auto& name : names) {
                    App::FullRow row = fullRow(app, 1, name);
                    if (name != but && !row.measured && row.state == "Ready" && line.find(name) == std::string::npos && ticksOnGame(person, app, name))
                        return name;
                }
                return std::string();
            };
            std::string mine = waiting(""), other = waiting(mine);
            ticksOnGame(person, app, mine);
            person.press(ButtonA);
            if (!fullRow(app, 1, mine).ticked)
                person.press(ButtonA);
            std::set<std::string> before = tickedOn(app, 1);
            int measuredThen = measuredOn(app, 1);
            bool onOther = ticksOnGame(person, app, other) && chooseInMenu(person, app, "Install this game");
            std::string asked = person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 10) ? app.snapshot().dialog : std::string("nothing");
            bool landed = person.waitFor([&] { return measuredOn(app, 1) > measuredThen; }, 30);
            person.press(ButtonB);
            person.settle();
            bool stillMeasuring = app.snapshot().measuring;
            std::set<std::string> back = tickedOn(app, 1);
            report("ticks: backing out of installing one game while measuring goes on puts the ticks back straight away, a game measured meanwhile too",
                   !mine.empty() && before.count(mine) && onOther && asked == "Install this game?" && landed && stillMeasuring && back == before,
                   mine + ", " + other + format(" %d, asked ", onOther) + asked + format(", measured meanwhile %d, measuring %d; before ", landed, stillMeasuring) +
                       listOf(before) + ", after " + listOf(back));
            bool measuringAtX = app.snapshot().measuring;
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 10);
            for (int i = 0; i < 4 && !app.snapshot().dialog.empty() && app.snapshot().screen == "Main"; i++)
                person.press(ButtonA);
            person.waitFor([&] { return app.snapshot().screen == "Results"; }, 300);
            std::set<std::string> done;
            for (auto& line : app.snapshot().results)
                done.insert(line.substr(0, line.find(": ")));
            report("ticks: and X then does the games that were ticked, while measuring goes on", measuringAtX && done == before,
                   format("measuring %d; did ", measuringAtX) + listOf(done) + ", ticked " + listOf(before));
            person.press(ButtonB);
        }

        ticksTidy();
    };

    // A game waiting for its first look when the list becomes the person's: its tick is a placeholder that the first look decides, and then
    // the list holds it. One hidden under 1 MB, never looked at, turns up later, so it comes unticked, as do games that come onto the list
    // afterwards, while it's still coming up the first time or later. With Thorough, a tick while games wait for their first look gives the note.
    auto ticksPlaceholders = [&] {
        ticksFresh();
        // Three that compress and three that don't, none looked at yet, and one under 1 MB that compresses, hidden.
        std::vector<std::string> names;
        for (int i = 0; i < 6; i++)
            names.push_back(ticksGame(ticksFolders, 20 + i, 2u << 20, i < 3));
        std::string tiny = ticksGame(ticksFolders, 26, 300u << 10, true);
        {
            // All of it compresses, so its first look finds it worth it.
            Bytes data(300u << 10);
            for (size_t at = 0; at < data.size(); at++)
                data[at] = (u8)"Ticks are yours. "[at % 17];
            sys::File(ticksFolders + "/" + tiny + "/romfs/data.bin", sys::File::Mode::Create).write(0, data.data(), data.size());
        }
        auto console = std::make_unique<SimConsole>(root + "/console_ticks_more", keyset);
        {
            ticksSettings("measureall=0\n");
            _putenv_s("HBP_TEST_SLOW_LOOK", "1500");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().scanned[1] && app.snapshot().rows.size() == names.size(); }, 120);
            person.settle();
            int waiting = 0;
            for (auto& row : app.snapshot().all)
                waiting += row.tab == 1 && !row.hasEstimate ? 1 : 0;
            // One that compresses, unticked and ticked again.
            ticksOnGame(person, app, names[0]);
            person.press(ButtonA);
            person.press(ButtonA);
            bool looked = person.waitFor([&] {
                int left = 0;
                for (auto& row : app.snapshot().all)
                    left += row.tab == 1 && row.visible && !row.hasEstimate ? 1 : 0;
                return left == 0;
            }, 120);
            _putenv_s("HBP_TEST_SLOW_LOOK", "");
            person.settle();
            std::set<std::string> worth(names.begin(), names.begin() + 3);
            // The one hidden under 1 MB keeps its placeholder until it's shown, and is left out of anything done while it's hidden.
            auto shownTicked = [&] {
                std::set<std::string> ticked;
                for (auto& row : app.snapshot().all)
                    ticked.insert(row.tab == 1 && row.visible && row.ticked ? row.name : std::string());
                ticked.erase(std::string());
                return ticked;
            };
            report("ticks: games waiting for their first look when the list became yours are ticked as that look says: the three that compress, and not the rest",
                   waiting >= 4 && looked && shownTicked() == worth, format("%d waiting; ticked ", waiting) + listOf(shownTicked()));
            // The one hidden under 1 MB was never looked at, so once shown it turns up unticked and held, though its first look finds it worth it.
            goToOption(person, app, "Hide games under 1 MB");
            person.press(ButtonRight);
            std::string hidden = optionValue(app, "Hide games under 1 MB");
            goToTab(person, app, 1);
            bool lookedAt = person.waitFor([&] { return fullRow(app, 1, tiny).hasEstimate; }, 60);
            person.settle();
            App::FullRow tinyRow = fullRow(app, 1, tiny);
            report("ticks: a game hidden under 1 MB, never looked at, turns up unticked once shown, though its first look finds it worth it",
                   lookedAt && tinyRow.visible && tinyRow.inToDo && !tinyRow.notSure && tinyRow.yours && !tinyRow.ticked,
                   hidden + format(": looked at %d, shown %d, to do %d, not sure %d, yours %d, ticked %d, ", lookedAt, tinyRow.visible, tinyRow.inToDo, tinyRow.notSure,
                                   tinyRow.yours, tinyRow.ticked) + tinyRow.second);
            // Then the list holds them: the minimum raised past what a first look can vouch for leaves them ticked.
            goToOption(person, app, "Minimum saving");
            for (int i = 0; i < 8; i++)
                person.press(ButtonRight);
            goToTab(person, app, 1);
            person.settle();
            report("ticks: and then the list holds them, the minimum raised or not", shownTicked() == worth, listOf(shownTicked()));
        }

        // With Thorough, a tick while the rest still wait for their first look holds them: one that comes back not sure then isn't ticked
        // once it's read in full, so the note is due.
        wipeData(root);
        {
            ticksSettings("measureall=1\nhidesmall=1\n");
            _putenv_s("HBP_TEST_SLOW_LOOK", "1500");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().scanned[1] && app.snapshot().rows.size() == names.size(); }, 120);
            person.settle();
            int waiting = 0;
            for (auto& row : app.snapshot().all)
                waiting += row.tab == 1 && row.visible && !row.hasEstimate && row.ticked ? 1 : 0;
            ticksOnGame(person, app, names[0]);
            person.press(ButtonA);
            std::string said = app.snapshot().toast;
            _putenv_s("HBP_TEST_SLOW_LOOK", "");
            person.waitUntilIdle();
            report("ticks: with Thorough, a tick while others are ticked but still waiting for their first look gives the note", waiting >= 2 && said == ticksNote,
                   format("%d waiting, ticked; ", waiting) + said);
        }

        // The same with one game analyzed again on its own while the rest wait for their first look, and another ticked by hand afterwards.
        // Those waiting are still decided by their first look, and the one ticked by hand stays ticked.
        wipeData(root);
        {
            ticksSettings("measureall=0\n");
            _putenv_s("HBP_TEST_SLOW_LOOK", "1500");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().scanned[1] && app.snapshot().rows.size() == names.size(); }, 120);
            person.settle();
            bool onOne = ticksOnGame(person, app, names[3]) && chooseInMenu(person, app, "Analyze this game again");
            bool onOther = ticksOnGame(person, app, names[4]);
            if (fullRow(app, 1, names[4]).ticked)
                person.press(ButtonA);
            person.press(ButtonA);
            bool looking = app.busy();
            person.waitFor([&] {
                int left = 0;
                for (auto& row : app.snapshot().all)
                    left += row.tab == 1 && row.visible && !row.hasEstimate ? 1 : 0;
                return left == 0;
            }, 120);
            _putenv_s("HBP_TEST_SLOW_LOOK", "");
            person.waitUntilIdle();
            person.settle();
            std::set<std::string> ticked;
            for (auto& row : app.snapshot().all)
                ticked.insert(row.tab == 1 && row.visible && row.ticked ? row.name : std::string());
            ticked.erase(std::string());
            std::set<std::string> expected{names[0], names[1], names[2], names[4]};
            report("ticks: games waiting for their first look while one game is analyzed again are still decided by it, and the one ticked by hand stays",
                   onOne && onOther && looking && ticked == expected, format("looking %d; ticked ", looking) + listOf(ticked));
        }

        // A first look at each, then each answer made into one that can't vouch for it, and the list found again from nothing, slowly: the
        // games that come onto it after it's become yours, while it's still coming up the first time, come unticked and are held so, and
        // measuring finds them worth it without ticking them. One more is set aside, as on a USB drive taken out, until the list has come up.
        sys::removeTree(ticksFolders);
        std::string slow = root + "/sd/ticks more slow", aside = root + "/sd/ticks late aside";
        sys::removeTree(slow);
        sys::removeTree(aside);
        std::vector<std::string> many;
        for (int i = 0; i < 32; i++)
            many.push_back(ticksGame(slow, 40 + i, 2u << 20, true));
        std::string late = ticksGame(slow, 72, 2u << 20, true);
        auto slowSettings = [&](const std::string& more) {
            ticksSettings(more);
            std::string text = readText(root + "/data/settings.txt");
            size_t at = text.find("filesfolder=");
            writeText(root + "/data/settings.txt", text.substr(0, at) + "filesfolder=" + slow + text.substr(text.find('\n', at)));
        };
        {
            slowSettings("measureall=0\n");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
        }
        changeAnswers([](std::vector<long long>& f) {
            f[1] = f[0];
            f[6] = 0;
        });
        forgetIndex(root);
        sys::renameFile(slow + "/" + late, aside);
        {
            slowSettings("measureall=1\n");
            _putenv_s("HBP_TEST_SLOW_LIST_MS", "150");
            _putenv_s("HBP_TEST_SLOW_MEASURE", "600");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            bool some = person.waitFor([&] { return !app.snapshot().rows.empty(); }, 120);
            size_t shownThen = app.snapshot().rows.size();
            bool still = !app.snapshot().scanned[1];
            std::string first = some ? app.snapshot().rows[0].name : std::string();
            std::set<std::string> shownAtFirst;
            for (auto& row : app.snapshot().rows)
                shownAtFirst.insert(row.name);
            person.press(ButtonA);
            bool cameUp = person.waitFor([&] { return app.snapshot().scanned[1]; }, 240);
            _putenv_s("HBP_TEST_SLOW_LIST_MS", "");
            int measuredThen = measuredOn(app, 1);
            // Every one measured, those that came on later too, and found worth it.
            bool measured = person.waitFor([&] { return measuredOn(app, 1) == (int)many.size(); }, 300);
            _putenv_s("HBP_TEST_SLOW_MEASURE", "");
            std::set<std::string> ticked = tickedOn(app, 1);
            std::string notHeld;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1 && !shownAtFirst.count(row.name) && (!row.yours || row.ticked))
                    notHeld += row.name + format(" (yours %d, ticked %d); ", row.yours, row.ticked);
            }
            report("ticks: games that come onto the list after it's yours, while it's still coming up the first time, aren't ticked by measuring later",
                   some && still && shownThen < many.size() && cameUp && measured && notHeld.empty() && ticked == std::set<std::string>{first},
                   format("%d shown then, came up %d, %d measured since; ", (int)shownThen, cameUp, measuredOn(app, 1) - measuredThen) + notHeld + "ticked " + listOf(ticked));

            // The one set aside, put back once the list has come up, comes onto it later, as from a USB drive or new files found: unticked and
            // held, it isn't ticked by measuring either.
            sys::renameFile(aside, slow + "/" + late);
            chooseInMenu(person, app, "Refresh the list");
            bool lateMeasured = person.waitFor([&] { return fullRow(app, 1, late).measured; }, 120);
            person.settle();
            App::FullRow lateRow = fullRow(app, 1, late);
            ticked = tickedOn(app, 1);
            report("ticks: a game that comes onto the list once it's yours and has come up isn't ticked by measuring later either",
                   lateMeasured && lateRow.inToDo && lateRow.yours && !lateRow.ticked && ticked == std::set<std::string>{first},
                   format("measured %d, to do %d, yours %d; ", lateMeasured, lateRow.inToDo, lateRow.yours) + lateRow.second + "; ticked " + listOf(ticked));
        }
        sys::removeTree(slow);
        sys::removeTree(aside);

        // Game files shown as they were last time while their folders are looked through again, slowly: the first by name doesn't compress,
        // and the two after it do, so one of those is at the top. A on it makes the list the person's, and once the list has come up, the
        // pointer is still on it.
        std::string pointer = root + "/sd/ticks pointer slow";
        sys::removeTree(pointer);
        std::vector<std::string> three;
        for (int i = 0; i < 3; i++)
            three.push_back(ticksGame(pointer, 80 + i, 2u << 20, i > 0));
        auto pointerSettings = [&](const std::string& more) {
            ticksSettings(more);
            std::string text = readText(root + "/data/settings.txt");
            size_t at = text.find("filesfolder=");
            writeText(root + "/data/settings.txt", text.substr(0, at) + "filesfolder=" + pointer + text.substr(text.find('\n', at)));
        };
        wipeData(root);
        pointerSettings("measureall=0\n");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
        }
        {
            pointerSettings("measureall=0\n");
            _putenv_s("HBP_TEST_SLOW_LIST_MS", "1500");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            bool shown = person.waitFor([&] { return app.snapshot().rows.size() == three.size(); }, 60);
            App::Snapshot s = app.snapshot();
            std::string top = shown ? s.rows[0].name : std::string();
            bool still = !s.scanned[1] && s.focus == 0;
            person.press(ButtonA);
            bool cameUp = person.waitFor([&] { return app.snapshot().scanned[1]; }, 120);
            _putenv_s("HBP_TEST_SLOW_LIST_MS", "");
            person.waitUntilIdle();
            person.settle(180);
            s = app.snapshot();
            std::string onIt = s.focus >= 0 && s.focus < (int)s.rows.size() ? s.rows[(size_t)s.focus].name : std::string();
            report("ticks: A on the top game while Game files are still being looked through, and once they've come up, the pointer is still on it",
                   shown && still && top != three[0] && cameUp && onIt == top && fullRow(app, 1, top).byHand,
                   format("shown %d, still looking %d, came up %d; on ", shown, still, cameUp) + onIt + ", was " + top);
        }
        sys::removeTree(pointer);
        sys::removeTree(root + "/console_ticks_more");
        ticksTidy();
    };

    // Games still waiting for their first look when the list became the person's, that a job takes and that fail for the card's sake, stay
    // ticked for X to try them again: the list looked through again after X, and after one of them installed on its own from the + menu. With
    // the pointer on the top game under Done, once the list is the person's, a game measured since that comes into Done above it leaves the
    // pointer where it was.
    auto ticksFailedPlaceholders = [&] {
        ticksFresh();
        std::vector<std::string> names;
        for (int i = 0; i < 4; i++)
            names.push_back(ticksGame(ticksFolders, 100 + i, 2u << 20, true));
        auto console = std::make_unique<SimConsole>(root + "/console_ticks_more", keyset);
        // With first looks slow, the list made the person's by the first game unticked and ticked again, and the games still waiting.
        auto opened = [&](const std::function<void(Person&, App&, const std::set<std::string>&)>& then) {
            wipeData(root);
            ticksSettings("measureall=0\nhidesmall=0\n");
            _putenv_s("HBP_TEST_SLOW_LOOK", "3000");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().scanned[1] && app.snapshot().rows.size() == names.size(); }, 120);
            ticksOnGame(person, app, names[0]);
            person.press(ButtonA);
            person.press(ButtonA);
            std::set<std::string> waiting;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1 && !row.hasEstimate && row.ticked && row.name != names[0])
                    waiting.insert(row.name);
            }
            then(person, app, waiting);
            _putenv_s("HBP_TEST_SLOW_LOOK", "");
            _putenv_s("HBP_TEST_PROBLEM", "");
        };
        opened([&](Person& person, App& app, const std::set<std::string>& waiting) {
            _putenv_s("HBP_TEST_PROBLEM", "job");
            person.press(ButtonX);
            std::string results = ticksResults(person, app);
            _putenv_s("HBP_TEST_PROBLEM", "");
            _putenv_s("HBP_TEST_SLOW_LOOK", "");
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            std::string lost;
            for (auto& name : waiting) {
                App::FullRow row = fullRow(app, 1, name);
                if (row.state != "Failed" || !row.ticked)
                    lost += name + format(" (%s, ticked %d); ", row.state.c_str(), row.ticked);
            }
            report("ticks: games waiting for their first look that X takes, failing for the card's sake, stay ticked once the list is looked through again",
                   !waiting.empty() && lost.empty(), format("%d waiting; ", (int)waiting.size()) + lost + results);
        });
        opened([&](Person& person, App& app, const std::set<std::string>& waiting) {
            std::string other = waiting.empty() ? std::string() : *waiting.begin();
            _putenv_s("HBP_TEST_PROBLEM", "job");
            bool chosen = !other.empty() && ticksOnGame(person, app, other) && chooseInMenu(person, app, "Install this game");
            std::string results = ticksResults(person, app);
            _putenv_s("HBP_TEST_PROBLEM", "");
            _putenv_s("HBP_TEST_SLOW_LOOK", "");
            person.waitUntilIdle();
            person.settle();
            App::FullRow row = fullRow(app, 1, other);
            report("ticks: and one waiting for its first look, installed on its own from the + menu and failing for the card's sake, stays ticked once the ticks are back",
                   chosen && row.state == "Failed" && row.ticked && fullRow(app, 1, names[0]).ticked, other + format(": %s, ticked %d; ", row.state.c_str(), row.ticked) + results);
        });

        // A first look at each, Quick, then each answer made into one that can't vouch for it, so measuring with a minimum of 50% settles each
        // under Done as it's read. Under Done, the pointer on the top game, ticked by hand.
        wipeData(root);
        ticksSettings("measureall=0\nhidesmall=0\n");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
        }
        changeAnswers([](std::vector<long long>& f) {
            f[1] = f[0];
            f[6] = 0;
        });
        {
            ticksSettings("measureall=1\nhidesmall=0\nminimumsaving=50\nviewfiles=0\n");
            _putenv_s("HBP_TEST_SLOW_MEASURE", "2500");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            bool one = person.waitFor([&] { return measuredOn(app, 1) >= 1; }, 120);
            person.settle(150);
            for (int i = 0; i < 2 && app.snapshot().views[1] != "Done"; i++)
                person.press(app.snapshot().views[1] == "To do" ? ButtonRight : ButtonLeft);
            App::Snapshot s = app.snapshot();
            std::string top = !s.rows.empty() && s.focus == 0 ? s.rows[0].name : std::string();
            person.press(ButtonA);
            int measured = measuredOn(app, 1);
            bool another = person.waitFor([&] { return measuredOn(app, 1) > measured; }, 60);
            auto onIt = [&] {
                App::Snapshot now = app.snapshot();
                return now.focus >= 0 && now.focus < (int)now.rows.size() ? now.rows[(size_t)now.focus].name : std::string();
            };
            std::string straightAfter = onIt();
            person.settle(180);
            std::string settled = onIt();
            _putenv_s("HBP_TEST_SLOW_MEASURE", "");
            report("ticks: under Done on a list that's yours, a game measured since that comes in above the pointer at the top leaves it on its game",
                   one && !top.empty() && fullRow(app, 1, top).byHand && another && (int)app.snapshot().rows.size() >= 2 && straightAfter == top && settled == top,
                   format("one measured %d, another %d, %d shown; ", one, another, (int)app.snapshot().rows.size()) + "was on " + top + ", then " + straightAfter + ", then " + settled);
            person.waitUntilIdle();
        }
        sys::removeTree(root + "/console_ticks_more");
        ticksTidy();
    };

    // Game files: a tick the person gave a game stays with it when the list is looked through again and when another copy of it is the one
    // listed. "Untick it", with compression off, is the person's too. What Extract made from a game comes onto the list unticked.
    auto ticksOnFiles = [&] {
        ticksFresh();
        std::string game = nsps.size() > 2 ? nsps[2] : nsps[0];
        linkOrCopy(game, ticksFolders + "/Ticks File.nsp");
        auto console = std::make_unique<SimConsole>(root + "/console_ticks_more", keyset);
        // Its first look, made into one measured at 20%, so it's ticked.
        ticksSettings("measureall=0\nextractfolder=" + ticksFolders + "/extracted\n");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
        }
        changeAnswers([](std::vector<long long>& f) {
            f[1] = f[0] * 8 / 10;
            f[6] = 1;
        });
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            auto only = [&] {
                App::FullRow found;
                for (auto& row : app.snapshot().all)
                    found = row.tab == 1 && row.extracted.empty() ? row : found;
                return found;
            };
            bool ticked = only().ticked;
            person.press(ButtonA);
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            report("ticks: a game file unticked by hand stays unticked when the list is looked through again", ticked && !only().ticked && !only().name.empty(),
                   format("ticked %d, then %d: ", ticked, only().ticked) + only().name);
            // Another copy of it, which goes first, so the list goes by that one.
            linkOrCopy(game, ticksFolders + "/A Ticks File.nsp");
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            App::FullRow now = only();
            report("ticks: and when another copy of it is the one listed", endsWithNoCase(now.mainFile, "/A Ticks File.nsp") && !now.ticked, now.mainFile + format(", ticked %d", now.ticked));
            sys::removeFile(ticksFolders + "/A Ticks File.nsp");
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();

            // Ticked by hand, then a file in the NSP folder turned down by the card while the list is looked through again: the game files wait
            // for it to be read, keeping the tick, which is still the person's once it's read.
            person.press(ButtonA);
            std::string turnedDown = ticksSaved + "/Turned Down.nsp";
            linkOrCopy(nsps[0], turnedDown);
            _putenv_s("HBP_TEST_REFUSE", turnedDown.c_str());
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            App::FullRow waiting = only();
            _putenv_s("HBP_TEST_REFUSE", "");
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            App::FullRow read = only();
            report("ticks: a game file ticked by hand keeps its tick while a file the card turned down waits to be read, and afterwards",
                   waiting.blocked && startsWith(waiting.second, "A file wasn't read") && waiting.ticked && !read.blocked && read.ticked && read.yours,
                   format("blocked %d, ticked %d: ", waiting.blocked, waiting.ticked) + waiting.second + format("; then blocked %d, ticked %d, yours %d", read.blocked, read.ticked, read.yours));
            sys::removeFile(turnedDown);

            // Ticked by hand and extracted: the folder it makes comes onto the list unticked, as the job did it, and isn't ticked by itself.
            if (!only().ticked)
                person.press(ButtonA);
            chooseInMenu(person, app, "Extract the ticked games");
            std::string results = ticksResults(person, app);
            person.waitUntilIdle();
            person.settle();
            App::FullRow folder;
            for (auto& row : app.snapshot().all)
                folder = row.tab == 1 && !row.extracted.empty() ? row : folder;
            report("ticks: what Extract made of a game comes onto the list unticked", !folder.name.empty() && folder.hasEstimate && !folder.ticked,
                   results + "; " + folder.name + format(", looked at %d, ticked %d, ", folder.hasEstimate, folder.ticked) + folder.second);
        }

        // Compression off, the game waiting for its first look: X asks about it having no update, and "Untick it" is the person's, which every
        // game analyzed again leaves as it is.
        sys::removeTree(ticksFolders);
        sys::makeDirectories(ticksFolders);
        linkOrCopy(game, ticksFolders + "/Ticks File.nsp");
        wipeData(root);
        {
            ticksSettings("measureall=0\ncompress=0\n");
            _putenv_s("HBP_TEST_SLOW_LOOK", "4000");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().scanned[1] && app.snapshot().rows.size() == 1; }, 120);
            person.settle();
            std::string name = app.snapshot().rows.empty() ? std::string() : app.snapshot().rows[0].name;
            bool waiting = !name.empty() && !fullRow(app, 1, name).hasEstimate && fullRow(app, 1, name).ticked;
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            std::string asked = app.snapshot().dialog;
            // Its first choice is Untick it, and then there's nothing left to repack.
            bool untick = asked.find("no update") != std::string::npos;
            if (untick)
                person.press(ButtonA);
            for (int i = 0; i < 2 && !app.snapshot().dialog.empty(); i++)
                person.press(ButtonA);
            bool taken = fullRow(app, 1, name).yours;
            _putenv_s("HBP_TEST_SLOW_LOOK", "");
            person.waitUntilIdle();
            chooseInMenu(person, app, "Analyze every game again");
            person.waitUntilIdle();
            person.settle();
            App::FullRow row = fullRow(app, 1, name);
            report("ticks: with compression off, a game unticked from X's question isn't ticked again when every game is analyzed again",
                   waiting && untick && taken && (row.byHand || row.yours) && tickedOn(app, 1).empty(),
                   asked + format(": waiting %d, untick %d, the list then yours %d, by hand %d, yours %d; ticked ", waiting, untick, taken, row.byHand, row.yours) +
                       listOf(tickedOn(app, 1)));
            // Nor once compression is on again.
            goToOption(person, app, "Compression");
            person.press(ButtonRight);
            std::string compression = optionValue(app, "Compression");
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            report("ticks: nor once compression is turned on", compression == "On" && tickedOn(app, 1).empty(),
                   compression + "; ticked " + listOf(tickedOn(app, 1)) + "; " + fullRow(app, 1, name).second);
        }
        sys::removeTree(root + "/console_ticks_more");
        ticksTidy();
    };

    // A list left with no games while it's the person's hands ticking back, so a game that comes onto it next is ticked as on a fresh list: Game
    // files with its games deleted one at a time, and Installed games with its games uninstalled. A look the card turned down leaves the list the
    // person's, as the games may still be there.
    auto ticksEmptied = [&] {
        ticksFresh();
        std::vector<std::string> names;
        for (int i = 0; i < 2; i++)
            names.push_back(ticksGame(ticksFolders, 90 + i, 2u << 20, true));
        auto rowsOn = [](App& app, int tab) {
            int rows = 0;
            for (auto& row : app.snapshot().all)
                rows += row.tab == tab && row.visible ? 1 : 0;
            return rows;
        };
        // Deletes or uninstalls the game the pointer's on, saying yes, and goes back to the list.
        auto removeIt = [&](Person& person, App& app, const std::string& item) {
            chooseInMenu(person, app, item);
            person.press(ButtonRight);
            person.press(ButtonA);
            person.waitUntilIdle();
            person.press(ButtonA);
            person.waitUntilIdle();
        };
        {
            auto console = std::make_unique<SimConsole>(root + "/console_ticks_more", keyset);
            ticksSettings("measureall=0\nhidesmall=0\n");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            bool both = tickedOn(app, 1) == std::set<std::string>(names.begin(), names.end());
            ticksOnGame(person, app, names[0]);
            person.press(ButtonA);
            bool yours = fullRow(app, 1, names[1]).yours;
            _putenv_s("HBP_TEST_REFUSE", ticksFolders.c_str());
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            _putenv_s("HBP_TEST_REFUSE", "");
            names.push_back(ticksGame(ticksFolders, 92, 2u << 20, true));
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return fullRow(app, 1, names[2]).hasEstimate; }, 60);
            person.waitUntilIdle();
            person.settle();
            App::FullRow found = fullRow(app, 1, names[2]);
            report("ticks: after a look the card turned down, the list is still yours, so a game found then comes unticked",
                   both && yours && found.hasEstimate && !found.ticked && found.yours,
                   format("both ticked %d, yours %d; ", both, yours) + found.name + format(": looked at %d, ticked %d, yours %d", found.hasEstimate, found.ticked, found.yours));
            for (auto& name : names) {
                ticksOnGame(person, app, name);
                removeIt(person, app, "Delete this folder");
            }
            int left = rowsOn(app, 1);
            std::string next = ticksGame(ticksFolders, 93, 2u << 20, true);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return fullRow(app, 1, next).hasEstimate; }, 60);
            person.waitUntilIdle();
            person.settle();
            App::FullRow fresh = fullRow(app, 1, next);
            std::string hint = app.snapshot().tickHint;
            report("ticks: Game files emptied one game at a time hand ticking back, so a game found next is ticked as on a fresh list",
                   left == 0 && fresh.hasEstimate && fresh.ticked && !fresh.yours && hint != "Worth it only",
                   format("%d left; ", left) + fresh.name + format(": looked at %d, ticked %d, yours %d; Y says ", fresh.hasEstimate, fresh.ticked, fresh.yours) + hint);
        }

        // Installed games, each made to save 20%, as measured, so both are ticked: one unticked, and then each uninstalled.
        {
            auto console = freshConsole();
            ticksSettings("measureall=0\n");
            {
                HostPlatform platform(root, keys, console.get());
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                goToTab(person, app, 0);
                person.waitUntilIdle();
            }
            changeAnswers([](std::vector<long long>& f) {
                f[1] = f[0] * 8 / 10;
                f[6] = 1;
            });
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 0);
            person.waitUntilIdle();
            person.settle();
            std::set<std::string> fresh = tickedOn(app, 0);
            int games = rowsOn(app, 0);
            person.press(ButtonA);
            for (int i = 0; i < games; i++)
                removeIt(person, app, "Uninstall this game");
            int left = rowsOn(app, 0);
            console->install(nsps, Storage::Sd);
            appearance(*console);
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            std::string held;
            for (auto& row : app.snapshot().all)
                held += row.tab == 0 && row.yours ? row.name + "; " : "";
            report("ticks: Installed games emptied one at a time hand ticking back, so games installed next are ticked as on a fresh list",
                   games > 0 && (int)fresh.size() == games && left == 0 && tickedOn(app, 0) == fresh && held.empty(),
                   format("%d games, %d left; ticked at first ", games, left) + listOf(fresh) + ", then " + listOf(tickedOn(app, 0)) + "; held " + held);
        }
        ticksTidy();
    };

    // Only a list you empty yourself hands ticking back. Game files yours, with one game unticked by hand, one the app ticked and one that
    // turned up later, unticked: their folder goes, as a USB drive taken out or a PC that stops sharing does, and comes back, and every tick is
    // as it was, the list still yours, so Y offers Worth it only.
    auto ticksDriveGone = [&] {
        ticksFresh();
        std::vector<std::string> names;
        for (int i = 0; i < 2; i++)
            names.push_back(ticksGame(ticksFolders, 94 + i, 2u << 20, true));
        auto rowsOn = [](App& app, int tab) {
            int rows = 0;
            for (auto& row : app.snapshot().all)
                rows += row.tab == tab && row.visible ? 1 : 0;
            return rows;
        };
        {
            auto console = std::make_unique<SimConsole>(root + "/console_ticks_more", keyset);
            ticksSettings("measureall=0\nhidesmall=0\n");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            bool both = tickedOn(app, 1) == std::set<std::string>(names.begin(), names.end());
            ticksOnGame(person, app, names[0]);
            person.press(ButtonA);
            names.push_back(ticksGame(ticksFolders, 96, 2u << 20, true));
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return fullRow(app, 1, names[2]).hasEstimate; }, 60);
            person.waitUntilIdle();
            person.settle();
            std::set<std::string> before = tickedOn(app, 1);
            std::string aside = ticksFolders + " aside";
            std::error_code gone, back;
            std::filesystem::rename(std::filesystem::u8path(ticksFolders), std::filesystem::u8path(aside), gone);
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            int whileGone = rowsOn(app, 1);
            std::filesystem::rename(std::filesystem::u8path(aside), std::filesystem::u8path(ticksFolders), back);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] {
                for (auto& name : names) {
                    if (!fullRow(app, 1, name).hasEstimate)
                        return false;
                }
                return true;
            }, 60);
            person.waitUntilIdle();
            person.settle();
            std::string said;
            bool allYours = true;
            for (auto& name : names) {
                App::FullRow row = fullRow(app, 1, name);
                allYours = allYours && row.yours;
                said += row.name + format(": ticked %d, yours %d; ", row.ticked, row.yours);
            }
            std::string hint = app.snapshot().tickHint;
            report("ticks: Game files' games going with their drive and coming back leave every tick as it was, and the list still yours",
                   both && before == std::set<std::string>{names[1]} && !gone && !back && whileGone == 0 && tickedOn(app, 1) == before && allYours && hint == "Worth it only",
                   format("both ticked %d, %d listed while gone; ", both, whileGone) + (gone ? gone.message() + "; " : "") + (back ? back.message() + "; " : "") + "ticked before " + listOf(before) + "; " + said +
                       "Y says " + hint);
        }
        ticksTidy();
    };

    // Installing with "Once a file is installed: Delete it" deletes the files the person chose, so a Game files list it empties is emptied by
    // them, as deleting the games one at a time does: ticking is handed back, and a game found next is ticked as on a fresh list.
    auto ticksInstalledDeleted = [&] {
        ticksFresh();
        std::string file = ticksFolders + "/a game.nsp", here = root + "/console_ticks_install";
        linkOrCopy(nsps[2], file);
        ticksSettings("measureall=0\nhidesmall=0\ninstallgamefiles=1\ndeleteinstalled=1\n");
        sys::removeTree(here);
        {
            SimConsole console(here, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            auto only = [&] {
                App::FullRow found;
                for (auto& row : app.snapshot().all) {
                    if (row.tab == 1)
                        found = row;
                }
                return found;
            };
            if (only().ticked)
                person.press(ButtonA);
            person.press(ButtonA);
            App::FullRow chosen = only();
            person.press(ButtonX);
            std::string results = ticksResults(person, app);
            bool deleted = !sys::exists(file);
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            int left = 0;
            for (auto& row : app.snapshot().all)
                left += row.tab == 1 && row.visible ? 1 : 0;
            std::string next = ticksGame(ticksFolders, 97, 2u << 20, true);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return fullRow(app, 1, next).hasEstimate; }, 60);
            person.waitUntilIdle();
            person.settle();
            App::FullRow fresh = fullRow(app, 1, next);
            std::string hint = app.snapshot().tickHint;
            report("ticks: Game files emptied by installing with Delete it hand ticking back, so a game found next is ticked as on a fresh list",
                   chosen.ticked && chosen.yours && deleted && left == 0 && fresh.hasEstimate && fresh.ticked && !fresh.yours && hint != "Worth it only",
                   chosen.name + format(": ticked %d, yours %d; ", chosen.ticked, chosen.yours) + results + format("; deleted %d, %d left; ", deleted, left) +
                       fresh.name + format(": looked at %d, ticked %d, yours %d; Y says ", fresh.hasEstimate, fresh.ticked, fresh.yours) + hint);
        }
        sys::removeTree(here);
        ticksTidy();
    };

    // One file holding the updates of two games, with "Once a file is installed: Delete it": installing only one game leaves the file, as the
    // other game's update in it isn't installed yet, and that game keeps it. Installing both deletes it.
    auto sharedUpdateKept = [&] {
        std::string shared = ticksFolders + "/two updates.nsp", here = root + "/console_shared_update";
        auto prepare = [&] {
            ticksFresh();
            linkOrCopy(nsps[2], ticksFolders + "/game a.nsp");
            linkOrCopy(nsps[0], ticksFolders + "/game c.nsp");
            std::vector<std::pair<std::string, SourcePtr>> files;
            for (auto& path : {nsps[3], nsps[1]}) {
                auto archive = std::make_shared<FileArchive>(path);
                for (auto& entry : archive->entries())
                    files.emplace_back(entry.name, archive->open(entry));
            }
            SourcePtr both = buildPfs0(files);
            sys::File out(shared, sys::File::Mode::Create);
            Bytes chunk(4 << 20);
            for (i64 at = 0; at < both->length(); at += (i64)chunk.size()) {
                size_t count = (size_t)std::min<i64>((i64)chunk.size(), both->length() - at);
                both->read(at, chunk.data(), count);
                out.write(at, chunk.data(), count);
            }
            ticksSettings("measureall=0\nhidesmall=0\ninstallgamefiles=1\ndeleteinstalled=1\n");
            sys::removeTree(here);
        };
        auto rowNamed = [](App& app, const std::string& part) {
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1 && row.name.find(part) != std::string::npos)
                    return row;
            }
            return App::FullRow();
        };
        // Installs what's ticked once the games given are ticked and the rest unticked, and says what came of it.
        auto install = [&](const std::vector<std::string>& which, std::string& said) {
            SimConsole console(here, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            App::FullRow a = rowNamed(app, "LZ Test"), c = rowNamed(app, "ANIMAL");
            bool sharing = app::fileNameOf(a.updateFile) == "two updates.nsp" && app::fileNameOf(c.updateFile) == "two updates.nsp";
            for (auto* game : {&a, &c}) {
                bool wanted = std::any_of(which.begin(), which.end(), [&](const std::string& part) { return game->name.find(part) != std::string::npos; });
                ticksOnGame(person, app, game->name);
                if (rowNamed(app, game->name).ticked != wanted)
                    person.press(ButtonA);
            }
            person.press(ButtonX);
            said = ticksResults(person, app) + "; ";
            App::FullRow left = rowNamed(app, "ANIMAL");
            said += format("sharing %d; ", sharing) + left.name + ": update file " + app::fileNameOf(left.updateFile) + format(", has its update %d", left.hasUpdate);
            return std::make_pair(sharing, left);
        };
        prepare();
        std::string onlyA, both;
        auto [sharingFirst, cAfter] = install({"LZ Test"}, onlyA);
        bool keptAfterA = sys::exists(shared);
        report("installing one game, a file holding another game's update too stays, and that game keeps its update",
               sharingFirst && keptAfterA && cAfter.hasUpdate && app::fileNameOf(cAfter.updateFile) == "two updates.nsp", onlyA + format("; the file kept %d", keptAfterA));
        prepare();
        bool sharingBoth = install({"LZ Test", "ANIMAL"}, both).first;
        report("installing both games, the file holding both their updates is deleted", sharingBoth && !sys::exists(shared), both);
        sys::removeTree(here);
        ticksTidy();
    };

    // A file holding the updates of two games goes, with "Once a file is installed: Delete it", once each update in it is on the console at its
    // version or newer: its games installed in two jobs, the other game on the console already, or the other game installed with a newer update
    // from another file. Each time, Game files is left empty and hands ticking back, so a game found next is ticked as on a fresh list.
    auto sharedUpdateGone = [&] {
        const char* dlcInputs = getenv("HBP_TEST_DLC_INPUTS");
        std::string shared = ticksFolders + "/two updates.nsp", here = root + "/console_shared_gone";
        auto prepare = [&] {
            ticksFresh();
            std::vector<std::pair<std::string, SourcePtr>> files;
            for (auto& path : {nsps[3], nsps[1]}) {
                auto archive = std::make_shared<FileArchive>(path);
                for (auto& entry : archive->entries())
                    files.emplace_back(entry.name, archive->open(entry));
            }
            SourcePtr both = buildPfs0(files);
            sys::File out(shared, sys::File::Mode::Create);
            Bytes chunk(4 << 20);
            for (i64 at = 0; at < both->length(); at += (i64)chunk.size()) {
                size_t count = (size_t)std::min<i64>((i64)chunk.size(), both->length() - at);
                both->read(at, chunk.data(), count);
                out.write(at, chunk.data(), count);
            }
            ticksSettings("measureall=0\nhidesmall=0\ninstallgamefiles=1\ndeleteinstalled=1\n");
            sys::removeTree(here);
        };
        // In one session, each job installs the games named, ticked by hand, with the rest unticked. Then the list is looked through again, and a
        // game found next shows whether ticking was handed back.
        auto run = [&](const std::string& what, const std::function<void(SimConsole&)>& setup, const std::vector<std::vector<std::string>>& jobs, int next) {
            SimConsole console(here, keyset);
            setup(console);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            std::string said;
            for (auto& which : jobs) {
                std::vector<std::string> names;
                for (auto& row : app.snapshot().all) {
                    if (row.tab == 1 && row.visible)
                        names.push_back(row.name);
                }
                for (auto& name : names) {
                    bool wanted = std::any_of(which.begin(), which.end(), [&](const std::string& part) { return name.find(part) != std::string::npos; });
                    if (!ticksOnGame(person, app, name))
                        continue;
                    bool ticked = fullRow(app, 1, name).ticked;
                    if (wanted && ticked)
                        person.press(ButtonA);
                    if (wanted || ticked)
                        person.press(ButtonA);
                }
                person.press(ButtonX);
                said += ticksResults(person, app) + format("; the file %s; ", sys::exists(shared) ? "kept" : "deleted");
            }
            bool gone = !sys::exists(shared);
            chooseInMenu(person, app, "Refresh the list");
            person.waitUntilIdle();
            person.settle();
            int left = 0;
            for (auto& row : app.snapshot().all)
                left += row.tab == 1 && row.visible ? 1 : 0;
            std::string found = ticksGame(ticksFolders, next, 2u << 20, true);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return fullRow(app, 1, found).hasEstimate; }, 60);
            person.waitUntilIdle();
            person.settle();
            App::FullRow fresh = fullRow(app, 1, found);
            std::string hint = app.snapshot().tickHint;
            report(what, gone && left == 0 && fresh.hasEstimate && fresh.ticked && !fresh.yours && hint != "Worth it only",
                   said + format("%d left; ", left) + fresh.name + format(": ticked %d, yours %d; Y says ", fresh.ticked, fresh.yours) + hint);
        };
        auto none = [](SimConsole&) {};
        prepare();
        linkOrCopy(nsps[2], ticksFolders + "/game a.nsp");
        linkOrCopy(nsps[0], ticksFolders + "/game c.nsp");
        run("installed one job at a time, the file holding both games' updates goes with the second, and the emptied list hands ticking back", none,
            {{"LZ Test"}, {"ANIMAL"}}, 101);
        prepare();
        linkOrCopy(nsps[2], ticksFolders + "/game a.nsp");
        run("with the other game on the console already at its update's version, installing one game deletes the file, and the list hands ticking back",
            [&](SimConsole& console) {
                console.install({nsps[0], nsps[1]}, Storage::Sd);
                appearance(console);
            },
            {{"LZ Test"}}, 102);
        if (dlcInputs && *dlcInputs && sys::exists(std::string(dlcInputs) + "/update_v2.nsp")) {
            prepare();
            linkOrCopy(nsps[2], ticksFolders + "/game a.nsp");
            linkOrCopy(nsps[0], ticksFolders + "/game c.nsp");
            linkOrCopy(std::string(dlcInputs) + "/update_v2.nsp", ticksFolders + "/game a v2.nsp");
            run("with one game's newer update in another file, installing both deletes the file holding the older one, and the list hands ticking back", none,
                {{"LZ Test", "ANIMAL"}}, 103);
        } else {
            printf("  skipped: a newer update from another file needs HBP_TEST_DLC_INPUTS, from make_patch_test.py's dlcs\n");
        }
        sys::removeTree(here);
        ticksTidy();
    };

    // A file holding an update stays, with "Once a file is installed: Delete it", while that update isn't on the console's own storage: when only
    // the game's DLC is installed, at the update's version, now or in an earlier job; when the game was installed and then uninstalled; and when
    // the game is only on a game card.
    auto sharedUpdateStays = [&] {
        std::string here = root + "/console_shared_stays", made = root + "/shared stays made";
        // One NSP holding the files given as they are, except a title given a version, which is rebuilt at that version first.
        auto pack = [&](const std::string& to, const std::vector<std::pair<std::string, u32>>& from) {
            std::vector<std::pair<std::string, SourcePtr>> files;
            int rebuilt = 0;
            for (auto& [path, version] : from) {
                std::string source = path;
                if (version) {
                    sys::makeDirectories(made);
                    source = made + format("/rebuilt %d.nsp", rebuilt++);
                    TitleSet set(keyset);
                    set.add(std::make_shared<FileArchive>(path));
                    set.group();
                    TitleJob& job = set.jobs.at(0);
                    job.main->meta.version = version;
                    ConvertOptions options;
                    options.compress = false;
                    NspOutput nsp(source, (int)job.contents.size(), 0, true);
                    TitleConverter(options, keyset).run(job, nsp);
                }
                auto archive = std::make_shared<FileArchive>(source);
                for (auto& entry : archive->entries())
                    files.emplace_back(entry.name, archive->open(entry));
            }
            SourcePtr all = buildPfs0(files);
            sys::File out(to, sys::File::Mode::Create);
            Bytes chunk(4 << 20);
            for (i64 at = 0; at < all->length(); at += (i64)chunk.size()) {
                size_t count = (size_t)std::min<i64>((i64)chunk.size(), all->length() - at);
                all->read(at, chunk.data(), count);
                out.write(at, chunk.data(), count);
            }
        };
        auto prepare = [&] {
            ticksFresh();
            sys::removeTree(made);
            sys::removeTree(here);
            ticksSettings("measureall=0\nhidesmall=0\ninstallgamefiles=1\ndeleteinstalled=1\n");
        };
        // Ticks by hand only the rows on Game files that `wanted` picks, unticking the rest, and installs them: what came of it.
        auto installOnly = [&](Person& person, App& app, const std::function<bool(const App::RowView&)>& wanted) {
            int count = (int)app.snapshot().rows.size();
            for (int i = 0; i < count; i++) {
                while (app.snapshot().focus != i)
                    person.press(app.snapshot().focus < i ? ButtonDown : ButtonUp);
                App::RowView row = app.snapshot().rows[(size_t)i];
                bool want = wanted(row);
                if (want && row.ticked)
                    person.press(ButtonA);
                if (want || row.ticked)
                    person.press(ButtonA);
            }
            person.press(ButtonX);
            return ticksResults(person, app);
        };
        auto open = [&](SimConsole& console, const std::function<void(Person&, App&)>& then) {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            then(person, app);
        };

        // The game installed at v0, its update and its DLC, both v65536, in one file, and only the DLC installed. Then another game is
        // installed from a file holding its update and the first game's.
        prepare();
        std::string withDlc = ticksFolders + "/update and dlc.nsp", twoUpdates = ticksFolders + "/two updates.nsp";
        pack(withDlc, {{nsps[3], 0}, {nsps[4], 65536}});
        {
            SimConsole console(here, keyset);
            console.install({nsps[2]}, Storage::Sd);
            appearance(console);
            open(console, [&](Person& person, App& app) {
                std::string first = installOnly(person, app, [](const App::RowView& row) { return row.detail.find("installed game") == std::string::npos; });
                bool kept = sys::exists(withDlc);
                report("installing only a game's DLC, the file holding the DLC and the game's update stays", kept, first);
                linkOrCopy(nsps[0], ticksFolders + "/game c.nsp");
                pack(twoUpdates, {{nsps[3], 0}, {nsps[1], 0}});
                chooseInMenu(person, app, "Refresh the list");
                person.waitUntilIdle();
                person.settle();
                std::string second = installOnly(person, app, [](const App::RowView& row) { return row.name.find("ANIMAL") != std::string::npos; });
                report("and installing another game next, a file holding its update and the first game's stays too", sys::exists(twoUpdates), second);
            });
        }

        // A game installed, then uninstalled, and then another game installed from a file holding both games' updates.
        prepare();
        linkOrCopy(nsps[2], ticksFolders + "/game a.nsp");
        linkOrCopy(nsps[0], ticksFolders + "/game c.nsp");
        pack(twoUpdates, {{nsps[3], 0}, {nsps[1], 0}});
        {
            SimConsole console(here, keyset);
            appearance(console);
            open(console, [&](Person& person, App& app) {
                std::string first = installOnly(person, app, [](const App::RowView& row) { return row.name.find("LZ Test") != std::string::npos; });
                goToTab(person, app, 0);
                person.waitUntilIdle();
                chooseInMenu(person, app, "Refresh the list");
                bool listed = person.waitFor([&] { return !fullRow(app, 0, "LZ Test").name.empty(); }, 60);
                person.waitUntilIdle();
                person.settle();
                bool uninstalled = false;
                if (listed && ticksOnGame(person, app, "LZ Test")) {
                    chooseInMenu(person, app, "Uninstall this game");
                    person.press(ButtonRight);
                    person.press(ButtonA);
                    person.waitUntilIdle();
                    person.press(ButtonA);
                    person.waitUntilIdle();
                    uninstalled = fullRow(app, 0, "LZ Test").name.empty();
                }
                goToTab(person, app, 1);
                person.waitUntilIdle();
                person.settle();
                std::string second = installOnly(person, app, [](const App::RowView& row) { return row.name.find("ANIMAL") != std::string::npos; });
                report("a game installed and then uninstalled doesn't count as installed: the file holding its update and another game's stays",
                       uninstalled && sys::exists(twoUpdates), first + format("; listed %d, uninstalled %d; ", listed, uninstalled) + second);
            });
        }

        // A game installed, then gone from the console without the app knowing, with no Refresh, and another game installed from a file
        // holding both games' updates.
        prepare();
        linkOrCopy(nsps[2], ticksFolders + "/game a.nsp");
        linkOrCopy(nsps[0], ticksFolders + "/game c.nsp");
        pack(twoUpdates, {{nsps[3], 0}, {nsps[1], 0}});
        {
            SimConsole console(here, keyset);
            appearance(console);
            open(console, [&](Person& person, App& app) {
                std::string first = installOnly(person, app, [](const App::RowView& row) { return row.name.find("LZ Test") != std::string::npos; });
                std::vector<u64> gone = console.listApplications();
                for (u64 application : gone)
                    console.setRecords(application, {});
                std::string second = installOnly(person, app, [](const App::RowView& row) { return row.name.find("ANIMAL") != std::string::npos; });
                report("a game gone from the console without the app knowing doesn't count as installed: the file holding its update and another game's stays",
                       gone.size() == 1 && sys::exists(twoUpdates), first + format("; %d gone; ", (int)gone.size()) + second);
            });
        }

        // Whether the console lists any game with a record of that kind on that storage.
        auto hasRecord = [](SimConsole& console, u8 type, Storage storage) {
            for (u64 application : console.listApplications()) {
                for (auto& record : console.records(application)) {
                    if (record.first.type == type && record.second == storage)
                        return true;
                }
            }
            return false;
        };

        // Another game played from its game card, with its update downloaded to the SD card, and a game installed from a file holding both
        // games' updates: both updates are on the console now, so the file goes.
        prepare();
        linkOrCopy(nsps[2], ticksFolders + "/game a.nsp");
        pack(twoUpdates, {{nsps[3], 0}, {nsps[1], 0}});
        {
            SimConsole console(here, keyset);
            console.install({nsps[0]}, Storage::GameCard);
            console.install({nsps[1]}, Storage::Sd);
            appearance(console);
            bool split = hasRecord(console, Cnmt::MetaApplication, Storage::GameCard) && hasRecord(console, Cnmt::MetaPatch, Storage::Sd);
            open(console, [&](Person& person, App& app) {
                std::string said = installOnly(person, app, [](const App::RowView& row) { return row.name.find("LZ Test") != std::string::npos; });
                report("a game on its game card with its update downloaded to the SD card has that update: the file holding it and the installed game's goes",
                       split && !sys::exists(twoUpdates), said + format("; game on its card and update on the SD card %d", split));
            });
        }

        // Another game archived, its records left with nothing installed behind them, and a game installed from a file holding both games'
        // updates: the archived game's update isn't on the console, so the file stays.
        prepare();
        linkOrCopy(nsps[2], ticksFolders + "/game a.nsp");
        pack(twoUpdates, {{nsps[3], 0}, {nsps[1], 0}});
        {
            SimConsole console(here, keyset);
            console.install({nsps[0], nsps[1]}, Storage::Sd);
            appearance(console);
            bool archived = false;
            for (u64 application : console.listApplications()) {
                console.archive(application);
                auto left = console.describe(application);
                archived = left.metas.empty() && left.emptyRecords.size() == 2;
            }
            open(console, [&](Person& person, App& app) {
                std::string said = installOnly(person, app, [](const App::RowView& row) { return row.name.find("LZ Test") != std::string::npos; });
                report("an archived game, its records left with nothing behind them, doesn't have its update: the file holding it and the installed game's stays",
                       archived && sys::exists(twoUpdates), said + format("; archived %d", archived));
            });
        }

        // Another game's base installed by another tool cut down to need its update (the Compacted mark), at its update's version with no
        // update installed, and a game installed from a file holding both games' updates: that base doesn't have its update, so the file stays.
        prepare();
        linkOrCopy(nsps[0], ticksFolders + "/game c.nsp");
        pack(twoUpdates, {{nsps[3], 0}, {nsps[1], 0}});
        {
            SimConsole console(here, keyset);
            std::string cutDown = made + "/cut down.nsp";
            pack(cutDown, {{nsps[2], 65536}});
            console.install({cutDown}, Storage::Sd);
            appearance(console);
            bool marked = false;
            for (u64 application : console.listApplications()) {
                for (auto& meta : console.describe(application).metas) {
                    Bytes record = meta.key.type == Cnmt::MetaApplication && meta.key.version == 65536 ? console.getMeta(meta.storage, meta.key) : Bytes();
                    if (record.size() >= 8) {
                        record[6] |= Cnmt::AttributeCompacted;
                        console.setMeta(meta.storage, meta.key, record);
                        marked = true;
                    }
                }
            }
            marked = marked && !hasRecord(console, Cnmt::MetaPatch, Storage::Sd);
            open(console, [&](Person& person, App& app) {
                std::string said = installOnly(person, app, [](const App::RowView& row) { return row.name.find("ANIMAL") != std::string::npos; });
                report("a base game cut down to need its update, at the update's version, doesn't have it: the file holding it and the installed game's stays",
                       marked && sys::exists(twoUpdates), said + format("; marked %d", marked));
            });
        }

        // Another game on a game card at its update's version, and a game installed from a file holding both games' updates.
        prepare();
        linkOrCopy(nsps[2], ticksFolders + "/game a.nsp");
        pack(twoUpdates, {{nsps[3], 0}, {nsps[1], 0}});
        {
            SimConsole console(here, keyset);
            console.install({nsps[0], nsps[1]}, Storage::GameCard);
            appearance(console);
            open(console, [&](Person& person, App& app) {
                std::string said = installOnly(person, app, [](const App::RowView& row) { return row.name.find("LZ Test") != std::string::npos; });
                report("a game only on a game card doesn't count as installed: the file holding its update and the installed game's stays", sys::exists(twoUpdates),
                       said);
            });
        }
        sys::removeTree(made);
        sys::removeTree(here);
        ticksTidy();
    };

    // An update and DLC installed without their game can't be done, so they're unticked, and they wait for a first look until their game is
    // installed. Another game ticked by hand makes the list yours, so once their game is installed and their first look comes, they stay
    // unticked: a tick that came by itself on a list that's yours would be one nobody saw.
    auto ticksBlockedNoLook = [&] {
        ticksFresh();
        // What each game saves, remembered as measured, so the app ticks each of them once it can.
        {
            auto console = freshConsole();
            ticksSettings("measureall=0\n");
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 0);
            person.waitUntilIdle();
        }
        changeAnswers([](std::vector<long long>& f) {
            f[1] = f[0] * 8 / 10;
            f[6] = 1;
        });
        std::string here = root + "/console_ticks_base";
        sys::removeTree(here);
        {
            SimConsole console(here, keyset);
            console.install({nsps[0], nsps[1]}, Storage::Sd);
            console.install({nsps[3], nsps[4]}, Storage::Sd);
            appearance(console);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 0);
            person.waitUntilIdle();
            person.settle();
            std::string lone, other;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 0)
                    (row.blocked ? lone : other) = row.blocked ? row.key : row.name;
            }
            auto byKey = [&](const std::string& key) {
                for (auto& row : app.snapshot().all) {
                    if (row.tab == 0 && row.key == key)
                        return row;
                }
                return App::FullRow();
            };
            App::FullRow before = byKey(lone);
            ticksOnGame(person, app, other);
            person.press(ButtonA);
            console.install({nsps[2]}, Storage::Sd);
            appearance(console);
            chooseInMenu(person, app, "Refresh the list");
            person.waitFor([&] { return byKey(lone).hasEstimate; }, 60);
            person.waitUntilIdle();
            person.settle();
            App::FullRow after = byKey(lone);
            report("ticks: a game that couldn't be done when the list became yours stays unticked once it can be and has its first look",
                   !lone.empty() && !before.ticked && !before.hasEstimate && !after.blocked && after.hasEstimate && !after.ticked && after.yours,
                   before.name + format(": blocked %d, ticked %d, looked at %d; then ", before.blocked, before.ticked, before.hasEstimate) + after.name +
                       format(": blocked %d, ticked %d, looked at %d, yours %d", after.blocked, after.ticked, after.hasEstimate, after.yours));
        }
        sys::removeTree(here);
        ticksTidy();
    };

    // A game its makers compressed is only made again when it's ticked by hand, so one still to be read in full isn't a game that ticking another
    // stops being ticked by itself: with Thorough analysis, and that the only game still to be read, the note isn't said.
    auto ticksNoteMakers = [&] {
        ticksFresh();
        auto console = freshConsole();
        ticksSettings("measureall=0\n");
        std::string makersKey, other;
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 0);
            person.waitUntilIdle();
            for (auto& row : app.snapshot().all) {
                if (row.tab != 0)
                    continue;
                if (row.name.find("LZ") != std::string::npos)
                    makersKey = row.key;
                else
                    other = row.name;
            }
        }
        changeAnswers([](std::vector<long long>& f) {
            f[1] = f[0] * 8 / 10;
            f[6] = 1;
        });
        changeAnswers([](std::vector<long long>& f) {
            f[6] = 0;
            if (f.size() > 8)
                f[8] = 1;
        }, makersKey + "|");
        ticksSettings("measureall=1\n");
        _putenv_s("HBP_TEST_SLOW_MEASURE", "600000");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 0);
            bool measuring = person.waitFor([&] { return app.snapshot().measuring && app.snapshot().tab == 0; }, 120);
            person.settle();
            App::FullRow theirs;
            for (auto& row : app.snapshot().all) {
                if (row.tab == 0 && row.key == makersKey)
                    theirs = row;
            }
            ticksOnGame(person, app, other);
            person.press(ButtonA);
            std::string said = app.snapshot().toast;
            report("ticks: a game its makers compressed, still to be read in full, doesn't make ticking another game say nothing else gets ticked",
                   measuring && !makersKey.empty() && theirs.unmeasured && !theirs.ticked && said != ticksNote,
                   theirs.name + format(": measuring %d, still to be read %d, ticked %d; said ", measuring, theirs.unmeasured, theirs.ticked) + said);
        }
        _putenv_s("HBP_TEST_SLOW_MEASURE", "");
        ticksTidy();
    };

    // Details and Look inside: an installed game's facts, then what it's made of, its icon as a picture, a file of another kind as its bytes
    // and on the whole screen, saving it to the SD card, finding a file by name, and a game file looked inside too.
    auto lookingInside = [&] {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        platform.system = 17u << 26;
        // The app's output on the SD card, as on the console, where the list of game files looks.
        platform.output = root + "/sd/app output";
        // A file of a game with its own icon, on the SD card, to look inside too.
        std::string file = root + "/sd/games/look inside.nsp";
        {
            Bytes whole = readWhole(nsps[0]);
            sys::File out(file, sys::File::Mode::Create);
            out.write(0, whole.data(), whole.size());
        }
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToTab(person, app, 0);
        person.waitUntilIdle();
        // To the game named, on the list shown: the first whose detail says so, when there's one to go by.
        auto goToGame = [&](const std::string& name, const std::string& detail) {
            auto rows = app.snapshot().rows;
            int at = -1;
            for (int i = 0; i < (int)rows.size(); i++) {
                if (!containsNoCase(rows[(size_t)i].name, name))
                    continue;
                if (at < 0 || (!detail.empty() && containsNoCase(rows[(size_t)i].detail, detail))) {
                    at = i;
                    if (detail.empty() || containsNoCase(rows[(size_t)i].detail, detail))
                        break;
                }
            }
            for (int step = 0; at >= 0 && step < 200 && app.snapshot().focus != at; step++)
                person.press(app.snapshot().focus < at ? ButtonDown : ButtonUp);
            return at >= 0;
        };
        report("the game with an icon of its own is on the list", goToGame("ANIMAL WELL", ""));
        auto joinedUp = [](const std::vector<std::string>& lines) {
            std::string all;
            for (auto& line : lines)
                all += line + "; ";
            return all;
        };
        auto goToEntry = [&](const std::string& part) {
            auto entries = app.snapshot().insideEntries;
            for (int i = 0; i < (int)entries.size(); i++) {
                if (!containsNoCase(entries[(size_t)i], part))
                    continue;
                while (app.snapshot().insideFocus != i)
                    person.press(app.snapshot().insideFocus < i ? ButtonDown : ButtonUp);
                return true;
            }
            return false;
        };
        auto previewed = [&] { return person.waitFor([&] { return app.snapshot().insidePreviewReady; }, 120); };

        chooseInMenu(person, app, "Details");
        report("Details opens from + and This game", app.snapshot().screen == "Details", app.snapshot().screen);
        bool ready = person.waitFor([&] { return app.snapshot().insideReady; }, 120);
        App::Snapshot s = app.snapshot();
        std::string facts = joinedUp(s.details);
        report("and says what's in it, where it is, what it needs and what compressing it does", ready && s.insideProblem.empty() &&
               facts.find("What's in it: Game ID: ") != std::string::npos && facts.find("On the console: Where: ") != std::string::npos &&
               facts.find("What's wrong: System: Needs ") != std::string::npos && facts.find("yours is 17.0.0") != std::string::npos &&
               (facts.find("Compressing it: ") != std::string::npos || facts.find("Updates: ") != std::string::npos), s.insideProblem + " " + facts);
        report("with the one figure that decides", s.detailsState.size() > 4, s.detailsState);
        // The pretend console is on 17.0.0 and the game needs newer: that comes first, with what to do, and the size isn't said again.
        report("what's wrong comes first, with what to do", facts.rfind("What's wrong: System: Needs ", 0) == 0 && facts.find("Update the console to play it") != std::string::npos,
               facts.substr(0, 160));
        report("and what it saves is said once, by the figure", facts.find("Compressing it: Saves") == std::string::npos && facts.find("Takes: ") == std::string::npos, facts);
        person.shot("real_details_installed");

        person.press(ButtonA);
        report("A looks inside", app.snapshot().screen == "Inside", app.snapshot().screen);
        previewed();
        s = app.snapshot();
        std::string top = joinedUp(s.insideEntries);
        // This one keeps all its data in its program, so it has no game data of its own.
        report("its parts are folders, named for what they're for, in the same order as any game's", top.rfind("Program | Folder", 0) == 0 &&
               top.find("Icons and names | Folder") != std::string::npos && top.find("Start-up logo | Folder") != std::string::npos, top);
        report("and the one under the pointer is shown beside them, as what it's made of", s.previewKind == "Folder" && s.previewChips.size() >= 3, s.previewKind);
        person.shot("real_inside_top");

        // Its legal notices, which are text, shown with their lines numbered, the way any text in a game is.
        if (goToEntry("Legal notices |")) {
            person.press(ButtonA);
            person.waitFor([&] { return app.snapshot().insidePath == "Legal notices"; }, 30);
            auto entries = app.snapshot().insideEntries;
            bool text = false;
            for (size_t i = 0; i < entries.size() && !text; i++) {
                if (entries[i].find(" | Folder | ") != std::string::npos)
                    continue;
                goToEntry(entries[i].substr(0, entries[i].find(" | ")) + " |");
                previewed();
                text = app.snapshot().previewKind == "Text" && !app.snapshot().previewLines.empty();
            }
            report("text in a game is shown as text, its lines numbered", text, joinedUp(app.snapshot().insideEntries));
            person.shot("real_inside_text");
            person.press(ButtonB);
            person.waitFor([&] { return app.snapshot().insidePath.empty(); }, 30);
        }

        goToEntry("Icons and names |");
        previewed();
        report("a folder with a picture straight inside it shows the picture", app.snapshot().pictureW > 0, joinedUp(app.snapshot().previewChips));
        person.shot("real_inside_icons");
        person.press(ButtonA);
        person.waitFor([&] { return app.snapshot().insidePath == "Icons and names"; }, 30);
        goToEntry("icon_");
        bool picture = person.waitFor([&] {
            auto now = app.snapshot();
            return now.insidePreviewReady && now.previewKind == "Picture" && now.pictureW > 0;
        }, 60);
        report("a game's icon is shown as a picture", picture, app.snapshot().previewKind + ": " + joinedUp(app.snapshot().previewChips));
        person.shot("real_inside_icon");

        goToEntry("control.nacp");
        person.waitFor([&] { return app.snapshot().insidePreviewReady && app.snapshot().previewKind != "Picture"; }, 60);
        s = app.snapshot();
        report("a file of another kind is shown as its bytes", joinedUp(s.previewChips).find("as bytes") != std::string::npos ||
               joinedUp(s.previewChips).find("As bytes") != std::string::npos, joinedUp(s.previewChips));
        person.press(ButtonA);
        report("A shows all of it on the whole screen", app.snapshot().insideFull);
        person.shot("real_inside_bytes");
        person.press(ButtonB);
        report("and B goes back from there", !app.snapshot().insideFull && app.snapshot().screen == "Inside");

        person.press(ButtonX);
        bool saved = person.waitFor([&] { return !app.snapshot().insideSaving && !app.snapshot().insideSavedTo.empty(); }, 60);
        std::string to = app.snapshot().insideSavedTo;
        report("X saves it to the SD card, whole", saved && sys::exists(to) && sys::fileSize(to) == 0x4000, to);
        report("in a folder of its own, apart from where extracted games go", to.find("/Files from games/") != std::string::npos &&
               to.find("/extracted/") == std::string::npos, to);
        // A whole extracted game there, which anywhere else would be listed, for the list of game files to look over.
        std::string fromGames = to.substr(0, to.find("/Files from games/") + strlen("/Files from games"));
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps[0]));
            set.group();
            extractTitle(set.jobs.at(0), set, fromGames);
        }
        size_t inGame = to.find("/Icons and names");
        if (inGame != std::string::npos)
            sys::removeTree(to.substr(0, inGame));

        platform.typed = "NACP";
        person.press(ButtonY);
        s = app.snapshot();
        report("Y finds a file by name, from anywhere in the game", s.insidePath == "found: NACP" && !s.insideEntries.empty() &&
               s.insideEntries[0].rfind("control.nacp", 0) == 0, s.insidePath + ": " + joinedUp(s.insideEntries));
        person.press(ButtonB);
        report("B goes back from what was found", app.snapshot().insidePath == "Icons and names", app.snapshot().insidePath);
        person.press(ButtonB);
        person.press(ButtonB);
        report("then up to the top, then to the details it was opened from", app.snapshot().screen == "Details", app.snapshot().screen);
        person.press(ButtonB);
        report("and from there to the list", app.snapshot().screen == "Main", app.snapshot().screen);

        goToTab(person, app, 1);
        person.waitUntilIdle();
        // Looked through again, what's in Files from games isn't listed, even shaped like an extracted game.
        chooseInMenu(person, app, "Refresh the list");
        person.waitUntilIdle();
        std::string fromThere;
        for (auto& row : app.snapshot().all) {
            if (row.mainFile.find("Files from games") != std::string::npos || row.extracted.find("Files from games") != std::string::npos)
                fromThere += row.name + "; ";
        }
        report("what Look inside saved is never listed as a game, whatever it looks like", fromThere.empty(), fromThere);
        sys::removeTree(fromGames);
        report("its file is on the list of game files", goToGame("ANIMAL WELL", "look inside"));
        chooseInMenu(person, app, "Look inside");
        ready = person.waitFor([&] { return app.snapshot().insideReady; }, 120);
        previewed();
        s = app.snapshot();
        top = joinedUp(s.insideEntries);
        report("a game file opens to look inside too, its parts in the same order", ready && s.insideProblem.empty() &&
               top.rfind("Program | Folder", 0) == 0, s.insideProblem + " " + top);
        person.shot("real_inside_file");
        person.press(ButtonB);
        report("and B goes straight back to the list it was opened from", app.snapshot().screen == "Main", app.snapshot().screen);
        healthy(*console, "after looking inside games");
        sys::removeFile(file);
        sys::removeTree(platform.output);
    };

    // A game card: its game is on the list of game files, said to be on the game card, and installs compressed beside it, while the card's
    // own copy and its records stay as they were. The Installed games list says where to install it from.
    auto gameCardTest = [&] {
        sys::renameFile(root + "/sd/games", root + "/games kept aside");
        // Copies made by the tests before are of the same game, and would be listed as it, from the SD card, which comes before the card.
        if (sys::isDirectory(root + "/output"))
            sys::renameFile(root + "/output", root + "/output kept aside");
        sys::removeTree(root + "/console13");
        sys::makeDirectories(root + "/sd/games");
        wipeData(root);
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\nminimumsaving=0\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\n");
        SimConsole console(root + "/console13", keyset);
        console.install({nsps[2]}, Storage::GameCard);
        appearance(console);
        u64 game = console.listApplications().at(0);
        auto onCard = [&] {
            std::vector<std::pair<MetaKey, Storage>> card;
            for (auto& record : console.records(game)) {
                if (record.second == Storage::GameCard)
                    card.push_back(record);
            }
            return card;
        };
        auto cardBefore = onCard();
        // The app is closed before the games are put back, as a folder with anything open in it can't be renamed.
        [&] {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            std::string installedSays;
            for (auto& row : app.snapshot().all)
                installedSays += row.tab == 0 ? row.name + ": " + row.second + "; " : "";
            report("on Installed games, the game card's game says where to install it from", installedSays.find("install it from Game files") != std::string::npos, installedSays);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            int at = -1;
            std::string listed;
            auto rows = app.snapshot().rows;
            for (int i = 0; i < (int)rows.size(); i++) {
                listed += rows[(size_t)i].name + " / " + rows[(size_t)i].detail + "; ";
                if (rows[(size_t)i].detail.find("On the game card") != std::string::npos)
                    at = i;
            }
            report("the game card's game is on the list of game files, said to be on the game card", at >= 0 && rows.size() == 1, listed);
            report("and it's been analyzed", at >= 0 && rows[(size_t)at].hasEstimate, listed);
            person.shot("real_game_card");
            if (at < 0)
                return;
            chooseInMenu(person, app, "Install this game");
            bool asked = person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            report("installing it asks first", asked, app.snapshot().dialog);
            person.press(ButtonA);
            person.waitUntilIdle();
            report("and it installs", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
            bool onSd = false;
            for (auto& meta : console.describe(game).metas)
                onSd = onSd || (meta.storage == Storage::Sd && meta.key.type == Cnmt::MetaApplication);
            report("compressed, on the SD card", onSd);
            report("and the game card's records are as they were", onCard() == cardBefore && !cardBefore.empty());
            std::string problem = console.checkConsistent(keyset);
            report("everything is whole, the card's copy too", problem.empty(), problem);
            // B goes back, as everywhere, and A does what's under the pointer, of which there's nothing on the results.
            person.pressAsIs(ButtonA);
            report("on the results, A does nothing", app.snapshot().screen == "Results", app.snapshot().screen);
            person.pressAsIs(ButtonB);
            report("and B goes back to the list", app.snapshot().screen == "Main", app.snapshot().screen);
        }();
        sys::removeTree(root + "/sd/games");
        sys::renameFile(root + "/games kept aside", root + "/sd/games");
        sys::removeTree(root + "/output");
        if (sys::isDirectory(root + "/output kept aside"))
            sys::renameFile(root + "/output kept aside", root + "/output");
        sys::removeTree(root + "/console13");
        startOver(root);
    };

    // The home menu's list of installed games lost, as when the console found it damaged and made it afresh, with every game still installed.
    // The app finds them, says how many, and puts each back on the list with its update and DLC, as installing it did.
    auto bringBackTest = [&] {
        using Records = std::vector<std::tuple<u64, u32, int, int>>;
        auto recordsOf = [](SimConsole& console) {
            std::map<u64, Records> all;
            for (u64 application : console.listApplications()) {
                for (auto& record : console.records(application))
                    all[application].emplace_back(record.first.id, record.first.version, (int)record.first.type, (int)record.second);
                std::sort(all[application].begin(), all[application].end());
            }
            return all;
        };
        auto loseTheList = [&](SimConsole& console) {
            for (u64 application : console.listApplications())
                console.setRecords(application, {});
        };
        // Whatever else is said as it opens goes first, such as what a power cut left, each a moment after the one before is closed. So this is
        // what's asked once it's open and idle, if it is asked: nothing more said for a few seconds means nothing more to say.
        auto askedToBringBack = [&](Person& person, App& app) {
            person.waitUntilIdle();
            for (int i = 0; i < 8; i++) {
                if (!person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 5))
                    return false;
                std::string title = app.snapshot().dialog;
                if (title == "Games missing from the home menu" || title == "Missing from the home menu")
                    return true;
                person.press(ButtonB);
            }
            return false;
        };
        auto installedRows = [](App& app) {
            int rows = 0;
            for (auto& row : app.snapshot().all)
                rows += row.tab == 0 ? 1 : 0;
            return rows;
        };

        // Nothing missing: nothing asked.
        {
            auto console = freshConsole();
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            report("bring back: with every game on the home menu, nothing is asked", !askedToBringBack(person, app), app.snapshot().dialog);
        }

        // The list lost: asked, Not now changes nothing and it's asked again next time, and then every game comes back as it was.
        {
            auto console = freshConsole();
            auto before = recordsOf(*console);
            loseTheList(*console);
            {
                HostPlatform platform(root, keys, console.get());
                App app(platform);
                app.start();
                Person person(app, shots);
                bool asked = askedToBringBack(person, app);
                std::string text = app.snapshot().dialogText;
                report("bring back: with the home menu's list lost, it asks", asked, app.snapshot().dialog);
                report("and says how many games", text.find(format("%d games are installed, but the home menu doesn't show them", (int)before.size())) != std::string::npos, text);
                person.shot("bring_back_asked");
                person.press(ButtonB);
                person.settle();
                report("Not now changes nothing", console->listApplications().empty());
            }
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            report("and opened again, it asks again", askedToBringBack(person, app), app.snapshot().dialog);
            person.press(ButtonA);
            person.waitUntilIdle();
            report("bringing them back finishes", app.snapshot().resultsTitle == "Finished" && app.snapshot().resultsDetail == format("All %d games are back on the home menu.", (int)before.size()),
                   app.snapshot().resultsTitle + ": " + app.snapshot().resultsDetail);
            person.shot("bring_back_done");
            auto after = recordsOf(*console);
            report("every game's list is as installing it left it: the game, its update and DLC, each where it is", after == before && !before.empty(),
                   format("%d games before, %d after", (int)before.size(), (int)after.size()));
            healthy(*console, "brought back");
            person.press(ButtonB);
            person.waitUntilIdle();
            person.settle();
            report("and they're on the list of installed games again", installedRows(app) == (int)before.size(), format("%d rows", installedRows(app)));
        }

        // The console turns one down: those before it stay back, it says so plainly, and next time the rest come back.
        {
            auto console = freshConsole();
            auto before = recordsOf(*console);
            loseTheList(*console);
            console->refuseRecordsFrom(2);
            {
                HostPlatform platform(root, keys, console.get());
                App app(platform);
                app.start();
                Person person(app, shots);
                askedToBringBack(person, app);
                person.press(ButtonA);
                person.waitUntilIdle();
                auto s = app.snapshot();
                report("bring back: turned down at the second game, it says the first is back", s.resultsTitle == "Not all of them came back" &&
                       s.resultsDetail.find(format("1 of %d games is back", (int)before.size())) == 0 && s.resultsAdvice.find("Restart the console") == 0,
                       s.resultsTitle + ": " + s.resultsDetail + " " + s.resultsAdvice);
                report("and only that one is", console->listApplications().size() == 1);
                person.shot("bring_back_refused");
            }
            console->refuseRecordsFrom(0);
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            bool asked = askedToBringBack(person, app);
            int rest = (int)before.size() - 1;
            report("opened again, it asks about the rest", asked && app.snapshot().dialogText.find(rest == 1 ? std::string("A game is installed") : format("%d games are installed", rest)) == 0,
                   app.snapshot().dialog + ": " + app.snapshot().dialogText);
            person.press(ButtonA);
            person.waitUntilIdle();
            report("and then every game is back as it was", recordsOf(*console) == before);
        }

        // What's installed can't be read, as with an SD card the system turns down: putting back half of a game's parts would leave it broken
        // and off the list of missing games for good, so nothing is offered.
        {
            auto console = freshConsole();
            loseTheList(*console);
            console->partsRefused = true;
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            report("bring back: with what's installed unreadable, nothing is offered", !askedToBringBack(person, app), app.snapshot().dialog);
            report("and nothing changes", console->listApplications().empty());
        }

        // A power cut while a game was being swapped, and the list lost too: what the journal says is finished first, and the rest come back.
        {
            auto console = freshConsole();
            {
                HostPlatform platform(root, keys, console.get());
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                person.press(ButtonX);
                person.press(ButtonA);
                person.waitFor([&] { return app.snapshot().label.find("Swapping") == 0 || !app.busy(); }, 1200);
                console->losePowerAt(1);
                person.waitUntilIdle();
            }
            console->losePowerAt(0);
            report("bring back: a power cut while swapping leaves a journal", sys::exists(root + "/data/journal/journal.txt"));
            loseTheList(*console);
            auto restarted = std::make_unique<SimConsole>(consoleFolder, keyset);
            appearance(*restarted);
            HostPlatform platform(root, keys, restarted.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            bool asked = askedToBringBack(person, app);
            report("after the journal is dealt with, it asks", asked, app.snapshot().dialog);
            person.press(ButtonA);
            person.waitUntilIdle();
            report("and brings them back", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + ": " + app.snapshot().resultsDetail);
            healthy(*restarted, "brought back after a power cut");
            size_t installed = 0;
            std::set<u64> games;
            for (auto& part : restarted->installedParts())
                games.insert(part.applicationId);
            installed = games.size();
            report("every installed game is on the home menu", restarted->listApplications().size() == installed && installed > 0,
                   format("%d listed, %d installed", (int)restarted->listApplications().size(), (int)installed));
        }

        // At its most: 300 games, each with an update, every tenth with 50 DLC, an older update left behind beside a newer one, and a part the
        // home menu never lists. Only what the console's content lists hold matters here, so the parts are made up.
        {
            sys::removeTree(consoleFolder);
            wipeData(root);
            auto console = std::make_unique<SimConsole>(consoleFolder, keyset);
            auto blob = [](u64 first) {
                Bytes b(8 + 0x10, 0);
                wr16(b.data(), 0x10);
                wr64(b.data() + 8, first);
                return b;
            };
            constexpr int Games = 300;
            int dlc = 0;
            for (int i = 0; i < Games; i++) {
                u64 application = 0x0100000000100000ULL + (u64)i * 0x2000;
                Storage where = i % 2 ? Storage::Nand : Storage::Sd;
                console->setMeta(where, MetaKey{application, 0, Cnmt::MetaApplication, 0}, blob(application + 0x800));
                console->setMeta(Storage::Sd, MetaKey{application + 0x800, 65536, Cnmt::MetaPatch, 0}, blob(application));
                int count = i % 10 == 0 ? 50 : 2;
                for (int d = 1; d <= count; d++, dlc++)
                    console->setMeta(where, MetaKey{application + 0x1000 + (u64)d, 0, Cnmt::MetaAddOnContent, 0}, blob(application));
            }
            u64 first = 0x0100000000100000ULL;
            console->setMeta(Storage::Nand, MetaKey{first + 0x800, 0, Cnmt::MetaPatch, 0}, blob(first));
            console->setMeta(Storage::Sd, MetaKey{first + 0x800, 131072, 0x83, 0}, blob(first));
            // An update and a DLC left behind by something else without their game, which the home menu couldn't start.
            u64 leftOver = 0x0100000000F00000ULL;
            console->setMeta(Storage::Sd, MetaKey{leftOver + 0x800, 65536, Cnmt::MetaPatch, 0}, blob(leftOver));
            console->setMeta(Storage::Sd, MetaKey{leftOver + 0x1001, 0, Cnmt::MetaAddOnContent, 0}, blob(leftOver));

            auto missing = missingFromHomeMenu(*console);
            size_t records = 0;
            bool ordered = true;
            for (auto& game : missing) {
                records += game.records.size();
                ordered = ordered && !game.records.empty() && game.records[0].first.type == Cnmt::MetaApplication && game.records[1].first.type == Cnmt::MetaPatch &&
                          game.records[1].first.version == 65536;
            }
            report("bring back at its most: 300 games found, and not an update and DLC left without their game", missing.size() == Games, format("%d", (int)missing.size()));
            report("each with its game first, then its newest update, then its DLC, and nothing the home menu doesn't list",
                   ordered && records == (size_t)(Games * 2 + dlc), format("%d records for %d DLC", (int)records, dlc));

            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            bool asked = askedToBringBack(person, app);
            report("the app asks about all 300", asked && app.snapshot().dialogText.find("300 games are installed") == 0, app.snapshot().dialogText);
            person.press(ButtonA);
            person.waitUntilIdle();
            report("and brings all 300 back", app.snapshot().resultsDetail == "All 300 games are back on the home menu." && console->listApplications().size() == Games,
                   app.snapshot().resultsDetail);
            person.shot("bring_back_300");
            sys::removeTree(consoleFolder);
        }
        startOver(root);
    };

    // A game made one with its update keeps only the parts of the original game that update reads, and a later update can read others, as
    // Orange Season 1.0.5 did over its 1.0.4 copy (2026-12-01). The question before a job that makes a game one with its update says so once,
    // however many such games it has, and never for a job with none. A row whose update can't go in says what to do.
    auto originalNeeded = [&] {
        const std::string said = "A later update may need the original game";
        const std::string onInstalled = "A later update may need the original game, which this replaces. Keep its file if you have one.";
        const std::string onFiles = "A later update may need the original game: keep its file.";
        const std::string deleting = "A later update may need the original game, and its file is deleted once it's in. Copy it to a PC first, or change Once a "
                                     "file is installed, in Settings.";
        const std::string nextStep = "Needs the original game: put its file on the SD card.";
        auto times = [](const std::string& text, const std::string& part) {
            int count = 0;
            for (size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + 1))
                count++;
            return count;
        };
        auto asked = [](Person& person, App& app) {
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            return app.snapshot();
        };

        // Installed games at their most: 280 made up, 140 of them with their update, and some whose update couldn't go in, which say so.
        {
            _putenv_s("HBP_TEST_DEMO_MANY", "20");
            std::string data = root + "/original_demo";
            sys::removeTree(data);
            sys::makeDirectories(data + "/data");
            sys::makeDirectories(data + "/sd");
            writeText(data + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\nsort=1\n");
            DemoConsole console;
            auto& list = DemoConsole::games();
            std::string answers;
            int failing = 0;
            for (size_t i = 0; i < list.size(); i++) {
                // The longest name, which has its update, in two of every three of its copies.
                bool fails = startsWith(list[i].name, "The Legend of the Hollow Crown") && i % 3 != 0;
                if (fails) {
                    failing++;
                    answers += std::string(hbp::app::AnswerGeneration) +
                               format("%016llx|%s|9|65536\tfailed This update needs parts of the original game that the compressed game doesn't have, so "
                                      "the game won't start. Remove the update, and put its file on Game files with the original game\n",
                                      (unsigned long long)DemoConsole::idOf(i), DemoConsole::fingerprintOf(console.describe(DemoConsole::idOf(i))).c_str());
                } else {
                    answers += DemoConsole::answerFor(console, i, list[i].ratio, false, hbp::app::AnswerGeneration, "9|65536", -1,
                                                      startsWith(list[i].name, "Dark Chronicles") || startsWith(list[i].name, "Neon Drift"));
                }
            }
            writeText(data + "/data/analysis.txt", answers);
            HostPlatform platform(data, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            person.settle();
            int withUpdate = 0;
            for (auto& row : app.snapshot().all)
                withUpdate += row.tab == 0 && row.ticked && row.hasUpdate ? 1 : 0;
            App::Snapshot s = asked(person, app);
            report("compressing hundreds of installed games, many with their update, says once that a later update may need the original game",
                   withUpdate > 100 && startsWith(s.dialog, "Compress") && times(s.dialogText, said) == 1 && s.dialogText.find(onInstalled) != std::string::npos,
                   format("%d ticked with their update; ", withUpdate) + s.dialog + ": " + s.dialogText);
            person.shot("original_note_installed");
            person.press(ButtonB);
            person.settle();
            // To do, at the games whose update couldn't go in: each says what to do in a few words, the rest is in its details.
            int first = -1, saying = 0;
            App::Snapshot listed = app.snapshot();
            for (int r = 0; r < (int)listed.rows.size(); r++) {
                if (listed.rows[(size_t)r].second == nextStep) {
                    first = first < 0 ? r : first;
                    saying++;
                }
            }
            report("each game whose update needs the original game says to put its file on the SD card", failing > 3 && saying == failing,
                   format("%d of %d say it, %d games", saying, failing, (int)listed.rows.size()));
            for (int i = 0; i < 400 && first >= 0 && app.snapshot().focus < first + 5; i++)
                person.press(ButtonDown);
            person.shot("original_list_many");
            _putenv_s("HBP_TEST_DEMO_MANY", "");
            sys::removeTree(data);
        }

        // Game files: two games each with its update file, and an extracted game with none, installed. A job with no game with its update says
        // nothing about it; with "Once a file is installed: Delete it", what's said is that the original's file goes too.
        auto onlyTicked = [&](Person& person, App& app, const std::vector<std::string>& parts) {
            std::vector<App::FullRow> rows = app.snapshot().all;
            for (auto& row : rows) {
                if (row.tab != 1)
                    continue;
                bool wanted = std::any_of(parts.begin(), parts.end(), [&](const std::string& part) { return row.name.find(part) != std::string::npos; });
                if (row.ticked != wanted && ticksOnGame(person, app, row.name))
                    person.press(ButtonA);
            }
            std::string ticked;
            for (auto& row : app.snapshot().all)
                ticked += row.tab == 1 && row.ticked ? row.name + (row.hasUpdate ? " (with its update)" : "") + ", " : "";
            return ticked;
        };
        std::string here = root + "/console_original";
        for (bool deleteIt : {false, true}) {
            ticksFresh();
            linkOrCopy(nsps[2], ticksFolders + "/LZ Test.nsp");
            linkOrCopy(nsps[3], ticksFolders + "/LZ Test update.nsp");
            linkOrCopy(nsps[0], ticksFolders + "/ANIMAL WELL.nsp");
            linkOrCopy(nsps[1], ticksFolders + "/ANIMAL WELL update.nsp");
            std::string alone = ticksGame(ticksFolders, 1, 2 << 20, true);
            ticksSettings(std::string("measureall=0\nhidesmall=0\ninstallgamefiles=1\n") + (deleteIt ? "deleteinstalled=1\n" : ""));
            sys::removeTree(here);
            SimConsole console(here, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            std::string which = onlyTicked(person, app, {alone});
            App::Snapshot none = asked(person, app);
            person.press(ButtonB);
            person.settle();
            which += "then " + onlyTicked(person, app, {alone, "LZ Test", "ANIMAL"});
            App::Snapshot both = asked(person, app);
            const std::string& words = deleteIt ? deleting : onFiles;
            bool once = startsWith(both.dialog, "Install") && times(both.dialogText, said) == 1 && both.dialogText.find(words) != std::string::npos;
            if (!deleteIt) {
                report("a job with no game together with its update says nothing about the original game, and one with two such games says it once",
                       startsWith(none.dialog, "Install") && times(none.dialogText, said) == 0 && once,
                       which + "; " + none.dialog + ": " + none.dialogText + " / " + both.dialog + ": " + both.dialogText);
                person.shot("original_note_files");
            } else {
                report("with Once a file is installed: Delete it, it says once that the original game's file is deleted too, and what to do", once,
                       which + "; " + both.dialog + ": " + both.dialogText);
                person.shot("original_note_files_delete");
            }
            person.press(ButtonB);
            person.settle();
            if (!deleteIt) {
                chooseInMenu(person, app, "Updating a compressed game");
                std::string help = app.snapshot().dialogText;
                report("Help says a later update can need the original game, and to keep its file",
                       app.snapshot().dialog == "Updating a compressed game" && help.find("a later update can need the original game, so keep its file") != std::string::npos &&
                           help.find("The original game isn't needed") == std::string::npos,
                       app.snapshot().dialog + ": " + help);
                person.shot("original_help");
                person.press(ButtonA);
            }
        }

        // LZ Test's update file on Game files, over the installed game. Its row comes once the installed game has had its first look, which
        // can come after the files are listed, so then the list is read again.
        auto overShown = [&](Person& person, App& app) {
            auto shown = [&] {
                for (auto& row : app.snapshot().all) {
                    if (row.tab == 1 && row.overInstalled && row.hasUpdate && row.name.find("LZ Test") != std::string::npos)
                        return true;
                }
                return false;
            };
            if (!shown()) {
                printf("  LZ Test's update over the installed game isn't on Game files yet, so the list is read again\n");
                chooseInMenu(person, app, "Refresh the list");
                person.waitUntilIdle();
                person.settle();
            }
            return shown();
        };

        // Game files with only LZ Test's update file, over the installed game: the job makes the game one with it in place of the installed
        // original, so the question says the job replaces it. It says the same, once, with ANIMAL WELL and its update file in the job too. With
        // Delete it on, ANIMAL WELL's original file is deleted once it's in, the bigger loss, so then that's what it says, once.
        for (bool deleteIt : {false, true}) {
            ticksFresh();
            linkOrCopy(nsps[3], ticksFolders + "/LZ Test update.nsp");
            linkOrCopy(nsps[0], ticksFolders + "/ANIMAL WELL.nsp");
            linkOrCopy(nsps[1], ticksFolders + "/ANIMAL WELL update.nsp");
            ticksSettings(std::string("measureall=0\nhidesmall=0\ninstallgamefiles=1\n") + (deleteIt ? "deleteinstalled=1\n" : ""));
            sys::removeTree(here);
            SimConsole console(here, keyset);
            console.install({nsps[2]}, Storage::Sd);
            appearance(console);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            bool over = overShown(person, app);
            std::string which = onlyTicked(person, app, {"LZ Test"});
            App::Snapshot alone = asked(person, app);
            person.press(ButtonB);
            person.settle();
            which += "then " + onlyTicked(person, app, {"LZ Test", "ANIMAL"});
            App::Snapshot both = asked(person, app);
            auto says = [&](const App::Snapshot& s, const std::string& words) {
                return startsWith(s.dialog, "Install") && times(s.dialogText, said) == 1 && s.dialogText.find(words) != std::string::npos;
            };
            report(deleteIt ? "with Delete it on, that update by itself says the job replaces the original game, and with another game's original file "
                              "deleted too, it says once that the file is deleted"
                            : "on Game files, an update over the installed game says once that the job replaces the original game, with another game and its update too",
                   over && says(alone, onInstalled) && says(both, deleteIt ? deleting : onInstalled),
                   which + format("; over the installed game %d; ", over) + alone.dialog + ": " + alone.dialogText + " / " + both.dialog + ": " + both.dialogText);
            if (!deleteIt)
                person.shot("original_note_files_over");
            person.press(ButtonB);
            person.settle();
        }

        // The offer, after the first Game files install, to delete the files it kept: with the file of a game just made one with its update
        // among them, it says to keep that file. With only a game that had no update file, it doesn't.
        for (bool withUpdate : {false, true}) {
            ticksFresh();
            linkOrCopy(nsps[2], ticksFolders + "/LZ Test.nsp");
            if (withUpdate)
                linkOrCopy(nsps[3], ticksFolders + "/LZ Test update.nsp");
            ticksSettings("measureall=0\nhidesmall=0\ninstallgamefiles=1\ndeleteasked=0\n");
            sys::removeTree(here);
            SimConsole console(here, keyset);
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            std::string which = onlyTicked(person, app, {"LZ Test"});
            App::Snapshot question = asked(person, app);
            if (startsWith(question.dialog, "Install"))
                person.press(ButtonA);
            bool offered = person.waitFor([&] { return startsWith(app.snapshot().dialog, "Delete the"); }, 300);
            App::Snapshot s = app.snapshot();
            report(withUpdate ? "the offer to delete the installed files says to keep the original game's file of a game made one with its update"
                              : "and says nothing about it when no game in the job had its update",
                   offered && times(s.dialogText, said) == (withUpdate ? 1 : 0) && (s.dialogText.find(onFiles) != std::string::npos) == withUpdate,
                   which + "; " + question.dialog + ", then " + s.dialog + ": " + s.dialogText);
            if (withUpdate)
                person.shot("original_offer_delete");
            // B keeps them.
            if (offered)
                person.press(ButtonB);
            person.settle();
        }

        // The game compressed with its update in it, as 1.0.4 was, and then a newer update that reads parts of the original the first one
        // replaced, on Game files and then installed by the console itself.
        const char* dlcInputs = getenv("HBP_TEST_DLC_INPUTS");
        std::string inputs = dlcInputs ? dlcInputs : "";
        if (inputs.empty() || !sys::exists(inputs + "/update_same_v2.nsp")) {
            printf("  skipped: a newer update that needs the original game needs HBP_TEST_DLC_INPUTS, from make_patch_test.py's dlcs\n");
        } else {
            ticksFresh();
            ticksSettings("measureall=0\nhidesmall=0\ninstallgamefiles=1\n");
            sys::removeTree(here);
            SimConsole console(here, keyset);
            console.install({inputs + "/base.nsp", inputs + "/update.nsp"}, Storage::Sd);
            appearance(console);
            auto lzRow = [](App& app, int tab) {
                for (auto& row : app.snapshot().all) {
                    if (row.tab == tab && row.name.find("LZ Test") != std::string::npos)
                        return row;
                }
                return App::FullRow();
            };
            {
                HostPlatform platform(root, keys, &console);
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                person.settle();
                if (!lzRow(app, 0).ticked && ticksOnGame(person, app, lzRow(app, 0).name))
                    person.press(ButtonA);
                asked(person, app);
                person.press(ButtonA);
                person.waitUntilIdle();
                u32 version = 0;
                bool updateLeft = false;
                for (auto& meta : console.describe(console.listApplications().at(0)).metas) {
                    version = meta.key.type == Cnmt::MetaApplication ? meta.key.version : version;
                    updateLeft = updateLeft || meta.key.type == Cnmt::MetaPatch;
                }
                report("the game is compressed with its update in it", app.snapshot().resultsTitle == "Finished" && version > 0 && !updateLeft,
                       app.snapshot().resultsTitle + ": " + app.snapshot().resultsDetail + format(", v%u", version));
            }
            linkOrCopy(inputs + "/update_same_v2.nsp", ticksFolders + "/LZ Test v131072.nsp");
            {
                HostPlatform platform(root, keys, &console);
                App app(platform);
                app.start();
                Person person(app, shots);
                goToTab(person, app, 1);
                person.waitUntilIdle();
                person.settle();
                overShown(person, app);
                App::FullRow row = lzRow(app, 1);
                report("on Game files, a newer update that needs the original game says to put its file on the SD card", row.overInstalled && row.second == nextStep,
                       row.name + ": " + row.state + ", " + row.second);
            }
            sys::removeFile(ticksFolders + "/LZ Test v131072.nsp");
            console.install({inputs + "/update_same_v2.nsp"}, Storage::Sd);
            {
                HostPlatform platform(root, keys, &console);
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                person.settle();
                App::FullRow row = lzRow(app, 0);
                report("installed by the console, the update that needs the original game says to put its file on the SD card", row.second == nextStep,
                       row.name + ": " + row.state + ", " + row.second);
                person.shot("original_list_installed");
                bool opened = ticksOnGame(person, app, row.name) && chooseInMenu(person, app, "Details") && person.waitFor([&] { return app.snapshot().insideReady; }, 60);
                std::string noted;
                for (auto& note : app.snapshot().detailsNotes)
                    noted += note + "; ";
                report("and its details say why in full", opened && noted.find("doesn't have, so the game won't start") != std::string::npos, noted);
                person.shot("original_details");
                person.press(ButtonB);
                person.settle();
                // It can't be done as it is, whatever its line says about the SD card: ticked by hand, the job that tries it takes its tick, and
                // the next X doesn't take it again.
                bool ticked = ticksOnGame(person, app, row.name);
                if (ticked && !lzRow(app, 0).ticked)
                    person.press(ButtonA);
                ticked = ticked && lzRow(app, 0).ticked;
                if (ticked)
                    person.press(ButtonX);
                std::string results = ticked ? ticksResults(person, app) : "not ticked by hand";
                App::FullRow after = lzRow(app, 0);
                person.press(ButtonX);
                person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 10);
                std::string again = app.snapshot().dialog;
                bool askedAgain = startsWith(again, "Compress") || startsWith(again, "Repack") || app.snapshot().screen == "Results";
                if (!again.empty())
                    person.press(ButtonB);
                report("a game whose update needs the original game loses the tick it was given by hand once a job tries it, and the next X doesn't take it",
                       ticked && !after.ticked && after.second == nextStep && !askedAgain,
                       results + "; then " + after.state + ", " + (after.ticked ? "ticked" : "unticked") + ", " + after.second + "; X asks: " + again);
            }
            sys::removeTree(here);
        }
        sys::removeTree(here);
        ticksTidy();
    };

    if (getenv("HBP_TEST_ONLY_ORIGINAL")) {
        originalNeeded();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_BACK")) {
        bringBackTest();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_CARD")) {
        gameCardTest();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    // Done, after compressing the games: what each was, what it takes and what was freed.
    if (getenv("HBP_TEST_ONLY_DONE")) {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToTab(person, app, 0);
        person.waitUntilIdle();
        person.shot("proto_todo");
        person.press(ButtonX);
        person.press(ButtonA);
        person.waitUntilIdle();
        person.press(ButtonB);
        person.waitUntilIdle();
        for (int i = 0; i < 3 && app.snapshot().views[0] != "Done"; i++)
            person.press(app.snapshot().views[0] == "Everything" ? ButtonLeft : ButtonRight);
        person.settle();
        person.shot("done");
        auto headings = app.snapshot().headings;
        report("Done says what each was, what it takes now and what was freed", headings == std::vector<std::string>{"Was", "Now", "Freed"},
               headings.empty() ? std::string("no headings") : headings[0] + ", " + (headings.size() > 1 ? headings[1] : ""));
        report("Done shows the compressed games", app.snapshot().views[0] == "Done" && !app.snapshot().rows.empty(), app.snapshot().views[0]);
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_INSIDE")) {
        lookingInside();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_WALK")) {
        walkLevels();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_SAVES")) {
        answersKeptAsTheyAre();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_AGAIN")) {
        compressedFilesAnalyzed();
        ownDlcLeft();
        answersFrom151();
        analyzedAgainFromDone();
        orderKeptWhenAnalyzedAgain();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_PAUSE")) {
        measuringWaitsForFirstLooks();
        analyzedAgainJoinsTheReading();
        turnedOffWhileLooking();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_TICKS")) {
        ticksWhileMeasured();
        ticksOnInstalled();
        ticksPutBack();
        ticksOnFolders();
        ticksPlaceholders();
        ticksFailedPlaceholders();
        ticksOnFiles();
        ticksEmptied();
        ticksDriveGone();
        ticksInstalledDeleted();
        sharedUpdateKept();
        sharedUpdateGone();
        sharedUpdateStays();
        ticksBlockedNoLook();
        ticksNoteMakers();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    // Only that, for when that's all that needs trying.
    if (getenv("HBP_TEST_ONLY_LOG")) {
        plainReasons();
        logRefused();
        logNamed();
        logToggled();
        logKeptBefore();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_EMUMMC")) {
        emummcNote();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_FULL")) {
        nearlyFull();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_SDCHECK")) {
        cardCheckCore();
        cardCheckApp();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_GONE")) {
        goneFromConsole();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_NAMES")) {
        savedUnderAFreeName();
        namedByTicks();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_RENAME")) {
        renamedFiles();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_DLCFILE")) {
        dlcInGameFile();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    if (getenv("HBP_TEST_ONLY_SOLID")) {
        solidCopyIsSaid();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    // What a copy's mark says, in what it writes and how it's read back.
    auto copyMarks = [&] {
        auto bytesOf = [](const std::string& t) { return Bytes(t.begin(), t.end()); };
        CopyMark mark;
        mark.madeBy = "1.5.2";
        mark.originalBytes = 1000;
        mark.titleId = 0x0100ABCD12340000ULL;
        mark.level = 9;
        mark.blockSize = 65536;
        Bytes written = mark.toBytes();
        std::string text(written.begin(), written.end());
        std::string first = "hacBrewPackLZ copy 1\nmade by 1.5.2\noriginal 1000\n", last = "for 0100ABCD12340000 level 9 block 65536\n";
        report("a mark keeps its first three lines as 1.5.1 wrote them", text.rfind(first, 0) == 0 && text.size() > last.size() && text.compare(text.size() - last.size(), last.size(), last) == 0, text);
        CopyMark read;
        report("a mark reads back with its game, level and block size", CopyMark::parse(written, read) && read.titleId == 0x0100ABCD12340000ULL && read.level == 9 && read.blockSize == 65536 && read.originalBytes == 1000);
        CopyMark old;
        report("a 1.5.1 mark reads, its game unknown", CopyMark::parse(bytesOf("hacBrewPackLZ copy 1\nmade by 1.5.1\noriginal 1000\n"), old) && old.titleId == 0 && old.originalBytes == 1000);
        CopyMark broken;
        report("a fourth line that doesn't parse leaves its game unknown", CopyMark::parse(bytesOf("hacBrewPackLZ copy 1\nmade by 1.5.2\noriginal 1000\nfor nonsense level x block\n"), broken) && broken.titleId == 0 && broken.originalBytes == 1000);
        ConvertOptions options;
        options.level = 9;
        options.blockSize = 65536;
        auto made = [](const char* by, u64 id, int level, int block) {
            CopyMark m;
            m.madeBy = by;
            m.titleId = id;
            m.level = level;
            m.blockSize = block;
            return m;
        };
        report("saves nothing at its own level or lower",
               made("1.5.2", 1, 9, 65536).savesNothingAt(options) && made("1.5.2", 1, 11, 65536).savesNothingAt(options) && !made("1.5.2", 1, 8, 65536).savesNothingAt(options) &&
                   !made("1.5.2", 1, 9, 131072).savesNothingAt(options) && !made("1.5.2", 0, 9, 65536).savesNothingAt(options) && !made("1.4.3", 1, 9, 65536).savesNothingAt(options));
        CopyMark other;
        report("a mark naming another game is ignored", !CopyMark::parseFor(written, 0x0100ABCD12349999ULL, other) && CopyMark::parseFor(written, 0x0100ABCD12340000ULL, other));
    };

    // Only what a copy's mark says, for when that's all that needs trying.
    if (getenv("HBP_TEST_ONLY_MARK")) {
        copyMarks();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    // Only that, for when that's all that needs trying.
    if (getenv("HBP_TEST_ONLY_REFUSED")) {
        refusedAtStart();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    // Only the card's link closing, for when that's all that needs trying.
    if (getenv("HBP_TEST_ONLY_STOPPED")) {
        cardStopsAnswering();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    // Only that, for when that's all that needs trying.
    if (getenv("HBP_TEST_ONLY_WAITING")) {
        waitingOnPc();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }

    // Only installing from a PC, for when that's all that needs trying.
    if (getenv("HBP_TEST_ONLY_PC")) {
        pcInstall();
        printf("%d passed, %d failed\n", g_passes, g_failures);
        return g_failures > 0 ? 1 : 0;
    }


    i64 totalBefore = 0;

    // The first run: the list, the analysis by itself, and compressing what's ticked.
    {
        auto console = freshConsole();
        for (u64 id : console->listApplications())
            totalBefore += console->describe(id).totalBytes();
        // The SD card's free room as a real card's is, with its figures as wide as they come, so the results' "was ... -> ... free"
        // beside its bar is drawn as on a console. It grows once the job is under way, as compressing frees room.
        console->setFree(Storage::Sd, 38LL * (1LL << 30) + 400LL * (1LL << 20));

        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitFor([&] { return app.snapshot().rows.size() > 0 || !app.busy(); });
        person.shot("real_first_look");
        bool sawAnalyzing = person.waitFor([&] { return app.snapshot().analyzing; }, 20);
        report("analysis starts by itself", sawAnalyzing);
        person.shot("real_analyzing");
        person.waitUntilIdle();
        person.shot("real_analyzed");

        App::Snapshot snapshot = app.snapshot();
        bool allKnown = !snapshot.rows.empty();
        for (auto& row : snapshot.rows)
            allKnown = allKnown && row.hasEstimate;
        report("every game has an answer", allKnown);
        report("the answers are remembered", sys::exists(root + "/data/analysis.txt"));
        report("the screen stayed awake while it worked", platform.workedAtAll);
        report("and may sleep again afterwards", !platform.working);

        person.press(ButtonX);
        report("compressing asks first", app.snapshot().dialog.find("Compress") == 0, app.snapshot().dialog);
        person.shot("real_confirm");
        person.press(ButtonA);
        report("the job screen shows", app.snapshot().screen == "Job");

        std::string seen;
        std::map<std::string, bool> shotOf;
        double start = sys::now();
        console->setFree(Storage::Sd, 53LL * (1LL << 30) + 563LL * (1LL << 20));
        std::vector<std::pair<double, double>> bar;
        std::vector<std::string> barLabels;
        while (app.busy() && sys::now() - start < 3600) {
            person.frame();
            App::Snapshot during = app.snapshot();
            bar.emplace_back(sys::now() - start, during.overall);
            barLabels.push_back(during.label);
            std::string label = during.label;
            if (!label.empty() && !shotOf[label]) {
                shotOf[label] = true;
                seen += label + "; ";
                std::string name = "real_job_" + std::to_string(shotOf.size());
                person.shot(name);
            }
            sys::sleepMs(5);
        }
        printf("  steps seen: %s\n", seen.c_str());
        {
            // However it's made up, the bar should be a fair idea of how much of the time has gone.
            double total = sys::now() - start;
            double worst = 0, longestStill = 0, stillSince = 0, last = 0;
            for (auto& point : bar) {
                if (point.second > last) {
                    last = point.second;
                    stillSince = point.first;
                }
                longestStill = std::max(longestStill, point.first - stillSince);
                worst = std::max(worst, fabs(point.second - point.first / total));
            }
            printf("  the bar was out by %.0f%% at the most, and stood still for %.1f s of %.1f s at the most\n", worst * 100, longestStill, total);
            // The last few times it was looked at, for when it didn't: how long in, how far along, and the step.
            std::string lastSeen;
            for (size_t i = bar.size() > 6 ? bar.size() - 6 : 0; i < bar.size(); i++)
                lastSeen += format("; %.2f s %.2f %s", bar[i].first, bar[i].second, barLabels[i].c_str());
            report("the bar got to the end", !bar.empty() && bar.back().second > 0.9, format("%.2f", bar.empty() ? 0.0 : bar.back().second) + lastSeen);
            report("and stayed a fair idea of how far along it was", worst < 0.45, format("out by %.0f%%", worst * 100));
        }
        person.settle();
        report("the results screen shows", app.snapshot().screen == "Results", app.snapshot().screen);
        person.shot("real_results");
        for (auto& line : app.snapshot().results)
            printf("  %s\n", line.c_str());
        person.press(ButtonA);
        person.settle();
        person.shot("real_after");
        healthy(*console, "after compressing");

        i64 totalAfter = 0;
        for (u64 id : console->listApplications())
            totalAfter += console->describe(id).totalBytes();
        printf("  %lld bytes before, %lld after\n", (long long)totalBefore, (long long)totalAfter);
        report("it took less room", totalAfter < totalBefore);
        std::string log = readText(root + "/data/log.txt");
        report("nothing unexpected in the log", log.find("Unexpected") == std::string::npos, log.substr(0, 400));
        size_t tests = 0;
        for (size_t at = log.find("files of the test copy back"); at != std::string::npos; at = log.find("files of the test copy back", at + 1))
            tests++;
        report("the console is only checked the once, however many games there are", tests == 1, format("%d times", (int)tests));
        report("nothing goes through a temporary folder", !sys::isDirectory(root + "/data/temp") || sys::list(root + "/data/temp").empty());
        report("the list is remembered for next time", sys::exists(root + "/data/list.cache"));
        size_t backed = 0;
        for (size_t at = log.find("files of "); at != std::string::npos; at = log.find("files of ", at + 1))
            backed++;
        printf("  %d lots of files read back\n", (int)backed);
        report("and the new copies were read back", backed >= 3, format("%d", (int)backed));
    }

    // Starting again: nothing to work out again, and nothing more to gain.
    {
        auto console = std::make_unique<SimConsole>(consoleFolder, keyset);
        appearance(*console);
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        report("the list is there from the first moment", !app.snapshot().rows.empty());
        Person person(app, shots);
        person.settle();
        person.waitUntilIdle();
        person.shot("real_second_start");
        report("and no names or icons had to be read again", console->controlReads == 0, format("%d", console->controlReads.load()));
        std::string log = readText(root + "/data/log.txt");
        report("the second start doesn't analyze again", log.find("Analyzing") == std::string::npos);
        App::Snapshot snapshot = app.snapshot();
        bool noneTicked = !snapshot.rows.empty();
        for (auto& row : snapshot.rows)
            noneTicked = noneTicked && !row.ticked;
        report("compressed games come up unticked", noneTicked);
        bool sayWhy = !snapshot.rows.empty(), anyCompressed = false;
        for (auto& row : snapshot.rows) {
            // A game with no game data to compress has nothing to gain, and isn't compressed either.
            sayWhy = sayWhy && (row.compressed ? row.note == "Already compressed" : row.note.find("Nothing to gain") != std::string::npos);
            anyCompressed = anyCompressed || row.compressed;
        }
        report("and say why", sayWhy && anyCompressed, snapshot.rows.empty() ? "" : snapshot.rows[0].note);

        // Doing it again by hand would come to the very same bytes, so it's said before anything starts, and nothing is touched.
        report("Y offers to tick everything", app.snapshot().tickHint == "Tick all", app.snapshot().tickHint);
        person.press(ButtonY);
        report("and does", !app.snapshot().rows.empty() && app.snapshot().rows[0].ticked && app.snapshot().toast == "Everything ticked", app.snapshot().toast);
        person.press(ButtonX);
        App::Snapshot asked = app.snapshot();
        report("compressing it all again says first there's nothing to gain", asked.dialog.rfind("Nothing to ", 0) == 0 && asked.dialogText.find("nothing to gain") != std::string::npos,
               asked.dialog + ": " + asked.dialogText);
        person.shot("real_again");
        person.press(ButtonA);
        person.waitUntilIdle();
        report("and leaves them as they are", app.snapshot().screen == "Main" && app.snapshot().resultsTitle.empty(), app.snapshot().screen + " " + app.snapshot().resultsTitle);
        healthy(*console, "after compressing it all again");
    }

    // Opened for the first time on games that are already compressed, there's nothing to work out.
    {
        sys::removeFile(root + "/data/analysis.txt");
        sys::removeFile(root + "/config/analysis.txt");
        auto console = std::make_unique<SimConsole>(consoleFolder, keyset);
        appearance(*console);
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        std::string log = readText(root + "/data/log.txt");
        report("what's already compressed doesn't get sampled", log.find("Analyzing") != std::string::npos && log.find("samples of the game data") == std::string::npos, log.substr(log.size() > 400 ? log.size() - 400 : 0));
        App::Snapshot snapshot = app.snapshot();
        bool allSay = false;
        for (auto& row : snapshot.rows) {
            if (row.compressed)
                allSay = row.hasEstimate && !row.ticked && row.note == "Already compressed";
        }
        report("and comes up unticked, with the same check as what's just been compressed", allSay);
        person.shot("real_already_compressed");
    }

    // Left to itself, what's compressed stays off the list.
    {
        std::string kept = readText(root + "/data/settings.txt");
        std::string keptElsewhere = readText(root + "/config/settings.txt");
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nfrompcnetwork=0\nfrompccable=0\n");
        sys::removeFile(root + "/config/settings.txt");
        int games;
        {
            auto console = std::make_unique<SimConsole>(consoleFolder, keyset);
            appearance(*console);
            games = (int)console->listApplications().size();
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            App::Snapshot snapshot = app.snapshot();
            int hiddenNow = snapshot.compressedHidden;
            bool noneShown = hiddenNow > 0 && (int)snapshot.rows.size() + hiddenNow == games;
            for (auto& row : snapshot.rows)
                noneShown = noneShown && !row.compressed;
            report("games already compressed are hidden to begin with", noneShown, format("%d shown, %d hidden of %d", (int)snapshot.rows.size(), hiddenNow, games));
            person.shot("real_all_compressed_hidden");
            // Going down the list with the stick, it's easily pushed a little to one side, which mustn't change the view.
            InputState diagonal;
            diagonal.held = ButtonDown;
            person.frame(diagonal);
            diagonal.held = ButtonDown | ButtonRight;
            person.frame(diagonal);
            person.settle(20);
            person.press(ButtonDown | ButtonLeft);
            report("pushing right or left on the way down doesn't change the view", app.snapshot().views[0] == "To do", app.snapshot().views[0]);
            person.press(ButtonRight);
            App::Snapshot done = app.snapshot();
            bool allDone = (int)done.rows.size() == hiddenNow;
            for (auto& row : done.rows)
                allDone = allDone && row.compressed;
            report("right shows them, under Done", done.views[0] == "Done" && allDone, format("%s, %d shown of %d", done.views[0].c_str(), (int)done.rows.size(), hiddenNow));
            // Done says what's become of each, rather than that compressing it would save nothing more, which is why it's there.
            std::string doneSays;
            bool nothingSaid = false, freedShown = false;
            for (auto& row : done.rows) {
                doneSays += row.name + ": " + row.second + " | " + row.saved + "; ";
                nothingSaid = nothingSaid || row.saved.find("Nothing") != std::string::npos || row.second.find("Nothing") != std::string::npos;
                freedShown = freedShown || (!row.saved.empty() && isdigit((unsigned char)row.saved[0]));
            }
            report("Done says what each freed, and never that it saves nothing more", !nothingSaid && freedShown, doneSays);
            person.shot("real_done_view");
            person.press(ButtonRight);
            report("and then everything", app.snapshot().views[0] == "Everything" && (int)app.snapshot().rows.size() == games);
            person.press(ButtonRight);
            report("and nothing further right", app.snapshot().views[0] == "Everything");
            person.press(ButtonLeft);
            person.press(ButtonLeft);
            report("and left goes back to what's to do", app.snapshot().views[0] == "To do" && app.snapshot().rows.size() == snapshot.rows.size());
            // Left on Everything, the list opens on Everything next time.
            person.press(ButtonRight);
            person.press(ButtonRight);
            report("Everything shows them all", app.snapshot().views[0] == "Everything" && (int)app.snapshot().rows.size() == games);
            person.shot("real_compressed_shown");
        }
        report("and the list opens on the view it was left on", readText(root + "/data/settings.txt").find("viewinstalled=2") != std::string::npos,
               readText(root + "/data/settings.txt"));

        // What's just been compressed goes the same way.
        auto console = freshConsole();
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\nfrompcnetwork=0\nfrompccable=0\n");
        sys::removeFile(root + "/config/settings.txt");
        games = (int)console->listApplications().size();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        int before = (int)app.snapshot().rows.size();
        person.press(ButtonX);
        person.press(ButtonA);
        person.waitUntilIdle();
        App::Snapshot snapshot = app.snapshot();
        report("what gets compressed goes off the list", before > 0 && snapshot.compressedHidden > 0 && (int)snapshot.rows.size() + snapshot.compressedHidden == before, format("%d before, %d shown, %d hidden, %s, %s", before, (int)snapshot.rows.size(), snapshot.compressedHidden, snapshot.results.empty() ? "" : snapshot.results[0].c_str(), readText(root + "/data/settings.txt").substr(0, 60).c_str()));
        report("and it's still in the results", !snapshot.results.empty());
        healthy(*console, "after hiding what was compressed");

        writeText(root + "/data/settings.txt", kept);
        sys::makeDirectories(root + "/config");
        writeText(root + "/config/settings.txt", keptElsewhere);
    }

    // A game too large for the memory there is gets said at the start, rather than hours later.
    {
        _putenv_s("HBP_TEST_WORK_MEMORY", "1000");
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonX);
        person.press(ButtonA);
        person.waitUntilIdle();
        std::string said;
        for (auto& line : app.snapshot().results)
            said += line + "\n";
        report("not enough memory for a game gets said", said.find("enough memory") != std::string::npos, said);
        healthy(*console, "after not having the memory");
        _putenv_s("HBP_TEST_WORK_MEMORY", "");
    }

    // Opened as an applet, it says so once, and what to do to have all the memory.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        platform.limited = true;
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
        App::Snapshot said = app.snapshot();
        report("opened as an applet, it says so, and how to have all the memory", said.dialog == "Opened from the Album" && said.dialogText.find("hold R") != std::string::npos, said.dialog + ": " + said.dialogText);
        person.shot("real_applet");
        person.press(ButtonA);
        person.waitUntilIdle();
        person.settle();
        report("and only the once", app.snapshot().dialog.empty(), app.snapshot().dialog);
    }

    // A compressed game shouldn't have the console ask for it to be updated before it starts.
    {
        Bytes raw(0x20 + 0x10 + 0x20);
        raw[0x0C] = Cnmt::MetaApplication;
        wr16(&raw[0x0E], 0x10);
        wr32(&raw[0x2C], 0x50000);
        raw[0x14] = Cnmt::AttributeCompacted | 1;
        ContentMeta meta = ContentMeta::parse(raw, "a made up one");
        Bytes rebuilt = meta.rebuild(0, 0, {});
        report("a rebuilt game doesn't ask for a newer version of itself", rd32(&rebuilt[0x2C]) == 0, format("%u", rd32(&rebuilt[0x2C])));
        report("or say it needs its update to be whole", rebuilt[0x14] == 1, format("%02x", rebuilt[0x14]));

        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonX);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("and the console gets told what version counts now", !console->launchVersions.empty());
        person.press(ButtonA);
    }

    // Setting it up afresh by removing its folder brings up the welcome screen, whatever's kept in the other place.
    {
        auto console = freshConsole();
        sys::removeFile(root + "/data/settings.txt");
        sys::removeFile(root + "/data/settings.txt.new");
        sys::makeDirectories(root + "/config");
        writeText(root + "/config/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nend\n");
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        report("a fresh folder brings up the welcome screen", app.showingWelcome());
        app.shutdown();
        startOver(root);
    }

    // Uninstalling and deleting from the + menu.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        size_t before = console->listApplications().size();
        chooseInMenu(person, app, "Uninstall this game");
        report("uninstalling asks first", app.snapshot().dialog.rfind("Uninstall ", 0) == 0, app.snapshot().dialog);
        person.shot("real_uninstall_confirm");
        person.press(ButtonA);
        report("and pressing A straight away keeps it", console->listApplications().size() == before);
        person.waitUntilIdle();
        chooseInMenu(person, app, "Uninstall this game");
        person.press(ButtonRight);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("uninstalling takes it off the console", console->listApplications().size() + 1 == before, format("%d of %d", (int)console->listApplications().size(), (int)before));
        report("and says so", !app.snapshot().results.empty() && app.snapshot().results[0].find("Uninstalled") != std::string::npos, app.snapshot().results.empty() ? "" : app.snapshot().results[0]);
        person.press(ButtonA);
        report("and off the list", app.snapshot().rows.size() + 1 == before, format("%d", (int)app.snapshot().rows.size()));
        healthy(*console, "after uninstalling");

        auto nspsIn = [&](const std::string& folder) {
            int count = 0;
            for (auto& entry : sys::list(folder))
                count += endsWithNoCase(entry.name, ".nsp") ? 1 : 0;
            return count;
        };
        sys::makeDirectories(root + "/sd");
        writeText(root + "/sd/to delete.nsp", readText(nsps[0]));
        int files = nspsIn(root + "/sd");
        goToTab(person, app, 1);
        person.waitUntilIdle();
        chooseInMenu(person, app, "Delete this file");
        report("deleting a file asks first", app.snapshot().dialog.rfind("Delete ", 0) == 0, app.snapshot().dialog);
        person.press(ButtonRight);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("and deletes it", nspsIn(root + "/sd") == files - 1, format("%d of %d", nspsIn(root + "/sd"), files));
        person.press(ButtonA);
        person.waitUntilIdle();
    }

    // Extracting what's already there is refused, rather than going over it.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        if (app.snapshot().tickHint == "Tick all")
            person.press(ButtonY);
        chooseInMenu(person, app, "Extract the ticked");
        person.waitUntilIdle();
        report("extracting works the first time", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle);
        person.press(ButtonA);
        person.waitUntilIdle();
        chooseInMenu(person, app, "Extract the ticked");
        person.waitUntilIdle();
        std::string said;
        for (auto& line : app.snapshot().results)
            said += line + "; ";
        report("and the second time says it's been done", said.find("It's already in") != std::string::npos, said);
        person.press(ButtonA);
        person.waitUntilIdle();
        sys::removeTree(root + "/output/extracted");
    }

    // Refreshing one list while another comes up leaves that one to finish afterwards.
    {
        sys::makeDirectories(root + "/sd/many");
        for (int i = 0; i < 1500; i++)
            writeText(root + "/sd/many/" + format("nothing %d.nsp", i), "not a game");
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonR);
        person.waitFor([&] { return app.snapshot().scanning; }, 5);
        person.press(ButtonL);
        chooseInMenu(person, app, "Refresh the list");
        person.waitUntilIdle();
        std::string log = readText(root + "/data/log.txt");
        report("the list that was left comes up by itself", log.find("of them opened") != std::string::npos && log.find("1500 game files") != std::string::npos, log.substr(log.size() > 400 ? log.size() - 400 : 0));
        sys::removeTree(root + "/sd/many");
    }

    // Everything ticked in one go, which it spells out first, as much of a list comes up ticked by itself.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        size_t before = console->listApplications().size();
        if (app.snapshot().tickHint == "Tick all")
            person.press(ButtonY);
        chooseInMenu(person, app, "Uninstall the ticked games");
        report("uninstalling several says how many", app.snapshot().dialog == format("Uninstall %d games?", (int)before), app.snapshot().dialog);
        person.shot("real_uninstall_many");
        person.press(ButtonA);
        report("and pressing A straight away keeps them", console->listApplications().size() == before);
        person.waitUntilIdle();
        chooseInMenu(person, app, "Uninstall the ticked games");
        person.press(ButtonRight);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("and it takes them all", console->listApplications().empty(), format("%d left", (int)console->listApplications().size()));
        report("with a line for each", app.snapshot().results.size() == before, format("%d", (int)app.snapshot().results.size()));
        person.press(ButtonA);
        report("and they're off the list", app.snapshot().rows.empty());
        healthy(*console, "after uninstalling them all");
    }

    // Settings and the menu stay short to begin with.
    {
        auto console = freshConsole();
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nfrompcnetwork=0\nfrompccable=0\n");
        sys::removeFile(root + "/config/settings.txt");
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        openSettings(person, app);
        person.shot("real_options_short");
        size_t few = app.snapshot().options.size();
        report("there's a log to begin with", sys::exists(root + "/data/log.txt"));
        // Analysis is among them, as what a first look isn't sure of may save more, and that's where a thorough one is chosen.
        report("the settings are short to begin with", few <= 9 && optionValue(app, "Compression level") == "(no such option)", format("%d", (int)few));
        goToOption(person, app, "More settings");
        person.press(ButtonA);
        person.settle();
        report("and the rest are there when asked for", app.snapshot().options.size() > few && optionValue(app, "Compression level") != "(no such option)", format("%d", (int)app.snapshot().options.size()));
        report("which is kept", readText(root + "/data/settings.txt").find("moresettings=1") != std::string::npos);
        goToTab(person, app, 0);
        person.press(ButtonPlus);
        report("the + menu is short too", app.snapshot().menu.size() <= 7, format("%d", (int)app.snapshot().menu.size()));
        person.shot("real_menu_short");
        person.press(ButtonB);
        startOver(root);
    }

    // A folder only goes if it's a game, and then all of it does.
    {
        auto console = freshConsole();
        std::string extractedTo = root + "/output/extracted";
        std::string folder;
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps[0]));
            set.group();
            folder = extractTitle(set.jobs.at(0), set, extractedTo).path;
        }
        writeText(root + "/output/made from it [LZ4].nsp", readText(nsps[0]));
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToTab(person, app, 1);
        person.waitUntilIdle();
        chooseInMenu(person, app, "Delete this folder");
        person.press(ButtonRight);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("deleting a folder takes all of it", !sys::exists(folder), folder);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("and what was made from it doesn't take its place on the list", app.snapshot().rows.empty() && sys::exists(root + "/output/made from it [LZ4].nsp"), format("%d", (int)app.snapshot().rows.size()));
    }

    // Going to another list doesn't hold up what's being worked out for this one, even while that list comes up.
    {
        sys::removeFile(root + "/data/analysis.txt");
        sys::removeFile(root + "/config/analysis.txt");
        forgetIndex(root);
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        report("analyzing starts", person.waitFor([&] { return app.snapshot().analyzing; }, 60));
        goToTab(person, app, 1);
        person.waitUntilIdle();
        std::string log = readText(root + "/data/log.txt");
        report("and isn't stopped by the next list coming up", log.find("Stopped analyzing") == std::string::npos, log.substr(log.size() > 500 ? log.size() - 500 : 0));
        goToTab(person, app, 0);
        App::Snapshot back = app.snapshot();
        bool allKnown = !back.rows.empty();
        for (auto& row : back.rows)
            allKnown = allKnown && row.hasEstimate;
        report("so it's all done when coming back", allKnown && !back.analyzing);
        healthy(*console, "after analyzing beside another list");
    }

    // Pressing X while it's still analyzing means getting on with it.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitFor([&] { return app.snapshot().analyzing || !app.busy(); }, 60);
        InputState down;
        down.held = ButtonX;
        person.frame(down);
        person.frame();
        bool asked = person.waitFor([&] { return app.snapshot().dialog.find("Compress") == 0; }, 60);
        report("compressing during the analysis stops it, and asks", asked, app.snapshot().dialog);
        person.shot("real_x_while_analyzing");
        person.press(ButtonB);
        person.settle();
        // Saying no means X wasn't wanted after all, so the analysis goes on, or has got to the end by now.
        bool goesOn = person.waitFor([&] {
            App::Snapshot now = app.snapshot();
            bool allKnown = !now.rows.empty();
            for (auto& row : now.rows)
                allKnown = allKnown && row.hasEstimate;
            return now.analyzing || allKnown;
        }, 30);
        report("saying no lets the analysis go on", goesOn);
    }

    // The firmware refuses: everything stays.
    {
        auto console = freshConsole();
        console->setFirmwareRefuses(true);
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonX);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("a firmware that refuses stops everything at once", app.snapshot().resultsTitle == "Nothing was changed" && app.snapshot().results.empty(), app.snapshot().resultsTitle);
        report("and says what it takes", app.snapshot().resultsDetail.find("sigpatches") != std::string::npos, app.snapshot().resultsDetail);
        person.shot("real_refused");
        healthy(*console, "after the firmware refused");
        i64 total = 0;
        for (u64 id : console->listApplications())
            total += console->describe(id).totalBytes();
        report("and the games are the size they were", total == totalBefore);
    }

    // No room.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        console->setFree(Storage::Sd, 1 << 20);
        person.press(ButtonX);
        report("no room gets said before anything starts", app.snapshot().dialog == "There isn't enough room", app.snapshot().dialog);
        report("and nothing has started", app.snapshot().screen == "Main");
        // The pretend card is 64 GB, so 2% of it stays free, which is said, with compressing on a PC as the other way.
        report("and it says 2% of the card stays free, or to compress them on a PC",
               app.snapshot().dialogText.find("(2% of it) always stays free there") != std::string::npos && app.snapshot().dialogText.find("Or compress them on a PC") != std::string::npos,
               app.snapshot().dialogText);
        person.shot("real_noroom");
        person.press(ButtonA);
        // On a card of 3 GB, 2% is less than the 64 MB that always stays free, which is what the rest goes by.
        console->setTotal(Storage::Sd, 3LL << 30);
        // What one game frees makes room for the next.
        console->setFree(Storage::Sd, 120LL << 20);
        person.press(ButtonX);
        App::Snapshot asked = app.snapshot();
        report("what one frees counts towards the next", asked.dialog.find("Compress these") == 0 && asked.dialogText.find("left out") == std::string::npos, asked.dialog + " " + asked.dialogText);
        person.press(ButtonB);

        // Saving NSPs frees nothing, so there's only room for some.
        goToOption(person, app, "Installed games");
        person.press(ButtonRight);
        goToTab(person, app, 0);
        person.settle();
        console->setFree(Storage::Sd, 100LL << 20);
        person.press(ButtonX);
        asked = app.snapshot();
        report("what doesn't fit gets said", asked.dialog.find("Compress this") == 0 && asked.dialogText.find("left out") != std::string::npos, asked.dialog + " " + asked.dialogText);
        printf("  with little room: %s\n", asked.dialogText.c_str());
        person.shot("real_room_for_some");
        person.press(ButtonB);
        console->setFree(Storage::Sd, -1);
        healthy(*console, "after there was no room");
        startOver(root);
    }

    // An NSP saved of an installed game leaves the game as it was, on the list, and the NSP is on Game files ready to install, as the
    // installed game isn't compressed. Done games hidden, as they are to begin with.
    {
        auto console = freshConsole();
        sys::renameFile(root + "/sd/games", root + "/games kept aside");
        sys::makeDirectories(root + "/sd/games");
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\nreplace=0\ninstallgamefiles=1\nminimumsaving=0\ncheckwritten=1\nhidecompressed=1\nmoresettings=1\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\nnspfolder=" + root + "/sd/games\n");
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        size_t before = app.snapshot().rows.size();
        if (app.snapshot().tickHint == "Tick all")
            person.press(ButtonY);
        person.press(ButtonX);
        person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
        person.press(ButtonA);
        person.waitUntilIdle();
        person.press(ButtonA);
        person.waitUntilIdle();
        report("installed games an NSP was saved of are still on the list", app.snapshot().rows.size() == before, format("%d of %d", (int)app.snapshot().rows.size(), (int)before));
        goToTab(person, app, 1);
        person.waitUntilIdle();
        int ready = 0;
        std::string seen;
        for (auto& row : app.snapshot().rows) {
            seen += row.name + ": " + row.note + " / " + row.detail + "; ";
            ready += row.ticked ? 1 : 0;
        }
        report("and the NSPs are on Game files, ticked to install", ready > 0, seen);
        report("where X says Install, which is what it does", app.snapshot().actionWord == "Install", app.snapshot().actionWord);
        person.shot("real_saved_then_listed");
        sys::removeTree(root + "/sd/games");
        sys::renameFile(root + "/games kept aside", root + "/sd/games");
        startOver(root);
    }

    // Stopping part way through.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonX);
        person.press(ButtonA);
        person.waitFor([&] { return app.snapshot().label.find("Compressing") == 0 || !app.busy(); }, 120);
        InputState down;
        down.held = ButtonB;
        person.frame(down);
        person.frame();
        person.shot("real_stop_dialog");
        report("stopping asks first", app.snapshot().dialog == "Stop?", app.snapshot().dialog);
        // The choices run left to right, and the last is to stop now.
        person.press(ButtonRight);
        person.press(ButtonRight);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("it stops", app.snapshot().screen == "Results", app.snapshot().screen);
        person.shot("real_stopped");
        healthy(*console, "after stopping");
    }

    // The power goes while it's working, and the next start puts it right.
    {
        auto console = freshConsole();
        i64 before = 0;
        for (u64 id : console->listApplications())
            before += console->describe(id).totalBytes();
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            person.press(ButtonX);
            person.press(ButtonA);
            person.waitFor([&] { return app.snapshot().label.find("Checking every byte") == 0 || !app.busy(); }, 600);
            report("a game gets to the point of being read back", app.busy());
            console->losePowerAt(1);
            person.waitUntilIdle();
        }
        console->losePowerAt(0);
        auto restarted = std::make_unique<SimConsole>(consoleFolder, keyset);
        appearance(*restarted);
        HostPlatform platform(root, keys, restarted.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.settle();
        person.waitUntilIdle();
        report("the next start says what it did", app.snapshot().dialog == "Last time", app.snapshot().dialog);
        person.shot("real_after_power_cut");
        person.press(ButtonA);
        healthy(*restarted, "after a power cut");
    }
    refusedAtStart();
    cardStopsAnswering();
    goneFromConsole();
    bringBackTest();
    savedUnderAFreeName();
    namedByTicks();
    renamedFiles();
    dlcInGameFile();
    solidCopyIsSaid();
    logRefused();
    logNamed();
    logToggled();
    logKeptBefore();
    emummcNote();
    nearlyFull();
    cardCheckCore();
    cardCheckApp();
    plainReasons();
    walkLevels();
    answersKeptAsTheyAre();
    compressedFilesAnalyzed();
    ownDlcLeft();
    answersFrom151();
    analyzedAgainFromDone();
    orderKeptWhenAnalyzedAgain();
    measuringWaitsForFirstLooks();
    analyzedAgainJoinsTheReading();
    turnedOffWhileLooking();
    ticksWhileMeasured();
    ticksOnInstalled();
    ticksPutBack();
    ticksOnFolders();
    ticksPlaceholders();
    ticksFailedPlaceholders();
    ticksOnFiles();
    ticksEmptied();
    ticksDriveGone();
    ticksInstalledDeleted();
    sharedUpdateKept();
    sharedUpdateGone();
    sharedUpdateStays();
    ticksBlockedNoLook();
    ticksNoteMakers();
    originalNeeded();

    // The rule, and ticking by hand.
    {
        auto console = freshConsole();
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
        }

        // These games save too much for the rule to apply, so the answers are made smaller than they were. They're taken as measured: a
        // first look under the minimum doesn't leave a game out, it leaves it not sure yet, unticked until it's measured.
        std::string answers = readText(root + "/data/analysis.txt"), changed;
        size_t position = 0;
        while (position < answers.size()) {
            size_t end = answers.find('\n', position);
            std::string line = answers.substr(position, end - position);
            position = end + 1;
            long long input, output, margin, romfs, stored;
            size_t tab = line.find('\t');
            if (tab != std::string::npos && sscanf(line.c_str() + tab + 1, "%lld %lld %lld %lld %lld", &input, &output, &margin, &romfs, &stored) == 5)
                line = line.substr(0, tab + 1) + format("%lld %lld %lld %lld %lld 0 1", input, input * 8 / 10, margin, romfs, stored);
            changed += line + "\n";
        }
        writeText(root + "/data/analysis.txt", changed);

        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToOption(person, app, "Minimum saving");
        for (int i = 0; i < 8; i++)
            person.press(ButtonRight);
        person.shot("real_options_minimum");
        goToTab(person, app, 0);
        person.settle();
        App::Snapshot snapshot = app.snapshot();
        bool noneTicked = !snapshot.rows.empty();
        for (auto& row : snapshot.rows)
            noneTicked = noneTicked && !row.ticked;
        report("a minimum of 50% leaves out games that save less", noneTicked);
        report("the setting is kept", readText(root + "/data/settings.txt").find("minimumsaving=50") != std::string::npos);
        person.shot("real_minimum");
        person.press(ButtonA);
        snapshot = app.snapshot();
        report("a game can still be ticked by hand", !snapshot.rows.empty() && snapshot.rows[0].ticked);

        // Hiding one, and bringing it back.
        size_t count = snapshot.rows.size();
        chooseInMenu(person, app, "Hide this game");
        person.settle();
        report("a game can be hidden", app.snapshot().rows.size() + 1 == count);
    }
    {
        auto console = std::make_unique<SimConsole>(consoleFolder, keyset);
        appearance(*console);
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.settle();
        person.waitUntilIdle();
        size_t hiddenCount = app.snapshot().rows.size();
        report("it stays hidden the next time", hiddenCount + 1 == console->listApplications().size());
        report("the minimum is still set", readText(root + "/data/settings.txt").find("minimumsaving=50") != std::string::npos);
        person.press(ButtonPlus);
        person.shot("real_menu_hidden");
        person.press(ButtonB);
        chooseInMenu(person, app, "Show the hidden");
        person.waitUntilIdle();
        report("hidden games can be brought back", app.snapshot().rows.size() == console->listApplications().size());
    }

    // Game files on the card: saved in the NSP folder, then installed.
    {
        auto console = freshConsole();
        const std::string& fileToKeep = nsps.size() > 2 ? nsps[2] : nsps[0];
        std::string kept = root + "/sd/games/" + fileToKeep.substr(fileToKeep.find_last_of("/\\") + 1);
        {
            sys::File in(fileToKeep, sys::File::Mode::Read);
            sys::File out(kept, sys::File::Mode::Create);
            Bytes buffer(1 << 20);
            i64 size = in.size();
            for (i64 done = 0; done < size;) {
                size_t n = (size_t)std::min<i64>((i64)buffer.size(), size - done);
                in.read(done, buffer.data(), n);
                out.write(done, buffer.data(), n);
                done += (i64)n;
            }
        }
        u8 before[32];
        Bytes sourceBytes = readWhole(kept);
        sha256(sourceBytes.data(), sourceBytes.size(), before);

        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonR);
        person.shot("real_files_scanning");
        person.waitUntilIdle();
        person.settle();
        person.shot("real_files");
        App::Snapshot snapshot = app.snapshot();
        report("the file is listed", snapshot.rows.size() == 1, format("%d", (int)snapshot.rows.size()));

        // A battery that's run low stops it before the next game, rather than letting the console run flat in the middle of writing.
        auto namesIn = [](const std::string& folder) {
            std::set<std::string> names;
            for (auto& entry : sys::list(folder))
                names.insert(entry.name);
            return names;
        };
        std::set<std::string> outputBefore = namesIn(root + "/output");
        platform.battery = 12;
        person.press(ButtonX);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("a low battery stops it before the next game", app.snapshot().resultsTitle == "Stopped" && app.snapshot().resultsDetail.find("battery") != std::string::npos, app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        report("and nothing was written", namesIn(root + "/output") == outputBefore);
        person.press(ButtonA);
        platform.battery = 80;

        person.press(ButtonX);
        person.shot("real_files_confirm");
        person.press(ButtonA);
        person.waitUntilIdle();
        person.shot("real_files_results");
        report("saving an NSP finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle);
        person.press(ButtonA);

        bool found = false;
        for (auto& entry : sys::list(root + "/output"))
            found = found || entry.name.find("[LZ4]") != std::string::npos;
        report("the NSP is in the NSP folder", found);
        Bytes after = readWhole(kept);
        u8 afterHash[32];
        sha256(after.data(), after.size(), afterHash);
        report("the file itself isn't changed", memcmp(before, afterHash, 32) == 0);

        // A look at it again only takes going through the folders.
        {
            std::string first = readText(root + "/data/log.txt");
            report("what's new got opened", first.find(", 1 of them opened") != std::string::npos, first.substr(first.size() > 400 ? first.size() - 400 : 0));
            report("what's known about it is kept", sys::exists(root + "/data/files.cache"));
        }

        // It's on the list of what's in the folders, as that's where it went.
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.settle();
        report("what's been saved doesn't make another entry for the same game", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));
        person.shot("real_folders_with_nsp");

        // Installing it now, over the game that's installed with its update, which is newer than the file.
        goToOption(person, app, "Game files and folders");
        person.press(ButtonRight);
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.settle();
        report("the choice to install is kept", readText(root + "/data/settings.txt").find("installgamefiles=1") != std::string::npos);
        person.press(ButtonY);  // Tick everything: the file is done, but it hasn't been installed.
        person.press(ButtonX);
        person.shot("real_install_confirm");
        person.press(ButtonA);
        person.waitUntilIdle();
        person.shot("real_install_refused");
        std::string joined;
        for (auto& line : app.snapshot().results)
            joined += line + "\n";
        report("a file older than what's installed is refused", joined.find("newer version") != std::string::npos, joined);
        person.press(ButtonA);
        healthy(*console, "after refusing to install");
    }

    // Installing on a console that hasn't got the game.
    {
        sys::removeTree(root + "/console2");
        sys::removeTree(root + "/output");
        sys::removeFile(root + "/data/list.cache");
        SimConsole console(root + "/console2", keyset);
        HostPlatform platform(root, keys, &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.shot("real_nothing_installed");
        person.press(ButtonR);
        person.waitUntilIdle();
        person.settle();
        person.press(ButtonX);
        person.press(ButtonA);
        person.waitUntilIdle();
        person.shot("real_install_results");
        report("installing finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);
        person.press(ButtonL);
        person.settle();
        person.shot("real_installed_now");
        report("and the game is listed as installed", app.snapshot().rows.size() + app.snapshot().compressedHidden == 1, format("%d", (int)app.snapshot().rows.size()));
        std::string problem = console.checkConsistent(keyset);
        report("after installing: it's whole", problem.empty(), problem);
        auto stray = console.strayFiles();
        report("after installing: nothing left lying around", stray.empty(), stray.empty() ? "" : stray[0]);
        startOver(root);
    }

    // Deleting a file once it's installed, as long as nothing else in it still needs it.
    {
        sys::removeTree(root + "/console3");
        sys::removeFile(root + "/data/list.cache");
        std::string file;
        for (auto& entry : sys::list(root + "/sd/games"))
            file = root + "/sd/games/" + entry.name;
        SimConsole console(root + "/console3", keyset);
        HostPlatform platform(root, keys, &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToOption(person, app, "Game files and folders");
        person.press(ButtonRight);
        goToOption(person, app, "Once a file is installed");
        person.press(ButtonRight);
        person.shot("real_options_delete");
        goToTab(person, app, 0);
        report("the choice to delete is kept", readText(root + "/data/settings.txt").find("deleteinstalled=1") != std::string::npos);
        person.press(ButtonR);
        person.waitUntilIdle();
        person.settle();
        person.press(ButtonX);
        report("it says the file will go", app.snapshot().dialogText.find("deleted") != std::string::npos, app.snapshot().dialogText);
        person.shot("real_delete_confirm");
        Bytes source = readWhole(file);
        person.press(ButtonA);
        person.waitUntilIdle();
        person.shot("real_delete_results");
        report("installing and deleting finishes", app.snapshot().resultsTitle == "Finished" && app.snapshot().resultsDetail.find("deleted") != std::string::npos, app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        report("the file is gone", !sys::exists(file));
        person.press(ButtonA);
        person.waitUntilIdle();
        report("and off the list", app.snapshot().rows.empty(), format("%d", (int)app.snapshot().rows.size()));
        person.press(ButtonL);
        person.waitUntilIdle();
        report("while the game is installed", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));
        std::string problem = console.checkConsistent(keyset);
        report("and whole", problem.empty(), problem);

        // Back as it was for what comes next.
        sys::File out(file, sys::File::Mode::Create);
        out.write(0, source.data(), source.size());
        startOver(root);
    }

    // Extracting.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        // Extracting writes each game out in full, so a battery under 15% stops it before the next game, as it does compressing.
        platform.battery = 9;
        chooseInMenu(person, app, "Extract the ticked");
        person.waitUntilIdle();
        report("on a 9% battery, extracting stops before the next game", app.snapshot().resultsDetail.find("battery") != std::string::npos,
               app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);
        person.waitUntilIdle();
        platform.battery = 80;
        chooseInMenu(person, app, "Extract the ticked");
        person.shot("real_extracting");
        person.waitUntilIdle();
        person.shot("real_extracted");
        report("extracting finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle);
        report("the files are there", sys::isDirectory(root + "/output/extracted"));
        healthy(*console, "after extracting");
    }

    // The game this app was opened through can't be replaced while it's in use, even if it was ticked before that was known.
    {
        auto console = freshConsole();
        u64 host = console->listApplications().at(0);
        i64 before = console->describe(host).totalBytes();
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            // As with the list remembered from last time, until it's been brought up to date.
            console->runsThrough = host;
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            std::string said;
            for (auto& line : app.snapshot().results)
                said += line + "; ";
            report("the game this app runs through isn't replaced, even when it was ticked",
                console->describe(host).totalBytes() == before && said.find("open it from another one") != std::string::npos, app.snapshot().resultsTitle + ": " + said);
            healthy(*console, "after turning down the game it runs through");
        }
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            bool shown = false;
            for (auto& row : app.snapshot().rows)
                shown = shown || (row.note.find("open it from another one") != std::string::npos && !row.ticked);
            report("and the list says why, with it unticked", shown);
        }
        console->runsThrough = 0;
    }

    // Help, and a report of what happened that never has a key in it, even when one gets somewhere it's read from.
    {
        auto console = freshConsole();
        std::vector<std::string> secrets;
        std::string planted;
        std::string keyText = readText(keys);
        for (size_t start = 0; start < keyText.size();) {
            size_t end = keyText.find('\n', start);
            if (end == std::string::npos)
                end = keyText.size();
            std::string line = keyText.substr(start, end - start);
            start = end + 1;
            size_t equals = line.find('=');
            if (equals == std::string::npos)
                continue;
            std::string value;
            for (char c : line.substr(equals + 1)) {
                if (isxdigit((unsigned char)c))
                    value += (char)tolower((unsigned char)c);
            }
            if (value.size() >= 16)
                secrets.push_back(value);
            if (line.rfind("header_key", 0) == 0)
                planted = line;
        }
        writeText(root + "/data/opening.txt", "Opening\n" + planted + "\n");
        // Atmosphère's reports of what crashed: a recent one with half a key in a register and the whole of it in what it
        // copied out of memory, one of a fatal error, and one from long ago.
        std::string headerKey;
        for (char c : planted.substr(planted.find('=') + 1)) {
            if (isxdigit((unsigned char)c))
                headerKey += (char)toupper((unsigned char)c);
        }
        std::string backwards;
        for (size_t i = 16; i >= 2; i -= 2)
            backwards += headerKey.substr(i - 2, 2);
        std::string dump = "    0000000000000000:";
        for (size_t i = 0; i + 2 <= headerKey.size() && i < 32; i += 2)
            dump += " " + headerKey.substr(i, 2);
        long long now = (long long)time(nullptr);
        sys::makeDirectories(root + "/atmosphere/crash_reports");
        sys::makeDirectories(root + "/atmosphere/fatal_reports");
        writeText(root + format("/atmosphere/crash_reports/%011lld_0100000000001000.log", now - 60),
            "Atmosph\xC3\xA8re Crash Report (v1.12.1)\nCrash Report:\n    Title ID:          0100000000001000\nCrashed Thread Info:\n    Registers:\n        X0:  0x" +
            backwards + "\n        X1:  0x0000000000000001\n    Stack Dump:\n" + dump + "\n");
        writeText(root + format("/atmosphere/fatal_reports/%011lld_010041544d530000.log", now - 120), "Atmosph\xC3\xA8re Fatal Report (v1.12.1):\nResult: 0x1ffe (2162-0002)\n");
        writeText(root + format("/atmosphere/crash_reports/%011lld_0100000000002000.log", now - 90LL * 24 * 3600), "Long ago\n");
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();

        chooseInMenu(person, app, "A game won't start");
        report("a help topic opens from the + menu", app.snapshot().dialog == "A game won't start", app.snapshot().dialog);
        person.shot("real_help_topic");
        person.press(ButtonA);

        // Cancelling the keyboard cancels the report, and B on the question after it neither sends nor saves it: B on the keyboard had it go.
        auto confirmReport = [&](const char* asked) {
            bool ok = app.snapshot().dialog == asked;
            report(std::string("it's asked first: ") + asked, ok, app.snapshot().dialog);
            if (ok)
                person.press(ButtonA);
        };
        sys::removeFile(root + "/data/report.txt");
        platform.keyboardCancelled = true;
        chooseInMenu(person, app, "Report a problem");
        person.settle();
        report("cancelling the keyboard cancels the report", app.snapshot().dialog.empty() && !sys::exists(root + "/data/report.txt"), app.snapshot().dialog);
        platform.keyboardCancelled = false;
        chooseInMenu(person, app, "Report a problem");
        report("a report is asked about before it goes anywhere", app.snapshot().dialog == "Save this report?", app.snapshot().dialog);
        person.shot("real_report_asked");
        person.press(ButtonB);
        person.settle();
        report("and B there doesn't save or send it", app.snapshot().dialog.empty() && !sys::exists(root + "/data/report.txt"), app.snapshot().dialog);
        chooseInMenu(person, app, "Report a problem");
        confirmReport("Save this report?");
        report("a report gets saved", app.snapshot().dialog == "Report saved", app.snapshot().dialog + ": " + app.snapshot().dialogText);
        person.shot("real_report_saved");
        person.press(ButtonA);
        std::string saved = sys::exists(root + "/data/report.txt") ? readText(root + "/data/report.txt") : "";
        std::string lower = saved;
        for (auto& c : lower)
            c = (char)tolower((unsigned char)c);
        std::string leaked;
        for (auto& secret : secrets) {
            if (lower.find(secret) != std::string::npos)
                leaked = secret.substr(0, 4) + "...";
        }
        report("with the version, the lists and what was said", saved.find(std::string("hacBrewPackLZ ") + AppVersion) == 0 && saved.find("== Installed games") != std::string::npos && saved.find("== The last") != std::string::npos);
        report("and no key in it, even one put where it's read from", !planted.empty() && leaked.empty() && saved.find("[key left out]") != std::string::npos, leaked);
        std::string lowerKey = headerKey, lowerBackwards = backwards;
        for (auto* s : {&lowerKey, &lowerBackwards}) {
            for (auto& c : *s)
                c = (char)tolower((unsigned char)c);
        }
        report("with what Atmosph\xC3\xA8re says crashed lately, both kinds", saved.find("Crash Report:") != std::string::npos && saved.find("Result: 0x1ffe") != std::string::npos);
        report("but not long ago", saved.find("Long ago") == std::string::npos);
        report("and without what it copied out of memory, or a register holding part of a key",
            saved.find("lines copied out of memory left out") != std::string::npos && lower.find(lowerBackwards) == std::string::npos &&
                lower.find(lowerKey.substr(0, 2) + " " + lowerKey.substr(2, 2) + " " + lowerKey.substr(4, 2)) == std::string::npos &&
                saved.find("X0:  0x[left out]") != std::string::npos && saved.find("X1:  0x0000000000000001") != std::string::npos,
            format("dump left out %d, register %d %d, bytes %d, X1 %d", saved.find("lines copied out of memory left out") != std::string::npos,
                lower.find(lowerBackwards) == std::string::npos, saved.find("X0:  0x[left out]") != std::string::npos,
                lower.find(lowerKey.substr(0, 2) + " " + lowerKey.substr(2, 2) + " " + lowerKey.substr(4, 2)) == std::string::npos,
                saved.find("X1:  0x0000000000000001") != std::string::npos));
        // With the report service there, it goes straight to it, with what was typed on the keyboard, and no key in that either.
        _putenv_s("HBP_TEST_REPORT_SITE", "https://reports.test");
        platform.online = true;
        platform.typed = "It froze while compressing";
        auto outcome = [&](const char* title) {
            person.waitFor([&] { return !platform.posted.empty() || app.snapshot().dialog == title; }, 30);
            if (app.snapshot().dialog == "Sending the report")
                person.press(ButtonA);
            person.waitFor([&] { return app.snapshot().dialog == title; }, 30);
            return app.snapshot().dialog == title;
        };
        chooseInMenu(person, app, "Report a problem");
        confirmReport("Send this report?");
        bool sentOk = outcome("Report sent");
        std::string sent = platform.posted.empty() ? "" : platform.posted.back().second;
        report("with the report service there, a report goes to it", sentOk && !platform.posted.empty() && platform.posted.back().first == "https://reports.test/report" &&
            app.snapshot().dialogText.find("report 1") != std::string::npos, app.snapshot().dialog + ": " + app.snapshot().dialogText);
        person.shot("real_report_sent");
        report("with what was typed, and what it is", sent.find("\"said\":\"It froze while compressing\"") != std::string::npos &&
            sent.find("\"platform\":\"Switch\"") != std::string::npos && sent.find("\"kind\":\"manual\"") != std::string::npos, sent.substr(0, 200));
        std::string sentLower = sent;
        for (auto& c : sentLower)
            c = (char)tolower((unsigned char)c);
        std::string sentLeak;
        for (auto& secret : secrets) {
            if (sentLower.find(secret) != std::string::npos)
                sentLeak = secret.substr(0, 4) + "...";
        }
        report("and no key in what's sent either", sentLeak.empty() && sent.find("[key left out]") != std::string::npos, sentLeak);
        person.press(ButtonA);

        platform.postReply = "{\"status\":\"fixed\",\"fixedIn\":\"1.5.1\",\"issue\":42,\"id\":2}";
        platform.posted.clear();
        chooseInMenu(person, app, "Report a problem");
        confirmReport("Send this report?");
        report("a known problem says what fixes it", outcome("A known problem") && app.snapshot().dialogText.find("1.5.1") != std::string::npos,
            app.snapshot().dialog + ": " + app.snapshot().dialogText);
        person.press(ButtonA);

        platform.postCode = 429;
        platform.postReply = "{\"error\":\"too many reports for now, try again later\"}";
        platform.posted.clear();
        sys::removeFile(root + "/data/report.txt");
        chooseInMenu(person, app, "Report a problem");
        confirmReport("Send this report?");
        bool turnedAway = outcome("Report saved instead");
        std::string savedInstead = sys::exists(root + "/data/report.txt") ? readText(root + "/data/report.txt") : "";
        report("turned away, it says why and saves it, with what was typed first", turnedAway && app.snapshot().dialogText.find("too many reports") != std::string::npos &&
            savedInstead.rfind("What I was doing: It froze while compressing", 0) == 0, app.snapshot().dialog + ": " + app.snapshot().dialogText);
        person.press(ButtonA);

        platform.online = false;
        platform.postCode = 200;
        sys::removeFile(root + "/data/report.txt");
        chooseInMenu(person, app, "Report a problem");
        confirmReport("Save this report?");
        std::string offline = sys::exists(root + "/data/report.txt") ? readText(root + "/data/report.txt") : "";
        report("with no internet, it's saved as before", app.snapshot().dialog == "Report saved" && offline.rfind("What I was doing: It froze while compressing", 0) == 0,
            app.snapshot().dialog);
        person.press(ButtonA);
        _putenv_s("HBP_TEST_REPORT_SITE", "none");
        platform.typed.clear();
        sys::removeTree(root + "/atmosphere");
        sys::removeFile(root + "/data/opening.txt");
    }

    // Whoever had the welcome before sending problems to the developer was on it, as on 1.4.3, is asked the once, and either answer is kept.
    {
        auto console = freshConsole();
        std::string settingsPath = root + "/data/settings.txt";
        std::string settingsWere = sys::exists(settingsPath) ? readText(settingsPath) : "";
        for (bool send : {false, true}) {
            // As 1.4.3 left them: welcomed, and nothing said about sending problems. The app goes by either copy, so there's one.
            writeText(settingsPath, "welcomed=1\ninstallgamefiles=0\nfrompcnetwork=0\nfrompccable=0\n");
            sys::removeFile(root + "/config/settings.txt");
            {
                HostPlatform platform(root, keys, console.get());
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 10);
                std::string asked = app.snapshot().dialog;
                if (!send)
                    person.shot("real_send_problems_question");
                report(send ? "asked again, it's the same question" : "someone who had the welcome before is asked about sending problems",
                    asked == "Send problem reports?", asked + ": " + app.snapshot().dialogText);
                if (!send)
                    person.press(ButtonRight);
                person.press(ButtonA);
                person.waitUntilIdle();
                std::string saved = readText(settingsPath);
                report(send ? "Send them turns it on, and that's kept" : "No thanks leaves it off, and that's kept",
                    saved.find("problemsasked=1") != std::string::npos && saved.find(send ? "sendproblems=1" : "sendproblems=0") != std::string::npos, saved);
            }
            {
                HostPlatform platform(root, keys, console.get());
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                report(send ? "and then it isn't asked again either" : "and then it isn't asked again", app.snapshot().dialog.empty(), app.snapshot().dialog);
            }
        }
        writeText(settingsPath, settingsWere);
        sys::removeFile(root + "/config/settings.txt");
    }

    // Problems the app finds itself go to the developer by itself, once that's agreed to: a game that couldn't be done straight away, and the
    // app having stopped, or having stopped answering until it was closed, the next time it opens. Each once a version, and counted after
    // that. A compressed game that stopped with an error since the app was last open is asked about, as is one the console's play history has
    // closing within moments of starting. Turned off, what was waiting is dropped.
    if (!nsps.empty()) {
        auto console = freshConsole();
        std::string settingsPath = root + "/data/settings.txt";
        std::string settingsWere = sys::exists(settingsPath) ? readText(settingsPath) : "";
        writeText(settingsPath, "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\nhidecompressed=0\nfrompcnetwork=0\nfrompccable=0\nwritelog=1\nsendproblems=1\n");
        // The app goes by either copy of its settings, so the other one goes, as it may say otherwise.
        sys::removeFile(root + "/config/settings.txt");
        sys::removeTree(root + "/data/reports waiting");
        sys::removeFile(root + "/data/problems sent.txt");
        sys::removeTree(root + "/atmosphere");
        sys::makeDirectories(root + "/atmosphere/crash_reports");
        _putenv_s("HBP_TEST_REPORT_SITE", "https://reports.test");
        auto sentTo = [](HostPlatform& platform, const char* where) {
            std::vector<std::string> found;
            for (auto& post : platform.posted) {
                if (post.first == std::string("https://reports.test") + where)
                    found.push_back(post.second);
            }
            return found;
        };
        auto opened = [&](HostPlatform& platform, App& app, Person& person, size_t expected) {
            person.waitFor([&] { return platform.posted.size() >= expected; }, 15);
            person.waitUntilIdle();
            sys::sleepMs(300);
        };

        // Not answering, until it was closed: the note it left goes the next time it opens.
        writeText(root + "/data/not answering.txt", "Stopped answering while compressing\n\nThe last 2 lines of what the app said:\n[1] Compressing a game\n[2] Writing\n");
        {
            HostPlatform platform(root, keys, console.get());
            platform.online = true;
            App app(platform);
            app.start();
            Person person(app, shots);
            opened(platform, app, person, 1);
            auto reports = sentTo(platform, "/report");
            std::string sent = reports.empty() ? "" : reports[0];
            report("a freeze the app never came out of goes to the developer the next time it opens", reports.size() == 1 && sent.find("\"kind\":\"freeze\"") != std::string::npos &&
                sent.find("\"title\":\"Stopped answering while compressing\"") != std::string::npos && sent.find("Writing") != std::string::npos &&
                !sys::exists(root + "/data/not answering.txt"), sent.substr(0, 300));
        }

        // Stopping on something it didn't expect, which Atmosphère wrote up, goes the next time it opens, with no registers in what it says.
        long long now = (long long)time(nullptr);
        std::string crash = "Atmosph\xC3\xA8re Crash Report (v1.7):\nResult:                          0x4A8 (2168-0002)\n\nException Info:\n    Type:                        Data Abort\n"
            "Crashed Thread Info:\n    Registers:\n        X[00]:                   00000000DEADBEEF\n        LR:                      0000000012345678 (hacBrewPackLZ + 0x1645a0)\n"
            "        PC:                      0000000012345600 (hacBrewPackLZ + 0x164460)\nModule Info:\n    Module 00:\n        Name:                    hacBrewPackLZ\n";
        writeText(root + "/data/running.txt", std::to_string(now - 100));
        writeText(root + format("/atmosphere/crash_reports/%011lld_050e2a436f15f000.log", now - 50), crash);
        std::string crashFingerprint;
        {
            HostPlatform platform(root, keys, console.get());
            platform.online = true;
            App app(platform);
            app.start();
            Person person(app, shots);
            opened(platform, app, person, 1);
            auto reports = sentTo(platform, "/report");
            std::string sent = reports.empty() ? "" : reports[0];
            std::string summary = sent.substr(0, sent.find("\\n\\n"));
            report("the app having stopped goes the next time it opens, as what Atmosph\xC3\xA8re says of it",
                reports.size() == 1 && sent.find("\"kind\":\"crash\"") != std::string::npos &&
                    sent.find("\"title\":\"Stopped: Data Abort at hacBrewPackLZ + 0x164460 (2168-0002)\"") != std::string::npos &&
                    summary.find("PC: hacBrewPackLZ + 0x164460") != std::string::npos && summary.find("DEADBEEF") == std::string::npos,
                sent.substr(0, 400));
            size_t at = sent.find("\"fingerprint\":\"");
            crashFingerprint = at == std::string::npos ? "" : sent.substr(at + 15, sent.find('"', at + 15) - at - 15);
        }
        // The same again, in the same version, is only counted, which goes as a count.
        writeText(root + "/data/running.txt", std::to_string(now - 20));
        writeText(root + format("/atmosphere/crash_reports/%011lld_050e2a436f15f000.log", now - 10), crash);
        {
            HostPlatform platform(root, keys, console.get());
            platform.online = true;
            App app(platform);
            app.start();
            Person person(app, shots);
            opened(platform, app, person, 1);
            auto counted = sentTo(platform, "/seen");
            report("the same problem again is only counted", sentTo(platform, "/report").empty() && counted.size() == 1 &&
                counted[0].find("\"count\":1") != std::string::npos && !crashFingerprint.empty() && counted[0].find(crashFingerprint) != std::string::npos,
                counted.empty() ? std::string("nothing") : counted[0]);
        }
        sys::removeTree(root + "/atmosphere");
        sys::makeDirectories(root + "/atmosphere/crash_reports");

        // Not answering for a while leaves a note, which goes once it answers again.
        _putenv_s("HBP_TEST_FREEZE_SECONDS", "1");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            sys::sleepMs(3500);
            bool noted = sys::exists(root + "/data/not answering.txt");
            std::string note = noted ? readText(root + "/data/not answering.txt") : "";
            person.waitUntilIdle();
            sys::sleepMs(800);
            person.waitUntilIdle();
            report("not answering for a while leaves a note of what it was doing, gone once it answers again",
                noted && note.rfind("Stopped answering while ", 0) == 0 && !sys::exists(root + "/data/not answering.txt"), note.substr(0, 120));
        }
        _putenv_s("HBP_TEST_FREEZE_SECONDS", "");
        report("closing as it should leaves nothing to tell next time", !sys::exists(root + "/data/running.txt") && !sys::exists(root + "/data/not answering.txt"));

        // A game a job can't do goes straight away.
        _putenv_s("HBP_TEST_PROBLEM", "job");
        {
            HostPlatform platform(root, keys, console.get());
            platform.online = true;
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            opened(platform, app, person, 1);
            auto reports = sentTo(platform, "/report");
            std::string sent = reports.empty() ? "" : reports[0];
            report("a game a job couldn't do goes to the developer straight away, without the names of files",
                reports.size() == 1 && sent.find("\"kind\":\"failed-job\"") != std::string::npos &&
                    sent.find("\"title\":\"Couldn't write '...' (2002-0002), for the tests") != std::string::npos,
                sent.substr(0, 300));
            person.press(ButtonA);
            person.waitUntilIdle();
        }
        _putenv_s("HBP_TEST_PROBLEM", "");

        // A file system the system says is damaged stops the job at the game it happened on, with what to do about it, and nothing more
        // is written: the other games aren't gone on to.
        _putenv_s("HBP_TEST_PROBLEM", "damaged");
        {
            HostPlatform platform(root, keys, console.get());
            // Its report goes out here, rather than waiting for the next app, which has a report of its own to check.
            platform.online = true;
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            int ticked = 0;
            for (auto& row : app.snapshot().rows)
                ticked += row.ticked ? 1 : 0;
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            auto s = app.snapshot();
            person.shot("damaged_file_system");
            report("a damaged file system stops the job at the first game, saying what to do", ticked > 1 && s.resultsTitle == "Stopped: a damaged file system" &&
                s.results.size() == 1 && s.results[0].find("(2002-4690). The system says the file system it was writing to is damaged") != std::string::npos &&
                s.results[0].find("H2testw") != std::string::npos,
                format("%d ticked, %s | %s", ticked, s.resultsTitle.c_str(), s.results.empty() ? "" : s.results[0].c_str()));
            person.press(ButtonA);
            person.waitUntilIdle();
        }
        // What was just written coming back different stops the job at that game too, with what to do about the card, and the other games
        // aren't gone on to.
        _putenv_s("HBP_TEST_PROBLEM", "damaged data");
        {
            HostPlatform platform(root, keys, console.get());
            // Its report goes out here, as the damaged file system's does, rather than waiting for the next app.
            platform.online = true;
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            int ticked = 0;
            for (auto& row : app.snapshot().rows)
                ticked += row.ticked ? 1 : 0;
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            auto s = app.snapshot();
            person.shot("damaged_data");
            report("data coming back damaged stops the job at the first game, saying what to do about the card",
                ticked > 1 && s.resultsTitle == "Stopped: data came back damaged" && s.results.size() == 1 &&
                    s.results[0].find("What was just written came back damaged") != std::string::npos && s.results[0].find("H2testw") != std::string::npos,
                format("%d ticked, %s | %s", ticked, s.resultsTitle.c_str(), s.results.empty() ? "" : s.results[0].c_str()));
            person.press(ButtonA);
            person.waitUntilIdle();
        }
        // Found by the check that this console reads what's made, nothing is changed, and it says what to do.
        _putenv_s("HBP_TEST_PROBLEM", "damaged check");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            auto s = app.snapshot();
            person.shot("damaged_at_the_check");
            report("a damaged file system found by the console check changes nothing, saying what to do",
                s.resultsTitle == "Nothing was changed" && s.results.empty() && s.resultsAdvice.find("is damaged, so nothing more was written") != std::string::npos,
                s.resultsTitle + " | " + s.resultsDetail + " | " + s.resultsAdvice);
            person.press(ButtonA);
            person.waitUntilIdle();
        }
        _putenv_s("HBP_TEST_PROBLEM", "");

        // A compressed game that stopped with an error since the app was last open is asked about, and not starting goes to the developer.
        u64 application = console->listApplications().at(0);
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            person.press(ButtonA);
            person.waitUntilIdle();
        }
        sys::sleepMs(1100);
        writeText(root + format("/atmosphere/crash_reports/%011lld_%016llx.log", (long long)time(nullptr), (unsigned long long)application),
            "Atmosph\xC3\xA8re Crash Report (v1.7):\nResult:                          0x4A8 (2168-0002)\n");
        {
            HostPlatform platform(root, keys, console.get());
            platform.online = true;
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitFor([&] { return app.snapshot().dialog.rfind("Did ", 0) == 0; }, 60);
            std::string asked = app.snapshot().dialog;
            person.shot("real_did_it_start");
            report("a compressed game that stopped with an error since last time is asked about", asked.rfind("Did ", 0) == 0 && asked.back() == '?',
                asked + ": " + app.snapshot().dialogText);
            person.press(ButtonRight);
            person.press(ButtonA);
            person.waitFor([&] { return !sentTo(platform, "/report").empty(); }, 15);
            auto reports = sentTo(platform, "/report");
            std::string sent = reports.empty() ? "" : reports[0];
            report("not starting says what usually helps, and goes to the developer with the game's name, known by its title ID",
                app.snapshot().dialog == "What usually helps" && sent.find("\"kind\":\"game-didnt-start\"") != std::string::npos &&
                    sent.find(format("[%016llX] didn't start after being compressed", (unsigned long long)application)) != std::string::npos &&
                    sent.find(format("\"fingerprint\":\"game-didnt-start|%016llx\"", (unsigned long long)application)) != std::string::npos,
                app.snapshot().dialog + " / " + sent.substr(0, 300));
            person.shot("real_what_usually_helps");
            person.press(ButtonA);
            person.waitUntilIdle();
        }
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            report("and it's only asked the once", app.snapshot().dialog.empty(), app.snapshot().dialog);
        }

        // A compressed game the console's play history has closing a few seconds after it started is asked about too, though Atmosphère wrote
        // nothing down, as with the system's error screen or a game that closes by itself. One played for minutes isn't, and it's asked the
        // once. Each time but the last, the app was last open ten minutes ago, before all the history holds.
        sys::removeTree(root + "/atmosphere");
        sys::makeDirectories(root + "/atmosphere/crash_reports");
        long long tenMinutesAgo = (long long)time(nullptr) - 600;
        GamePlayed playedForMinutes{application, tenMinutesAgo + 100, tenMinutesAgo + 220};
        GamePlayed closedSoon{application, tenMinutesAgo + 300, tenMinutesAgo + 303};
        writeText(root + "/data/last opened.txt", std::to_string(tenMinutesAgo));
        {
            HostPlatform platform(root, keys, console.get());
            platform.played = {playedForMinutes};
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            person.settle(120);
            report("a compressed game the play history has playing for minutes isn't asked about", app.snapshot().dialog.empty(), app.snapshot().dialog);
        }
        writeText(root + "/data/last opened.txt", std::to_string(tenMinutesAgo));
        {
            HostPlatform platform(root, keys, console.get());
            platform.played = {playedForMinutes, closedSoon};
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitFor([&] { return app.snapshot().dialog.rfind("Did ", 0) == 0; }, 60);
            std::string asked = app.snapshot().dialog, said = app.snapshot().dialogText;
            person.shot("real_did_it_start_play_history");
            report("a compressed game the play history has closing 3 seconds after it started is asked about, with nothing from Atmosph\xC3\xA8re",
                asked.rfind("Did ", 0) == 0 && asked.back() == '?' && said.find("closing 3 seconds after it started") != std::string::npos &&
                    said.find("Atmosph") == std::string::npos && said.find("Another") == std::string::npos,
                asked + ": " + said);
            person.press(ButtonA);
            person.waitUntilIdle();
        }
        {
            HostPlatform platform(root, keys, console.get());
            platform.played = {playedForMinutes, closedSoon};
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            person.settle(120);
            report("and that's only asked the once too", app.snapshot().dialog.empty(), app.snapshot().dialog);
        }

        // With sending off, not starting offers to send it, which goes in the one press, without the keyboard: there's nothing more to say.
        writeText(settingsPath, "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nfrompcnetwork=0\nfrompccable=0\nsendproblems=0\n");
        sys::removeFile(root + "/config/settings.txt");
        sys::sleepMs(1100);
        writeText(root + format("/atmosphere/crash_reports/%011lld_%016llx.log", (long long)time(nullptr), (unsigned long long)application),
            "Atmosph\xC3\xA8re Crash Report (v1.7):\nResult:                          0x4A8 (2168-0002)\n");
        {
            HostPlatform platform(root, keys, console.get());
            platform.online = true;
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitFor([&] { return app.snapshot().dialog.rfind("Did ", 0) == 0; }, 60);
            person.press(ButtonRight);
            person.press(ButtonA);
            report("with sending off, not starting offers to send it", app.snapshot().dialog == "What usually helps", app.snapshot().dialog);
            person.press(ButtonA);
            person.waitFor([&] { return !sentTo(platform, "/report").empty(); }, 15);
            auto reports = sentTo(platform, "/report");
            std::string sent = reports.empty() ? "" : reports[0];
            report("which goes in the one press, without the keyboard", platform.keyboardOpened == 0 && sent.find("\"kind\":\"game-didnt-start\"") != std::string::npos &&
                sent.find(format("\"fingerprint\":\"game-didnt-start|%016llx\"", (unsigned long long)application)) != std::string::npos &&
                sent.find("\"said\":\"\"") != std::string::npos, format("keyboard %d, ", platform.keyboardOpened) + sent.substr(0, 300));
            person.waitFor([&] { return app.snapshot().dialog == "Report sent"; }, 15);
            person.press(ButtonA);
            person.waitUntilIdle();
        }

        // Turned off, what was waiting is dropped, and nothing goes.
        sys::makeDirectories(root + "/data/reports waiting");
        writeText(root + "/data/reports waiting/crash-0123456789ab.txt", "kind=crash\nfingerprint=crash|0123456789ab\ntitle=Stopped\nversion=1\n\nwhat happened\n");
        writeText(settingsPath, "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nfrompcnetwork=0\nfrompccable=0\nsendproblems=0\n");
        sys::removeFile(root + "/config/settings.txt");
        {
            HostPlatform platform(root, keys, console.get());
            platform.online = true;
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitFor([&] { return !sys::exists(root + "/data/reports waiting"); }, 10);
            person.waitUntilIdle();
            report("turned off, what was waiting is dropped, and nothing goes", !sys::exists(root + "/data/reports waiting") && platform.posted.empty(),
                format("%d sent", (int)platform.posted.size()));
        }
        _putenv_s("HBP_TEST_REPORT_SITE", "none");
        sys::removeTree(root + "/atmosphere");
        writeText(settingsPath, settingsWere);
        sys::removeFile(root + "/config/settings.txt");
    }

    // An official update installed over a game this rebuilt that's in it already only stops it starting, which the list says, and nothing is
    // made of it.
    if (nsps.size() >= 4) {
        auto console = freshConsole();
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            if (app.snapshot().tickHint == "Tick all")
                person.press(ButtonY);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            person.press(ButtonA);
            person.waitUntilIdle();
        }
        // The update by itself, as an installer would put it in.
        console->install({nsps[3]}, Storage::Sd);
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            int flagged = 0, ticked = 0;
            std::string seen;
            for (auto& row : app.snapshot().rows) {
                seen += row.name + ": " + row.note + "; ";
                if (row.note.find("no newer than what's in it") != std::string::npos) {
                    flagged++;
                    ticked += row.ticked ? 1 : 0;
                }
            }
            person.shot("real_updated_over_rebuilt");
            report("an official update installed over a game this rebuilt, that's in it already, is said to stop it starting, on that game alone", flagged == 1 && ticked == 0, seen);
        }
    }

    // A newer official update installed over a game this compressed, the way any installer puts one in, stops it starting until compressing
    // the game makes it part of it, from the copy, without the original game's file: one title at the update's version, with nothing of the
    // update left beside it, whose game data is byte for byte what the original game and the update make.
    if (nsps.size() >= 4) {
        sys::renameFile(root + "/sd/games", root + "/games kept aside");
        if (sys::isDirectory(root + "/output"))
            sys::renameFile(root + "/output", root + "/output kept aside");
        sys::removeTree(root + "/console11");
        sys::makeDirectories(root + "/sd/games");
        wipeData(root);
        std::string settings = "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ncheckwritten=1\nhidecompressed=0\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\n";
        writeText(root + "/data/settings.txt", settings + "minimumsaving=0\n");
        SimConsole console(root + "/console11", keyset);
        console.install({nsps[2]}, Storage::Sd);
        u64 application = console.listApplications().at(0);
        std::string key = format("%016llx", (unsigned long long)application);
        auto installedRow = [&](App& app, App::FullRow& out) {
            for (auto& row : app.snapshot().all) {
                if (row.tab == 0 && row.key == key) {
                    out = row;
                    return true;
                }
            }
            return false;
        };
        auto versions = [&](u32& base, u32& update, bool& patchLeft) {
            base = update = 0;
            patchLeft = false;
            for (auto& meta : console.describe(application).metas) {
                if (meta.key.type == Cnmt::MetaApplication)
                    base = meta.key.version;
                if (meta.key.type == Cnmt::MetaPatch) {
                    patchLeft = true;
                    update = meta.key.version;
                }
            }
        };
        {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            report("the base game alone gets compressed, before an update goes in over it", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle);
        }
        // The update by itself, as an installer would put it in.
        console.install({nsps[3]}, Storage::Sd);
        u32 copyVersion = 0, updateVersion = 0;
        bool patched = false;
        versions(copyVersion, updateVersion, patched);
        // However little making it part of it saves, it's to do: the game doesn't start as it is.
        writeText(root + "/data/settings.txt", settings + "minimumsaving=50\n");
        {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            App::FullRow before;
            bool found = installedRow(app, before);
            report("a newer update installed over a game this compressed is to do and ticked, saying it won't start until it's made part of it",
                patched && updateVersion > copyVersion && found && before.inToDo && before.ticked && !before.blocked && before.state == "Ready" && before.hasEstimate &&
                    before.second == "Won't start until its update is made part of it",
                format("v%u over v%u, ", updateVersion, copyVersion) + before.state + ", " + before.second + format(", ticked %d, saves %s", (int)before.ticked, before.saved.c_str()));
            person.shot("real_update_installed_over_copy");
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            std::string said;
            for (auto& line : app.snapshot().results)
                said += line + "; ";
            u32 base = 0, update = 0;
            bool patchLeft = true;
            versions(base, update, patchLeft);
            report("and compressing it makes it one title at the update's version, with nothing of the update left beside it",
                app.snapshot().resultsTitle == "Finished" && base == updateVersion && !patchLeft && console.launchVersions[application] == updateVersion,
                app.snapshot().resultsTitle + ": " + said + format(" installed v%u, update left %d, launch version %u", base, (int)patchLeft, console.launchVersions[application]));
            person.shot("real_update_installed_over_copy_done");
            App::FullRow after;
            report("and the game's done", installedRow(app, after) && after.inDone && after.state == "Done", after.state + ", " + after.second);
        }
        {
            // What the original game and the update make, read from their files.
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps[2]));
            set.add(std::make_shared<FileArchive>(nsps[3]));
            set.group();
            SourcePtr expected;
            for (auto& job : set.jobs) {
                for (auto& content : job.contents) {
                    SectionSource source;
                    for (int i = 0; i < NcaFile::SectionCount && !expected; i++) {
                        if (content.type == Cnmt::ContentTypeProgram && job.update && content.sectionAt(i, source) && source.section->fsType() == NcaFsSection::FsRomFs)
                            expected = source.owner->openRomFsImage(*source.section, source.original);
                    }
                }
            }
            // What the console has now.
            SourcePtr installed;
            TicketStore none(keyset);
            std::shared_ptr<NcaFile> program;
            for (auto& meta : console.describe(application).metas) {
                for (auto& content : meta.contents) {
                    if (meta.key.type != Cnmt::MetaApplication || content.type != Cnmt::ContentTypeProgram)
                        continue;
                    program = std::make_shared<NcaFile>(console.openContent(meta.storage, content.id, content.size), content.id.hex() + ".nca", keyset, none);
                    for (int i = 0; i < NcaFile::SectionCount && !installed; i++) {
                        if (program->section(i) && program->section(i)->fsType() == NcaFsSection::FsRomFs)
                            installed = program->openRomFsImage(*program->section(i), nullptr);
                    }
                }
            }
            i64 differ = -1;
            if (expected && installed && expected->length() == installed->length()) {
                Bytes a(1 << 20), b(1 << 20);
                for (i64 at = 0; at < expected->length() && differ < 0; at += (i64)a.size()) {
                    size_t n = (size_t)std::min<i64>((i64)a.size(), expected->length() - at);
                    expected->read(at, a.data(), n);
                    installed->read(at, b.data(), n);
                    if (memcmp(a.data(), b.data(), n) != 0)
                        differ = at;
                }
            }
            report("and its game data is byte for byte what the original game and the update make", expected && installed && expected->length() == installed->length() && differ < 0,
                format("%lld and %lld bytes, first difference in the MB at %lld", (long long)(expected ? expected->length() : -1), (long long)(installed ? installed->length() : -1), (long long)differ));
        }
        healthy(console, "after an update installed over a compressed game was made part of it");
        sys::removeTree(root + "/sd/games");
        sys::renameFile(root + "/games kept aside", root + "/sd/games");
        sys::removeTree(root + "/output");
        if (sys::isDirectory(root + "/output kept aside"))
            sys::renameFile(root + "/output kept aside", root + "/output");
        sys::removeTree(root + "/console11");
        startOver(root);
    }

    // An update file for a game that's installed goes in made part of it, compressed, without the original game's file: over the original
    // as installed, and over a copy of it this compressed.
    if (nsps.size() >= 4) {
        // What's on the card for the other tests is put aside meanwhile, and so is what they made, which has games extracted from
        // the same game in it, which would be the game.
        sys::renameFile(root + "/sd/games", root + "/games kept aside");
        if (sys::isDirectory(root + "/output"))
            sys::renameFile(root + "/output", root + "/output kept aside");
        for (bool compressedFirst : {false, true}) {
            std::string label = compressedFirst ? "over a compressed copy" : "over the original";
            sys::removeTree(root + "/console10");
            sys::removeTree(root + "/sd/games");
            sys::makeDirectories(root + "/sd/games");
            wipeData(root);
            writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=1\nminimumsaving=0\ncheckwritten=1\nhidecompressed=0\nmoresettings=1\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\n");
            SimConsole console(root + "/console10", keyset);
            console.install({nsps[2]}, Storage::Sd);
            u64 application = console.listApplications().at(0);
            if (compressedFirst) {
                HostPlatform platform(root, keys, &console);
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                person.press(ButtonX);
                person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
                person.press(ButtonA);
                person.waitUntilIdle();
                report("the base game alone gets compressed first", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle);
            }
            {
                Bytes update = readWhole(nsps[3]);
                sys::File out(root + "/sd/games/the update.nsp", sys::File::Mode::Create);
                out.write(0, update.data(), update.size());
            }
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            std::string seen;
            bool listed = false;
            for (auto& row : app.snapshot().rows) {
                seen += row.name + ": " + row.detail + "; ";
                listed = listed || row.detail.find("for the installed game") != std::string::npos;
            }
            report("an update for an installed game is on Game files, " + label, listed, seen);
            person.shot(compressedFirst ? "real_update_over_copy" : "real_update_over_original");
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            std::string said;
            for (auto& line : app.snapshot().results)
                said += line + "; ";
            InstalledGame game = console.describe(application);
            u32 baseVersion = 0;
            bool patchLeft = false;
            for (auto& meta : game.metas) {
                if (meta.key.type == Cnmt::MetaApplication)
                    baseVersion = meta.key.version;
                patchLeft = patchLeft || meta.key.type == Cnmt::MetaPatch;
            }
            report("and goes in made part of the game, " + label, app.snapshot().resultsTitle == "Finished" && baseVersion > 0 && !patchLeft,
                app.snapshot().resultsTitle + ": " + said + format(" installed v%u", baseVersion));
            healthy(console, "after an update went in " + label);
        }
        sys::removeTree(root + "/sd/games");
        sys::renameFile(root + "/games kept aside", root + "/sd/games");
        sys::removeTree(root + "/output");
        if (sys::isDirectory(root + "/output kept aside"))
            sys::renameFile(root + "/output kept aside", root + "/output");
        sys::removeTree(root + "/console10");
        startOver(root);
    }

    // A copy an older version made from a game that's only whole with its update kept saying so, and the console asks for an update and won't
    // start it. The overview says so, and fixing it takes that off its record and changes nothing else, while an original game that says the
    // same, which only its update would put right, is left alone.
    // In a function of its own, so the apps in it aren't on the stack for the whole of the test, which they'd overflow.
    if (nsps.size() >= 4) [&] {
        sys::renameFile(root + "/sd/games", root + "/games kept aside");
        if (sys::isDirectory(root + "/output"))
            sys::renameFile(root + "/output", root + "/output kept aside");
        sys::removeTree(root + "/console12");
        sys::makeDirectories(root + "/sd/games");
        wipeData(root);
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\nminimumsaving=0\ncheckwritten=1\nhidecompressed=0\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\n");
        SimConsole console(root + "/console12", keyset);
        console.install({nsps[2]}, Storage::Sd);
        // Named and with their icons from the start, as the app keeps the name it first read for a game whose contents stay the same.
        appearance(console);
        u64 copy = console.listApplications().at(0);
        {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            person.press(ButtonA);
            person.waitUntilIdle();
            report("a game gets compressed, to be given the mark an older version left", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle);
        }
        console.install({nsps[0]}, Storage::Sd);
        u64 original = 0;
        for (u64 application : console.listApplications())
            original = application != copy ? application : original;
        auto baseRecord = [&](u64 application, MetaKey& key) {
            for (auto& meta : console.describe(application).metas) {
                if (meta.key.type == Cnmt::MetaApplication) {
                    key = meta.key;
                    return console.getMeta(meta.storage, meta.key);
                }
            }
            return Bytes();
        };
        // As 1.4.3 left its copies of such a game, and as an original one that's only whole with its update has it.
        for (u64 application : {copy, original}) {
            MetaKey key;
            Bytes record = baseRecord(application, key);
            if (record.size() >= 8) {
                record[6] |= Cnmt::AttributeCompacted;
                console.setMeta(Storage::Sd, key, record);
            }
        }
        MetaKey copyKey;
        Bytes markedRecord = baseRecord(copy, copyKey);
        console.launchVersions.clear();
        {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.looksAtOverview = true;
            person.waitUntilIdle();
            auto wontStartLine = [&] {
                App::Snapshot now = app.snapshot();
                for (size_t i = 0; i < now.overviewLines.size(); i++) {
                    if (now.overviewLines[i].kind == "WontStart")
                        return (int)i;
                }
                return -1;
            };
            int line = wontStartLine();
            std::string lines;
            for (auto& seen : app.snapshot().overviewLines)
                lines += seen.kind + ": " + seen.text + "; ";
            report("the overview says the copy won't start, and not the original game", line >= 0 && app.snapshot().overviewLines[(size_t)line].text == "1 won't start as it is", lines);
            report("and with nothing to free, so does its headline", app.snapshot().headline == "1 game won't start as it is", app.snapshot().headline);
            person.shot("real_wont_start");
            // A tap puts the pointer on the line, and a second one presses it.
            App::Snapshot::Stop stop;
            for (auto& seen : app.snapshot().overviewStops)
                stop = seen.kind == "Line" && seen.line == line ? seen : stop;
            for (int tap = 0; tap < 2; tap++) {
                InputState touch;
                touch.touching = true;
                touch.touchX = stop.x + stop.w / 2;
                touch.touchY = stop.y + stop.h / 2;
                person.frame(touch);
                person.frame();
                person.settle(20);
            }
            App::Snapshot asked = app.snapshot();
            report("A on it says why the game won't start, and offers to fix it", asked.dialog.find("won't start as it is") != std::string::npos &&
                   asked.dialogText.find("only whole with its update") != std::string::npos && asked.dialogText.find("1.4") == std::string::npos && asked.dialogText.find("Version") == std::string::npos && asked.dialogText.find("Nothing else changes") != std::string::npos, asked.dialog + ": " + asked.dialogText);
            person.shot("real_wont_start_asked");
            // The pointer starts on Fix it.
            person.press(ButtonA);
            person.waitUntilIdle();
            std::string said;
            for (auto& result : app.snapshot().results)
                said += result + "; ";
            report("fixing it says so", app.snapshot().resultsTitle == "Finished" && said.find("Fixed") != std::string::npos, app.snapshot().resultsTitle + ": " + said);
            person.shot("real_wont_start_fixed");
            MetaKey key;
            Bytes fixedRecord = baseRecord(copy, key);
            Bytes expected = markedRecord;
            if (expected.size() >= 8)
                expected[6] &= (u8)~Cnmt::AttributeCompacted;
            report("its record no longer says it needs its update, and nothing else in it changed", markedRecord.size() >= 8 && fixedRecord == expected,
                   toHex(fixedRecord.data(), std::min<size_t>(fixedRecord.size(), 8)) + " for " + toHex(expected.data(), std::min<size_t>(expected.size(), 8)));
            report("the console is told the version there is the one to start", console.launchVersions.count(copy) && console.launchVersions[copy] == copyKey.version,
                   format("%d told", (int)console.launchVersions.size()));
            Bytes originalRecord = baseRecord(original, key);
            report("an original game that says it needs its update is left as it is", originalRecord.size() >= 8 && (originalRecord[6] & Cnmt::AttributeCompacted) && !console.launchVersions.count(original));
            person.press(ButtonA);
            person.settle();
            report("and the overview no longer says a game won't start", app.snapshot().overview && wontStartLine() < 0 && app.snapshot().headline.find("won't start") == std::string::npos, app.snapshot().headline);
        }
        // A copy made in place of a game an installer had let start on an older system asks, as 1.5.0 test 2 left it, for the system version
        // the game's files say, which this console doesn't have. Fix lowers it to the console's own, on the copy alone.
        {
            constexpr u32 Asks = 23u << 26, Console = 22u << 26 | 5u << 20;
            for (u64 application : {copy, original}) {
                MetaKey key;
                Bytes record = baseRecord(application, key);
                if (record.size() >= 8 + 0xC) {
                    wr32(record.data() + 16, Asks);
                    console.setMeta(Storage::Sd, key, record);
                }
            }
            MetaKey key;
            Bytes asking = baseRecord(copy, key);
            Bytes originalBefore = baseRecord(original, key);
            HostPlatform platform(root, keys, &console);
            platform.system = Console;
            App app(platform);
            app.start();
            Person person(app, shots);
            person.looksAtOverview = true;
            person.waitUntilIdle();
            int line = -1;
            for (size_t i = 0; i < app.snapshot().overviewLines.size(); i++)
                line = app.snapshot().overviewLines[i].kind == "WontStart" ? (int)i : line;
            report("a copy asking for a newer system version than the console's won't start, and the original asking the same isn't counted",
                   line >= 0 && app.snapshot().overviewLines[(size_t)line].text == "1 won't start as it is", line >= 0 ? app.snapshot().overviewLines[(size_t)line].text : "no line");
            App::Snapshot::Stop stop;
            for (auto& seen : app.snapshot().overviewStops)
                stop = seen.kind == "Line" && seen.line == line ? seen : stop;
            for (int tap = 0; tap < 2; tap++) {
                InputState touch;
                touch.touching = true;
                touch.touchX = stop.x + stop.w / 2;
                touch.touchY = stop.y + stop.h / 2;
                person.frame(touch);
                person.frame();
                person.settle(20);
            }
            App::Snapshot asked = app.snapshot();
            report("A on it says what the copy asks for and what the console has", asked.dialogText.find("23.0.0") != std::string::npos &&
                   asked.dialogText.find("22.5.0") != std::string::npos && asked.dialogText.find("1.4.3") == std::string::npos && asked.dialogText.find("nstaller") == std::string::npos, asked.dialog + ": " + asked.dialogText);
            person.shot("real_asks_system_asked");
            person.press(ButtonA);
            person.waitUntilIdle();
            std::string said;
            for (auto& result : app.snapshot().results)
                said += result + "; ";
            report("fixing it says so", app.snapshot().resultsTitle == "Finished" && said.find("Fixed") != std::string::npos, app.snapshot().resultsTitle + ": " + said);
            Bytes fixedRecord = baseRecord(copy, key);
            Bytes expected = asking;
            if (expected.size() >= 8 + 0xC)
                wr32(expected.data() + 16, Console);
            report("its record asks for the console's own version, and nothing else in it changed", asking.size() >= 8 + 0xC && fixedRecord == expected,
                   fixedRecord.size() >= 20 ? format("asks %08x", rd32(fixedRecord.data() + 16)) : std::string("no record"));
            report("the original game asking the same is left as it is", baseRecord(original, key) == originalBefore);
            person.press(ButtonA);
            person.settle();
            report("and the overview no longer says a game won't start", app.snapshot().overview && app.snapshot().headline.find("won't start") == std::string::npos, app.snapshot().headline);
            // Back as it was, for what follows.
            for (u64 application : {copy, original}) {
                Bytes record = baseRecord(application, key);
                if (record.size() >= 8 + 0xC) {
                    wr32(record.data() + 16, 12u << 26);
                    console.setMeta(Storage::Sd, key, record);
                }
            }
        }
        // What the console wants of each game goes in the log as the app opens, as that's why a game asks for an update before it starts: a
        // compressed game it knows a newer version of, and any game it won't start as it is. (A game that isn't known to be compressed, which
        // it only knows a newer version of, is left out: the log test has that.)
        {
            MetaKey key;
            baseRecord(copy, key);
            u32 copyVersion = key.version;
            baseRecord(original, key);
            u32 originalVersion = key.version;
            std::string copyName;
            auto openAndClose = [&] {
                HostPlatform platform(root, keys, &console);
                App app(platform);
                app.start();
                Person person(app, shots);
                person.waitUntilIdle();
                for (auto& row : app.snapshot().all)
                    copyName = row.tab == 0 && row.key == format("%016llx", (unsigned long long)copy) ? row.name : copyName;
            };
            auto count = [](const std::string& text, const std::string& what) {
                int found = 0;
                for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
                    found++;
                return found;
            };
            auto lineWith = [](const std::string& text, const std::string& what) {
                size_t at = text.find(what);
                if (at == std::string::npos)
                    return std::string();
                size_t start = text.rfind('\n', at);
                start = start == std::string::npos ? 0 : start + 1;
                return text.substr(start, text.find('\n', at) - start);
            };
            const std::string offers = "offers a newer version before starting it", wontStart = "won't start it as it is";
            console.versionList[copy] = {copyVersion + 0x10000, 0};
            openAndClose();
            std::string log = readText(root + "/data/log.txt"), line = lineWith(log, offers);
            report("the log names a compressed game the console offers a newer version of, by its name and title ID, with the versions",
                   count(log, offers) == 1 && count(log, wontStart) == 0 && !copyName.empty() &&
                   line.find(copyName + format(" [%016llX]: v%u installed", (unsigned long long)copy, copyVersion)) != std::string::npos &&
                   line.find(format("v%u as the newest", copyVersion + 0x10000)) != std::string::npos,
                   line.empty() ? format("%d lines", count(log, offers)) : line);
            console.launchVersions[original] = originalVersion + 0x10000;
            openAndClose();
            log = readText(root + "/data/log.txt");
            line = lineWith(log, wontStart);
            report("and a game the console won't start as it is, compressed or not", count(log, wontStart) == 1 &&
                   line.find(format("[%016llX]: v%u installed", (unsigned long long)original, originalVersion)) != std::string::npos &&
                   line.find(format("it wants v%u to start it", originalVersion + 0x10000)) != std::string::npos,
                   line.empty() ? std::string("not in the log") : line);
            console.versionList.clear();
            console.launchVersions.erase(original);
        }
        healthy(console, "after fixing a copy that said it needs its update");
        sys::removeTree(root + "/sd/games");
        sys::renameFile(root + "/games kept aside", root + "/sd/games");
        sys::removeTree(root + "/output");
        if (sys::isDirectory(root + "/output kept aside"))
            sys::renameFile(root + "/output kept aside", root + "/output");
        sys::removeTree(root + "/console12");
        startOver(root);
    }();

    if (nsps.size() >= 3)
        gameCardTest();

    if (nsps.size() >= 2)
        lookingInside();

    // A game that reads back damaged when it's read in full is remembered as that, rather than read in full again, for minutes, each time the
    // app opens: until it's analyzed again by hand, which reads it once more.
    // In a function of its own, so the apps in it aren't on the stack for the whole of the test, which they'd overflow.
    if (nsps.size() >= 4) [&] {
        sys::renameFile(root + "/sd/games", root + "/games kept aside");
        if (sys::isDirectory(root + "/output"))
            sys::renameFile(root + "/output", root + "/output kept aside");
        sys::removeTree(root + "/console13");
        sys::makeDirectories(root + "/sd/games");
        wipeData(root);
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=1\ndeleteasked=1\nminimumsaving=0\nhidecompressed=0\nwritelog=1\nfrompcnetwork=0\nfrompccable=0\n");
        SimConsole console(root + "/console13", keyset);
        console.install({nsps[2]}, Storage::Sd);
        appearance(console);
        u64 application = console.listApplications().at(0);
        std::string key = format("%016llx", (unsigned long long)application);
        // A byte in the middle of its game data, which a first look reads past and reading it in full doesn't.
        auto flipProgram = [&] {
            for (auto& meta : console.describe(application).metas) {
                for (auto& content : meta.contents) {
                    if (meta.key.type != Cnmt::MetaApplication || content.type != Cnmt::ContentTypeProgram)
                        continue;
                    sys::File file(console.contentPath(meta.storage, content.id), sys::File::Mode::Update);
                    u8 byte = 0;
                    file.read(content.size / 2, &byte, 1);
                    byte ^= 0x40;
                    file.write(content.size / 2, &byte, 1);
                }
            }
        };
        auto rowOf = [&](App& app) {
            for (auto& row : app.snapshot().all) {
                if (row.tab == 0 && row.key == key)
                    return row;
            }
            return App::FullRow();
        };
        flipProgram();
        {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            App::FullRow row = rowOf(app);
            report("a game that reads back damaged when it's read in full says so", row.state == "Failed" && !row.ticked, row.state + ": " + row.status);
            report("in plain words on the list", row.second == "Damaged: dump or download it again.", row.second);
        }
        // Put right, as reinstalling the same update would, which doesn't change what the game is made of.
        flipProgram();
        {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            App::FullRow row = rowOf(app);
            report("the next time the app opens, that's remembered rather than read in full again", row.state == "Failed" && !row.hasEstimate, row.state + ": " + row.status);
            person.shot("real_damaged_remembered");
            chooseInMenu(person, app, "Analyze this game again");
            person.waitUntilIdle();
            row = rowOf(app);
            report("analyzed again by hand, it's read once more, and comes out right now that it reads right", row.state != "Failed" && row.hasEstimate && row.measured,
                   row.state + ": " + row.status);
        }
        healthy(console, "after a game that read back damaged was put right");
        sys::removeTree(root + "/sd/games");
        sys::renameFile(root + "/games kept aside", root + "/sd/games");
        sys::removeTree(root + "/output");
        if (sys::isDirectory(root + "/output kept aside"))
            sys::renameFile(root + "/output kept aside", root + "/output");
        sys::removeTree(root + "/console13");
        startOver(root);
    }();

    // Looking in one folder, a game from it compressed into the NSP folder, rather than beside it, goes with its original the next time the app
    // opens, as one saved beside it does: it isn't to do again.
    // In a function of its own, so the apps in it aren't on the stack for the whole of the test, which they'd overflow.
    if (nsps.size() >= 4) [&] {
        sys::renameFile(root + "/sd/games", root + "/games kept aside");
        if (sys::isDirectory(root + "/output"))
            sys::renameFile(root + "/output", root + "/output kept aside");
        std::string originals = root + "/sd/games/originals", compressed = root + "/sd/compressed";
        sys::makeDirectories(originals);
        sys::removeTree(compressed);
        {
            Bytes bytes = readWhole(nsps[2]);
            sys::File out(originals + "/One Folder Test.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        wipeData(root);
        writeText(root + "/data/settings.txt", "welcomed=1\nproblemsasked=1\nmeasureall=0\ndeleteasked=1\ninstallgamefiles=0\nminimumsaving=0\ncheckwritten=0\nhidecompressed=0\nwritelog=1\n"
                                               "frompcnetwork=0\nfrompccable=0\nfilesfolder=" + originals + "\nnspfolder=" + compressed + "\n");
        sys::removeTree(root + "/console14");
        SimConsole console(root + "/console14", keyset);
        auto copies = [&] {
            int count = 0;
            for (auto& entry : sys::list(compressed))
                count += endsWithNoCase(entry.name, "[LZ4].nsp") ? 1 : 0;
            return count;
        };
        auto fileRow = [&](App& app) {
            for (auto& row : app.snapshot().all) {
                if (row.tab == 1)
                    return row;
            }
            return App::FullRow();
        };
        {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            person.press(ButtonA);
            person.waitUntilIdle();
            report("looking in one folder, a game from it is compressed into the NSP folder", app.snapshot().resultsTitle == "Finished" && copies() == 1,
                   format("%s, %d copies", app.snapshot().resultsTitle.c_str(), copies()));
        }
        {
            HostPlatform platform(root, keys, &console);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            App::FullRow row = fileRow(app);
            report("the next time, it's found with its original, done rather than to do again", row.inDone && !row.inToDo && row.mainFile.find("[LZ4]") != std::string::npos,
                   format("%s: %s, to do %d, done %d", row.mainFile.c_str(), row.status.c_str(), row.inToDo ? 1 : 0, row.inDone ? 1 : 0));
            person.shot("real_one_folder_copy_found");
        }
        sys::removeTree(compressed);
        sys::removeTree(root + "/sd/games");
        sys::renameFile(root + "/games kept aside", root + "/sd/games");
        sys::removeTree(root + "/output");
        if (sys::isDirectory(root + "/output kept aside"))
            sys::renameFile(root + "/output kept aside", root + "/output");
        sys::removeTree(root + "/console14");
        startOver(root);
    }();

    // Changing compression works out every game again, one unticked by hand too, and one done already: not only what's ticked.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonA);
        report("a game can be unticked before compression is changed", !app.snapshot().rows.empty() && !app.snapshot().rows[0].ticked);
        goToOption(person, app, "Compression");
        person.press(ButtonRight);
        person.press(ButtonB);
        person.waitUntilIdle();
        std::string without;
        for (auto& row : app.snapshot().rows) {
            if (!row.hasEstimate)
                without += row.name + "; ";
        }
        report("turning compression off works out every game again, ticked or not", !app.snapshot().rows.empty() && without.empty(), without);
        goToOption(person, app, "Compression");
        person.press(ButtonRight);
        person.press(ButtonB);
        person.waitUntilIdle();
    }

    // Checking for damage.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        auto checkAll = [&] {
            chooseInMenu(person, app, "Check the ticked");
            person.waitUntilIdle();
        };
        checkAll();
        person.shot("real_checked");
        report("whole games get reported as whole", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);

        console->setCardCorrupts(true);
        checkAll();
        console->setCardCorrupts(false);
        person.shot("real_checked_damaged");
        report("damage gets found", app.snapshot().resultsTitle.find("problems") != std::string::npos, app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);

        // Checking only reads, so it goes ahead on a battery under 15%.
        platform.battery = 9;
        checkAll();
        report("on a 9% battery, checking still goes ahead", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);
        platform.battery = 80;
    }

    // An extracted game gets built into an NSP again.
    {
        auto console = freshConsole();
        sys::removeTree(root + "/sd/games");
        sys::removeTree(root + "/output");
        sys::removeFile(root + "/data/list.cache");
        std::string extractedInto = root + "/output/extracted";
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps.size() > 2 ? nsps[2] : nsps[0]));
            set.group();
            extractTitle(set.jobs.at(0), set, extractedInto);
        }
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonR);
        person.waitUntilIdle();
        report("an extracted game is one game on the list of game files, not the files inside it", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));
        person.waitUntilIdle();
        person.settle();
        person.shot("real_extracted_listed");
        App::Snapshot snapshot = app.snapshot();
        report("the extracted game is listed", snapshot.rows.size() == 1 && snapshot.rows[0].hasEstimate, format("%d", (int)snapshot.rows.size()));
        person.press(ButtonX);
        person.shot("real_extracted_confirm");
        person.press(ButtonA);
        person.waitUntilIdle();
        person.shot("real_extracted_built");
        report("building it finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);

        std::string built;
        for (auto& entry : sys::list(root + "/output")) {
            if (endsWithNoCase(entry.name, ".nsp"))
                built = root + "/output/" + entry.name;
        }
        report("and there's an NSP of it", !built.empty());
        if (!built.empty()) {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(built));
            set.group();
            report("that opens as a game", set.jobs.size() == 1 && set.problems.empty());
        }
        person.waitUntilIdle();
        person.settle();
        report("which doesn't go on the list beside it", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));

        // A folder chosen with the file explorer, on the USB drive that's just been plugged in.
        std::string onUsb = root + "/usb/my games";
        extractedInto = onUsb;
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps.size() > 2 ? nsps[2] : nsps[0]));
            set.group();
            extractTitle(set.jobs.at(0), set, extractedInto);
        }
        platform.usb = true;
        platform.usbChanged = true;
        person.settle();
        report("a USB drive being plugged in gets noticed", app.snapshot().toast == "USB drive found", app.snapshot().toast);
        person.press(ButtonStickL);
        report("the left stick does nothing now", app.snapshot().screen == "Main", app.snapshot().screen);
        person.press(ButtonMinus);
        report("- does nothing on the lists any more", app.snapshot().screen == "Main" && app.snapshot().menu.empty(), app.snapshot().screen);
        goToMenuRow(person, app, "Where to look");
        person.press(ButtonA);
        // On the list of game files, it says where to look, which can be one folder chosen with the file explorer.
        auto where = app.snapshot().menu;
        std::string listedWhere;
        for (auto& item : where)
            listedWhere += item + "; ";
        report("the + menu says where to look",listedWhere.find("The SD card: Shown") != std::string::npos && listedWhere.find("A PC on the USB cable") != std::string::npos, listedWhere);
        person.shot("real_where_to_look");
        // To the folder chooser, wherever it is on the page: the game card, and a PC on both, come before it when they're there.
        for (int i = 0; i < (int)where.size(); i++) {
            if (!containsNoCase(where[(size_t)i], "look in one folder"))
                continue;
            while (app.snapshot().menuFocus != i)
                person.press(app.snapshot().menuFocus < i ? ButtonDown : ButtonUp);
            break;
        }
        person.press(ButtonA);
        report("and one folder can be chosen with the file explorer", app.snapshot().screen == "Browse", app.snapshot().screen);
        person.shot("real_browse_folder");
        while (!app.snapshot().browsing.empty())
            person.press(ButtonB);
        int drivesShown = 0;
        for (auto& entry : app.snapshot().browseEntries)
            drivesShown += entry.rfind("PC", 0) == 0 ? 0 : 1;
        report("the drives are all there to start from", drivesShown == 2, format("%d", (int)app.snapshot().browseEntries.size()));
        person.shot("real_browse_drives");
        person.press(ButtonDown);
        person.press(ButtonA);
        report("going into the USB drive", app.snapshot().browseEntries.size() == 1 && app.snapshot().browseEntries[0] == "my games", app.snapshot().browseEntries.empty() ? "" : app.snapshot().browseEntries[0]);
        person.press(ButtonA);
        App::Snapshot inside = app.snapshot();
        report("and folders holding a game are marked", inside.browseEntries.size() == 1 && inside.browseEntries[0].find("Extracted game") != std::string::npos, inside.browseEntries.empty() ? "" : inside.browseEntries[0]);
        person.shot("real_browse_game");
        person.press(ButtonX);
        report("choosing it goes back", app.snapshot().screen == "Main", app.snapshot().screen);
        person.waitUntilIdle();
        person.settle();
        snapshot = app.snapshot();
        report("and lists what's in it", snapshot.rows.size() == 1 && !snapshot.rows.empty(), format("%d", (int)snapshot.rows.size()));
        person.shot("real_folder_on_usb");
        report("the choice is kept", readText(root + "/data/settings.txt").find("filesfolder=" + onUsb) != std::string::npos);

        // NSPs going onto the USB drive too.
        goToOption(person, app, "NSP files go in");
        person.press(ButtonA);
        report("the NSP folder gets chosen in the file explorer", app.snapshot().screen == "Browse", app.snapshot().screen);
        while (!app.snapshot().browsing.empty())
            person.press(ButtonB);
        person.press(ButtonDown);
        person.press(ButtonA);
        person.press(ButtonX);
        report("and it goes back to the options", app.snapshot().screen == "Options", app.snapshot().screen);
        person.shot("real_options_folders");
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.press(ButtonX);
        report("the room gets looked at on that drive", app.snapshot().dialogText.find(root + "/usb") != std::string::npos, app.snapshot().dialogText);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("building it there finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);
        bool onDrive = false;
        for (auto& entry : sys::list(root + "/usb"))
            onDrive = onDrive || endsWithNoCase(entry.name, ".nsp");
        report("and the NSP is on the drive", onDrive);

        platform.usb = false;
        platform.usbChanged = true;
        person.settle();
        report("a drive being taken out gets noticed", app.snapshot().toast == "USB drive taken out", app.snapshot().toast);
        person.waitUntilIdle();
        sys::removeTree(root + "/usb");
        startOver(root);
        sys::removeFile(root + "/data/list.cache");
    }

    // With compression off it's a repack, called what it is, which can go in place of what's installed.
    {
        auto console = freshConsole();
        i64 before = 0;
        for (u64 id : console->listApplications())
            before += console->describe(id).totalBytes();
        sys::removeTree(root + "/output");
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToOption(person, app, "Compression");
        auto shown = [&](const char* label) {
            for (auto& option : app.snapshot().options) {
                if (option.rfind(std::string(label) + ":", 0) == 0)
                    return true;
            }
            return false;
        };
        report("with compression on, its own settings are there", shown("Minimum saving") && shown("Compression level"));
        report("there's no block size to choose", !shown("Block size"));
        person.press(ButtonRight);
        person.shot("real_options_no_compression");
        App::Snapshot off = app.snapshot();
        report("with it off, they're gone, and the focus stays on it", !shown("Minimum saving") && !shown("Compression level") &&
            off.optionFocus >= 0 && off.optionFocus < (int)off.options.size() && off.options[(size_t)off.optionFocus].rfind("Compression:", 0) == 0,
            off.optionFocus >= 0 && off.optionFocus < (int)off.options.size() ? off.options[(size_t)off.optionFocus] : "nothing");
        goToTab(person, app, 0);
        person.waitUntilIdle();
        person.settle();
        person.shot("real_repack_analyzed");
        person.press(ButtonX);
        report("repacking asks first", app.snapshot().dialog.find("Repack") == 0, app.snapshot().dialog);
        report("and says what happens to the game", app.snapshot().dialogText.find("replaced by a repacked copy") != std::string::npos, app.snapshot().dialogText);
        person.shot("real_repack_replace_confirm");
        person.press(ButtonA);
        person.waitUntilIdle();
        report("repacking what's installed finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        for (auto& line : app.snapshot().results)
            printf("  %s\n", line.c_str());
        person.shot("real_repack_replaced");
        person.press(ButtonA);
        healthy(*console, "after repacking what's installed");
        i64 after = 0;
        for (u64 id : console->listApplications())
            after += console->describe(id).totalBytes();
        printf("  %lld bytes before, %lld after\n", (long long)before, (long long)after);
        report("a game with an update comes out smaller", after < before);
        std::string log = readText(root + "/data/log.txt");
        report("the console's check is what says it takes sigpatches", log.find("files of the test copy back") != std::string::npos);
    }

    // Only saving an NSP leaves what's installed as it is.
    {
        auto console = freshConsole();
        i64 before = 0;
        for (u64 id : console->listApplications())
            before += console->describe(id).totalBytes();
        sys::removeTree(root + "/output");
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToOption(person, app, "Compression");
        person.press(ButtonRight);
        goToOption(person, app, "Installed games");
        person.press(ButtonRight);
        goToTab(person, app, 0);
        person.waitUntilIdle();
        person.settle();
        report("the button is called Repack", app.snapshot().actionWord == "Repack", app.snapshot().actionWord);
        person.shot("real_repack_list");
        person.press(ButtonX);
        report("and so is what it asks", app.snapshot().dialog.find("Repack") == 0, app.snapshot().dialog);
        person.shot("real_repack_confirm");
        person.press(ButtonA);
        std::string title;
        person.waitFor([&] { return app.snapshot().screen == "Job"; }, 30);
        person.shot("real_repacking");
        person.waitUntilIdle();
        report("repacking finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        report("and calls it that", app.snapshot().resultsDetail.find("repacked") != std::string::npos, app.snapshot().resultsDetail);
        person.shot("real_repacked");
        person.press(ButtonA);
        i64 after = 0;
        for (u64 id : console->listApplications())
            after += console->describe(id).totalBytes();
        report("what's installed isn't touched", before == after);
        std::string repacked;
        for (auto& entry : sys::list(root + "/output")) {
            if (endsWithNoCase(entry.name, ".nsp"))
                repacked = root + "/output/" + entry.name;
        }
        report("and there's an NSP", !repacked.empty() && repacked.find("[LZ4]") == std::string::npos, repacked);
        if (!repacked.empty()) {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(repacked));
            set.group();
            // With Game and DLC in one file on, as it starts, the game's file holds every DLC installed with it.
            int games = 0, dlcs = 0, installed = 0;
            u64 gameId = 0;
            for (auto& job : set.jobs) {
                if (job.isBaseGame()) {
                    games++;
                    gameId = job.main->meta.titleId;
                }
            }
            for (auto& job : set.jobs)
                dlcs += job.main->meta.type == Cnmt::MetaAddOnContent && job.main->meta.linkedId() == gameId;
            for (auto& meta : console->describe(gameId).metas)
                installed += meta.key.type == Cnmt::MetaAddOnContent;
            report("that opens as the game and the DLC installed with it", set.problems.empty() && games == 1 && dlcs == installed &&
                   (int)set.jobs.size() == 1 + dlcs, format("%d jobs, %d game, %d DLC of it, %d installed, %d problems", (int)set.jobs.size(), games,
                   dlcs, installed, (int)set.problems.size()));
        }
        std::string log = readText(root + "/data/log.txt");
        report("with no need for the console's check", log.find("files of the test copy back") == std::string::npos);
        startOver(root);
        sys::removeFile(root + "/data/list.cache");
    }

    // With compression off, a game in one piece has nothing to gain from a repack, whether it was repacked here or never had an update, so
    // once repacked, a game is still under Done when the app opens again. Only what had been done since it opened used to be.
    {
        auto console = freshConsole();
        writeText(root + "/data/settings.txt", readText(root + "/data/settings.txt") + "compress=0\n");
        auto count = [](App& app, int& toDo, int& done, std::string& seen) {
            toDo = done = 0;
            seen.clear();
            for (auto& row : app.snapshot().all) {
                if (row.tab != 0)
                    continue;
                toDo += row.inToDo ? 1 : 0;
                done += row.inDone ? 1 : 0;
                seen += row.name + ": " + row.second + (row.ticked ? ", ticked" : "") + "; ";
            }
        };
        int toDo = 0, done = 0;
        std::string seen;
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 0);
            person.waitUntilIdle();
            person.settle();
            count(app, toDo, done, seen);
            report("with compression off, installed games with their update beside them are to do", toDo == 2 && done == 0, seen);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            report("and repacking them is asked about", app.snapshot().dialog.find("Repack") == 0, app.snapshot().dialog);
            person.press(ButtonA);
            person.waitUntilIdle();
            if (app.snapshot().screen == "Results")
                person.press(ButtonA);
            person.settle();
            count(app, toDo, done, seen);
            report("once repacked, they're done", toDo == 0 && done == 2, seen);
        }
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 0);
            person.waitUntilIdle();
            person.settle();
            count(app, toDo, done, seen);
            report("and when the app opens again, they're still done, in one piece with nothing to gain", toDo == 0 && done == 2 && seen.find("no update") != std::string::npos, seen);
            person.shot("real_repacked_reopened");
        }
        healthy(*console, "after repacking with compression off and opening again");
        startOver(root);
        sys::removeFile(root + "/data/list.cache");
    }

    // With compression off, a game with no update has nothing to gain: it starts unticked, under Done, saying why. Ticked by hand, it may be
    // for something else, so it's asked about.
    {
        const std::string& alone = nsps.size() > 2 ? nsps[2] : nsps[0];
        sys::removeTree(root + "/sd/games");
        sys::makeDirectories(root + "/sd/games");
        std::string copied = root + "/sd/games/alone.nsp";
        {
            Bytes bytes = readWhole(alone);
            sys::File out(copied, sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        sys::removeTree(root + "/output");
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToOption(person, app, "Compression");
        person.press(ButtonRight);
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.settle();
        App::FullRow lone;
        for (auto& row : app.snapshot().all) {
            if (row.tab == 1 && row.mainFile == copied)
                lone = row;
        }
        // The row says where the file is, so it only has room for the start of why: the rest is in its details.
        report("with compression off, a game with no update starts unticked, under Done, saying why", lone.mainFile == copied && !lone.ticked && lone.inDone && !lone.inToDo &&
            lone.second.find("Nothing to gain") == 0, format("ticked %d, to do %d, done %d: %s", lone.ticked ? 1 : 0, lone.inToDo ? 1 : 0, lone.inDone ? 1 : 0, lone.second.c_str()));
        // It starts on Everything, as games that are done aren't hidden here, and Done is just to the left of it.
        std::string from = app.snapshot().views[1];
        person.press(ButtonLeft);
        std::string went = app.snapshot().views[1];
        person.press(ButtonRight);
        report("and Done is there to go to, with compression off too", from == "Everything" && went == "Done" && app.snapshot().views[1] == "Everything", from + " -> " + went);
        // With nothing saved to go by, Y only goes between all and none, and four times round leaves it as it was.
        std::string offered;
        for (int i = 0; i < 4; i++) {
            offered += app.snapshot().tickHint + "; ";
            person.press(ButtonY);
        }
        report("with compression off, Y doesn't offer what's worth it", offered.find("Worth it") == std::string::npos && !app.snapshot().rows.empty() && !app.snapshot().rows[0].ticked, offered);
        // Ticked by hand, then.
        person.press(ButtonA);
        report("it can be ticked by hand", !app.snapshot().rows.empty() && app.snapshot().rows[0].ticked);
        person.press(ButtonX);
        App::Snapshot asked = app.snapshot();
        report("a game with no update gets asked about", asked.dialog.find("no update") != std::string::npos, asked.dialog);
        person.shot("real_no_update_question");
        person.press(ButtonB);
        report("cancelling leaves the ticks as they were", !app.snapshot().rows.empty() && app.snapshot().rows[0].ticked && app.snapshot().dialog.empty(), app.snapshot().dialog);
        person.press(ButtonX);
        person.press(ButtonA);
        report("unticking it leaves nothing to repack", app.snapshot().dialog.find("Nothing left") != std::string::npos && !app.snapshot().rows[0].ticked, app.snapshot().dialog);
        person.press(ButtonA);
        person.press(ButtonY);
        person.press(ButtonX);
        person.press(ButtonRight);
        person.press(ButtonA);
        report("it can be repacked anyway", app.snapshot().dialog.find("Repack this") == 0, app.snapshot().dialog);
        person.press(ButtonB);
        report("and installing it doesn't get asked about at all", chooseInMenu(person, app, "Install the ticked") && app.snapshot().dialog.find("Install this") == 0, app.snapshot().dialog);
        person.press(ButtonB);
        startOver(root);
        sys::removeFile(root + "/data/list.cache");
    }

    // A game, its update and its DLC are one row, and so are copies of them. A compressed copy as new as what it was made from takes their place.
    if (nsps.size() > 4) {
        std::string games = root + "/sd/games";
        auto copyTo = [&](const std::string& from, const std::string& to) {
            Bytes bytes = readWhole(from);
            sys::File out(to, sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        };
        sys::removeTree(games);
        sys::makeDirectories(games + "/copy");
        copyTo(nsps[2], games + "/base.nsp");
        copyTo(nsps[3], games + "/update.nsp");
        copyTo(nsps[4], games + "/dlc.nsp");
        copyTo(nsps[2], games + "/copy/base.nsp");
        {
            wipeData(root);
            auto console = freshConsole();
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            auto rows = app.snapshot().rows;
            report("a game, its update and its DLC are one row", rows.size() == 1 && rows[0].detail.find("1 DLC") != std::string::npos && rows[0].detail.find("update") != std::string::npos,
                   rows.empty() ? format("%d rows", (int)rows.size()) : format("%d rows: %s", (int)rows.size(), rows[0].detail.c_str()));
            report("and the other copy is noted on it", !rows.empty() && rows[0].notes == 1, rows.empty() ? "" : format("%d", rows[0].notes));
            person.shot("real_game_with_dlc");
            // What's noted on a game is in its details, with the rest of what there is to know about it.
            bool opened = chooseInMenu(person, app, "Details") && person.waitFor([&] { return app.snapshot().insideReady; }, 60);
            std::string noted;
            for (auto& note : app.snapshot().detailsNotes)
                noted += note + "; ";
            report("what's noted is in its details", opened && noted.find("Another copy") != std::string::npos, noted);
            person.press(ButtonB);
        }

        sys::removeTree(games);
        sys::makeDirectories(games);
        copyTo(nsps[2], games + "/base.nsp");
        {
            // What this tool makes of it, as new as it is.
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(games + "/base.nsp"));
            set.group();
            ConvertOptions options;
            std::string made = games + "/" + outputFileName(set.jobs.at(0), set, options, 0);
            NspOutput nsp(made, (int)set.jobs.at(0).contents.size(), 0, true);
            TitleConverter(options, keyset).run(set.jobs.at(0), nsp);
        }
        {
            wipeData(root);
            auto console = freshConsole();
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            report("a compressed copy as new takes the original's place", app.snapshot().rows.size() == 1 && app.snapshot().rows[0].compressed && app.snapshot().rows[0].notes == 1);
            for (int i = 0; i < 3 && app.snapshot().views[1] != "To do"; i++)
                person.press(ButtonLeft);
            person.settle();
            report("and showing what's to do leaves it off", app.snapshot().rows.empty() && app.snapshot().compressedHidden == 1,
                   [&] {
                       std::string what = format("%d rows, %d hidden", (int)app.snapshot().rows.size(), app.snapshot().compressedHidden);
                       for (auto& row : app.snapshot().rows)
                           what += format("; %s / %s / compressed %d / %s", row.name.c_str(), row.detail.c_str(), row.compressed ? 1 : 0, row.note.c_str());
                       for (auto& entry : sys::list(games))
                           what += "; file " + entry.name;
                       return what;
                   }());
        }
        // What comes next goes on from the game left there before.
        sys::removeTree(games);
        sys::makeDirectories(games);
        copyTo(nsps[2], games + "/alone.nsp");
        startOver(root);
        sys::removeFile(root + "/data/list.cache");
    }

    // Installing whatever's ticked from the menu, as it is or compressed, from a file or from an extracted game.
    {
        std::string games = root + "/sd/games";
        sys::removeTree(root + "/console4");
        wipeData(root);
        sys::removeTree(root + "/output");
        SimConsole console(root + "/console4", keyset);
        HostPlatform platform(root, keys, &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.settle();
        report("a file is there to install", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));
        person.press(ButtonPlus);
        person.shot("real_menu_files");
        person.press(ButtonB);
        chooseInMenu(person, app, "Install the ticked");
        report("installing asks first", app.snapshot().dialog == "Install this game?", app.snapshot().dialog);
        person.shot("real_menu_install_confirm");
        person.press(ButtonA);
        person.waitUntilIdle();
        report("installing from the menu finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);
        std::string problem = console.checkConsistent(keyset);
        report("it's installed, and whole", problem.empty() && console.listApplications().size() == 1, problem);
        report("whatever the options say", readText(root + "/data/settings.txt").find("installgamefiles=1") == std::string::npos);

        // Saved compressed, the NSP takes the original's place on the list, as it's the same game and as new. Installing it takes no compressing.
        goToOption(person, app, "NSP files go in");
        person.press(ButtonA);
        while (!app.snapshot().browsing.empty())
            person.press(ButtonB);
        person.press(ButtonA);
        person.press(ButtonA);
        person.press(ButtonX);
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.settle();
        person.press(ButtonY);
        if (!app.snapshot().rows.empty() && !app.snapshot().rows[0].ticked)
            person.press(ButtonY);
        person.press(ButtonX);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("saving it finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);
        person.waitUntilIdle();
        person.settle();
        App::Snapshot both = app.snapshot();
        report("what was made of it takes the original's place on the list", both.rows.size() == 1 && both.rows[0].compressed && both.rows[0].notes == 1,
               both.rows.empty() ? std::string("none") : format("%d rows, compressed %d, %d notes", (int)both.rows.size(), both.rows[0].compressed ? 1 : 0, both.rows[0].notes));
        person.shot("real_files_with_output");

        std::string saved;
        for (auto& entry : sys::list(games)) {
            if (entry.name.find("[LZ4]") != std::string::npos)
                saved = games + "/" + entry.name;
        }
        report("it's where it was asked to go", !saved.empty());
        sys::removeTree(root + "/console4");
        SimConsole again(root + "/console4", keyset);
        (void)again;
    }
    {
        std::string games = root + "/sd/games";
        sys::removeTree(root + "/console5");
        sys::removeFile(root + "/data/list.cache");
        std::string original;
        for (auto& entry : sys::list(games)) {
            if (entry.name.find("[LZ4]") == std::string::npos)
                original = games + "/" + entry.name;
        }
        Bytes keep = readWhole(original);
        sys::removeFile(original);
        SimConsole console(root + "/console5", keyset);
        HostPlatform platform(root, keys, &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.settle();
        report("only what was made of it is left", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));

        // With compression off, repacking it would only uncompress it: it says how big that comes out, starts unticked, and ticked by
        // hand, it isn't asked about as coming out the same size.
        goToOption(person, app, "Compression");
        person.press(ButtonRight);
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.settle();
        App::Snapshot off = app.snapshot();
        bool grows = off.rows.size() == 1 && off.rows[0].hasEstimate && off.rows[0].after > off.rows[0].now;
        report("with compression off, a compressed file says it would grow", grows && !off.rows[0].ticked && off.rows[0].note.find("grow") != std::string::npos,
               off.rows.empty() ? std::string("none") : format("%lld now, %lld after, ticked %d: %s", (long long)off.rows[0].now, (long long)off.rows[0].after, off.rows[0].ticked ? 1 : 0, off.rows[0].note.c_str()));
        person.press(ButtonA);
        person.press(ButtonX);
        report("and ticked by hand, it isn't called the same size", app.snapshot().dialog.find("no update") == std::string::npos && !app.snapshot().dialog.empty(), app.snapshot().dialog);
        person.press(ButtonB);
        goToOption(person, app, "Compression");
        person.press(ButtonRight);
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.settle();

        // Y goes round to Tick all, past Worth it only, which a list that's yours always offers.
        for (int i = 0; i < 3 && (i == 0 || (!app.snapshot().rows.empty() && !app.snapshot().rows[0].ticked)); i++)
            person.press(ButtonY);
        chooseInMenu(person, app, "Install the ticked");
        person.press(ButtonA);
        person.waitUntilIdle();
        report("installing what's already compressed finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);
        std::string log = readText(root + "/data/log.txt");
        report("without compressing it all over again", log.find("Game data of") == std::string::npos || log.find("Game data of") < log.find("Compressing the game data"), log.substr(0, 200));
        std::string problem = console.checkConsistent(keyset);
        report("and it's whole", problem.empty(), problem);
        sys::File out(original, sys::File::Mode::Create);
        out.write(0, keep.data(), keep.size());
    }

    // An extracted game gets installed the same way.
    {
        sys::removeTree(root + "/console6");
        wipeData(root);
        sys::removeTree(root + "/sd/games");
        sys::removeTree(root + "/output");
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps.size() > 2 ? nsps[2] : nsps[0]));
            set.group();
            extractTitle(set.jobs.at(0), set, root + "/output/extracted");
        }
        SimConsole console(root + "/console6", keyset);
        HostPlatform platform(root, keys, &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        goToTab(person, app, 1);
        person.waitUntilIdle();
        person.settle();
        report("the extracted game is there to install", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));
        chooseInMenu(person, app, "Install the ticked");
        report("installing it asks first", app.snapshot().dialog == "Install this game?", app.snapshot().dialog);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("installing an extracted game finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.press(ButtonA);
        std::string problem = console.checkConsistent(keyset);
        report("it's on the console, and whole", problem.empty() && console.listApplications().size() == 1, problem);
        auto stray = console.strayFiles();
        report("and nothing's left lying around", stray.empty(), stray.empty() ? "" : stray[0]);
        report("and the folder's still there", !sys::list(root + "/output/extracted").empty());
    }

    // However much memory there is to spare, none of the new copy is kept in it: it's all read back from the card, and checked as it's read.
    for (const char* memory : {"2147483648"}) {
        _putenv_s("HBP_TEST_SPARE_MEMORY", memory);
        auto console = freshConsole();
        i64 before = 0;
        for (u64 id : console->listApplications())
            before += console->describe(id).totalBytes();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        openSettings(person, app);
        report("there's no setting for checking", optionValue(app, "Check what's written") == "(no such option)", optionValue(app, "Check what's written"));
        goToTab(person, app, 0);
        person.settle();
        person.press(ButtonX);
        report("it says it checks the copy", app.snapshot().dialogText.find("written and checked") != std::string::npos, app.snapshot().dialogText);
        person.press(ButtonA);
        std::string seen;
        std::map<std::string, bool> labels;
        double start = sys::now();
        while (app.busy() && sys::now() - start < 3600) {
            person.frame();
            std::string label = app.snapshot().label;
            if (!label.empty() && !labels[label]) {
                labels[label] = true;
                seen += label + "; ";
                if (label.find("Working out") == 0)
                    person.shot("real_job_hash");
            }
            sys::sleepMs(2);
        }
        person.settle();
        printf("  with %s bytes to spare: %s\n", memory, seen.c_str());
        report("it finishes", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        report("all of it read back and checked", seen.find("Checking every byte of the new copy") != std::string::npos && seen.find("Hashing what's still in memory") == std::string::npos, seen);
        person.press(ButtonA);
        healthy(*console, "with memory to spare");
        i64 after = 0;
        for (u64 id : console->listApplications())
            after += console->describe(id).totalBytes();
        report("and it comes out smaller all the same", after < before);
        startOver(root);
    }
    _putenv_s("HBP_TEST_SPARE_MEMORY", "");

    // What's saved is still there the next time, and is said if it can't be.
    {
        auto console = freshConsole();
        std::string folderOnCard = root + "/sd/somewhere";
        sys::makeDirectories(folderOnCard);
        std::map<std::string, std::string> wanted;
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            report("updating by itself is on to begin with", optionValue(app, "Keep this app up to date") == "On", optionValue(app, "Keep this app up to date"));
            goToOption(person, app, "Minimum saving");
            person.press(ButtonRight);
            person.press(ButtonRight);
            goToOption(person, app, "Hide games under 1 MB");
            person.press(ButtonRight);
            goToOption(person, app, "Compression level");
            person.press(ButtonLeft);
            goToOption(person, app, "Installed games");
            person.press(ButtonRight);
            goToOption(person, app, "Game files and folders");
            person.press(ButtonRight);
            goToOption(person, app, "Once a file is installed");
            person.press(ButtonRight);
            goToOption(person, app, "Run the processor faster");
            person.press(ButtonRight);
            goToOption(person, app, "Keep this app up to date");
            person.press(ButtonRight);
            goToOption(person, app, "NSP files go in");
            person.press(ButtonA);
            while (!app.snapshot().browsing.empty())
                person.press(ButtonB);
            person.press(ButtonA);
            person.press(ButtonA);
            person.press(ButtonX);
            goToTab(person, app, 0);
            person.press(ButtonPlus);
            person.press(ButtonRight);
            person.press(ButtonB);
            openSettings(person, app);
            for (auto& option : app.snapshot().options)
                wanted[option] = option;
            wanted.erase("Check for a new version: ");
        }
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            openSettings(person, app);
            App::Snapshot snapshot = app.snapshot();
            int same = 0;
            std::string different;
            for (auto& option : snapshot.options) {
                if (wanted.count(option))
                    same++;
                else if (option.rfind("Check for a new version", 0) != 0)
                    different += option + "; ";
            }
            report("every setting is as it was left", different.empty(), different);
            report("and they aren't the usual ones", optionValue(app, "Minimum saving") != "Off" && optionValue(app, "Run the processor faster") == "Off" && optionValue(app, "Keep this app up to date") == "Off", optionValue(app, "Minimum saving"));
            report("the order of the list is kept too", app.snapshot().sortedBy == "largest first", app.snapshot().sortedBy);
        }

        // Everything's kept twice, as there's no knowing what could happen to one of them.
        std::string settings = root + "/data/settings.txt";
        std::string answers = root + "/data/analysis.txt";
        report("the settings are kept in a second place", readText(root + "/config/settings.txt") == readText(settings));
        report("and so is what's been worked out", readText(root + "/config/analysis.txt") == readText(answers));
        report("what's kept ends properly", readText(settings).size() > 4 && readText(settings).substr(readText(settings).size() - 4) == "end\n");
        sys::removeFile(settings);
        sys::removeFile(answers);
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            report("the second place is enough for the settings", optionValue(app, "Run the processor faster") == "Off", optionValue(app, "Run the processor faster"));
            std::string log = readText(root + "/data/log.txt");
            report("and what's been worked out", log.find("Remembered from last time: 0 answers") == std::string::npos, log.substr(0, 300));
            report("and the log says where they came from", log.find("settings.txt read from " + root + "/config") != std::string::npos, log.substr(0, 500));
            report("and what was in the folders", log.find("In " + root + "/config: ") != std::string::npos, log.substr(0, 500));
        }

        // Half a file: the power went while it was being written.
        {
            std::string whole = readText(root + "/config/settings.txt");
            writeText(settings, whole.substr(0, whole.size() / 2));
            writeText(root + "/config/settings.txt", whole);
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            report("half a file gets passed over for the whole one", optionValue(app, "Run the processor faster") == "Off" && optionValue(app, "Keep this app up to date") == "Off", optionValue(app, "Keep this app up to date"));
        }
        report("there's only the one log", !sys::exists(root + "/data/log.1.txt") && !sys::exists(root + "/data/log.2.txt") && sys::exists(root + "/data/log.txt"));

        // Left waiting beside where it goes, by a power cut at just the wrong moment. It's whole, as it's only renamed once all of it is written,
        // unlike the half a file left there just before.
        writeText(settings, readText(root + "/config/settings.txt"));
        sys::removeFile(root + "/config/settings.txt");
        sys::renameFile(settings, settings + ".new");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            report("settings that didn't get their name are still found", optionValue(app, "Run the processor faster") == "Off", optionValue(app, "Run the processor faster"));
        }
        sys::removeFile(settings);
        sys::removeFile(settings + ".new");
        sys::removeFile(root + "/config/settings.txt");

        // Something in the way of the file itself, in both places.
        sys::makeDirectories(settings + "/in the way");
        sys::makeDirectories(root + "/config/settings.txt/in the way");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            // The settings can't be kept from the start, and that's said as soon as the list is up, before anything is pressed.
            person.settle();
            report("not being able to save gets said", app.snapshot().dialog == "That couldn't be saved", app.snapshot().dialog);
            printf("  %s\n", app.snapshot().dialogText.c_str());
            person.shot("real_cant_save");
        }
        sys::removeTree(settings);
        sys::removeTree(root + "/config/settings.txt");
        sys::removeFile(settings + ".new");
    }

    // Asking to compress while another list is still coming up: what's asked for goes first, and the list picks up again afterwards.
    {
        auto console = freshConsole();
        sys::removeTree(root + "/sd/games");
        sys::makeDirectories(root + "/sd/slow/1/2/3/4/5/6");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            _putenv_s("HBP_TEST_SLOW_LIST_MS", "2000");
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().scanning; }, 10);
            goToTab(person, app, 0);
            bool anyTicked = false;
            for (auto& row : app.snapshot().rows)
                anyTicked = anyTicked || row.ticked;
            report("with games ticked and game files still coming up", anyTicked && app.snapshot().scanning);
            double started = sys::now();
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            double waited = sys::now() - started;
            report("compressing asks straight away", app.snapshot().dialog.find("Compress") == 0 && waited < 5, format("%s after %.1f s", app.snapshot().dialog.c_str(), waited));
            person.press(ButtonB);
            _putenv_s("HBP_TEST_SLOW_LIST_MS", "");
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            report("and game files come up afterwards", app.snapshot().dialog.empty() && !app.snapshot().scanning, app.snapshot().dialog);
        }
        sys::removeTree(root + "/sd/slow");
    }

    // X while it's still analyzing, backing out of it, and X again: the question comes up from one press each time, and analysis isn't left stopped.
    {
        auto console = freshConsole();
        sys::makeDirectories(root + "/sd/slow/1/2/3/4/5/6");
        _putenv_s("HBP_TEST_SLOW_LIST_MS", "2000");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            bool analyzing = person.waitFor([&] { return app.snapshot().analyzing; }, 20);
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            report("X while analyzing asks to compress", analyzing && app.snapshot().dialog.find("Compress") == 0, app.snapshot().dialog);
            person.press(ButtonB);
            person.settle();
            // Backed out of, what was going on goes on by itself, as if X hadn't been pressed.
            bool goesOn = person.waitFor([&] { return app.snapshot().analyzing; }, 10);
            report("backing out lets analysis go on by itself", goesOn, app.snapshot().screen);
            if (!goesOn && goToMenuRow(person, app, "Go on analyzing")) {
                person.press(ButtonA);
                person.waitFor([&] { return app.snapshot().analyzing; }, 10);
            }
            bool stillAnalyzing = app.snapshot().analyzing;
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            report("X again asks from one press", app.snapshot().dialog.find("Compress") == 0, format("%s, %s", app.snapshot().dialog.c_str(), stillAnalyzing ? "while analyzing" : "after analyzing"));
            person.shot("real_x_again");
            person.press(ButtonB);
        }
        _putenv_s("HBP_TEST_SLOW_LIST_MS", "");
        sys::removeTree(root + "/sd/slow");
    }

    waitingOnPc();

    // The same on the list of game files itself, while it comes up again with what was there last time.
    {
        const std::string& alone = nsps.size() > 2 ? nsps[2] : nsps[0];
        sys::makeDirectories(root + "/sd/games");
        {
            Bytes bytes = readWhole(alone);
            sys::File out(root + "/sd/games/alone.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        sys::makeDirectories(root + "/sd/slow/1/2/3/4/5/6");
        auto console = freshConsole();
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
        }
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            _putenv_s("HBP_TEST_SLOW_LIST_MS", "2000");
            goToTab(person, app, 1);
            person.waitFor([&] { return app.snapshot().scanning && !app.snapshot().rows.empty(); }, 10);
            bool anyTicked = false;
            for (auto& row : app.snapshot().rows)
                anyTicked = anyTicked || row.ticked;
            report("with a game file ticked and its list still coming up", anyTicked && app.snapshot().scanning, format("%d rows", (int)app.snapshot().rows.size()));
            double started = sys::now();
            person.press(ButtonX);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
            double waited = sys::now() - started;
            std::string dialog = app.snapshot().dialog;
            report("pressing X on it asks straight away", !dialog.empty() && dialog.find("Nothing") == std::string::npos && waited < 5, format("%s after %.1f s", dialog.c_str(), waited));
            person.press(ButtonB);
            _putenv_s("HBP_TEST_SLOW_LIST_MS", "");
            person.waitUntilIdle();
            report("and the list comes up afterwards", app.snapshot().dialog.empty() && !app.snapshot().scanning && !app.snapshot().rows.empty(), app.snapshot().dialog);
        }
        sys::removeTree(root + "/sd/slow");
        sys::removeTree(root + "/sd/games");
    }

    // The buttons: B to quit, L and R all the way round, and sorting in the menu.
    {
        auto console = freshConsole();
        sys::removeTree(root + "/sd/games");
        sys::makeDirectories(root + "/sd/games");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            // While a list is still being looked through, B stops that, so it waits for the lists, with analyzing still going.
            person.waitFor([&] { return app.snapshot().analyzing && !app.snapshot().scanning; }, 60);
            person.press(ButtonB);
            report("B while it's analyzing asks", app.snapshot().dialog == "Quit hacBrewPackLZ?" && app.snapshot().dialogText.find("analyzing") != std::string::npos, app.snapshot().dialog);
            person.shot("real_quit_question");
            person.press(ButtonB);
            report("and B again says no", !app.wantsToQuit() && app.snapshot().dialog.empty(), app.snapshot().dialog);
            person.waitUntilIdle();
            report("what it was doing got done", !app.snapshot().rows.empty() && app.snapshot().rows[0].hasEstimate);

            // Analyzing again.
            std::string log = readText(root + "/data/log.txt");
            size_t before = 0;
            for (size_t at = log.find("Analyzing "); at != std::string::npos; at = log.find("Analyzing ", at + 1))
                before++;
            chooseInMenu(person, app, "Analyze the ticked games again");
            report("analyzing again forgets the answers", person.waitFor([&] { return app.snapshot().analyzing; }, 20));
            person.waitUntilIdle();
            log = readText(root + "/data/log.txt");
            size_t after = 0;
            for (size_t at = log.find("Analyzing "); at != std::string::npos; at = log.find("Analyzing ", at + 1))
                after++;
            report("and works them out again", after == before * 2, format("%d then %d", (int)before, (int)after));

            // Sorting.
            person.press(ButtonStickR);
            report("the right stick does nothing now", app.snapshot().sortedBy == "best saving first", app.snapshot().sortedBy);
            person.press(ButtonPlus);
            report("+ opens the menu", !app.snapshot().menu.empty());
            person.shot("real_menu");

            // Holding a direction down keeps going.
            {
                InputState held;
                held.held = ButtonDown;
                for (int i = 0; i < 60; i++)
                    person.frame(held);
                person.frame();
                report("holding down goes down the menu", app.snapshot().menuFocus >= 2, format("%d", app.snapshot().menuFocus));
                held.held = ButtonUp;
                for (int i = 0; i < 90; i++)
                    person.frame(held);
                person.frame();
                report("and holding up comes back", app.snapshot().menuFocus == 0, format("%d", app.snapshot().menuFocus));
            }
            report("with the sorting on one row", app.snapshot().menu[0] == "Sort by: Best saving", app.snapshot().menu[0]);
            person.press(ButtonRight);
            report("changed with right", app.snapshot().menu[0] == "Sort by: Size" && app.snapshot().sortedBy == "largest first", app.snapshot().menu[0]);
            person.press(ButtonRight);
            report("and right again", app.snapshot().menu[0] == "Sort by: Name" && app.snapshot().sortedBy == "by name", app.snapshot().menu[0]);
            person.press(ButtonRight);
            report("and round to the start", app.snapshot().menu[0] == "Sort by: Best saving", app.snapshot().menu[0]);
            person.press(ButtonLeft);
            report("and back with left", app.snapshot().menu[0] == "Sort by: Name", app.snapshot().menu[0]);
            person.press(ButtonRight);
            person.press(ButtonB);
            report("B closes the menu without quitting", app.snapshot().menu.empty() && !app.wantsToQuit());

            // Refreshing.
            {
                const std::string& alone = nsps.size() > 2 ? nsps[2] : nsps[0];
                // Extracted games left by what came before are on this list too, so they go first.
                sys::removeTree(root + "/output/extracted");
                goToTab(person, app, 1);
                person.waitUntilIdle();
                chooseInMenu(person, app, "Refresh the list");
                person.waitUntilIdle();
                person.settle();
                person.settle();
                report("nothing's there to begin with", app.snapshot().rows.empty(), format("%d", (int)app.snapshot().rows.size()));
                Bytes bytes = readWhole(alone);
                sys::File out(root + "/sd/games/new one.nsp", sys::File::Mode::Create);
                out.write(0, bytes.data(), bytes.size());
                out.close();
                chooseInMenu(person, app, "Refresh the list");
                person.waitUntilIdle();
                person.settle();
                report("refreshing finds what's new", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));
            }

            // L and R only go between the overview and the lists: the settings are only come to on purpose, from the + menu.
            goToTab(person, app, 0);
            person.press(ButtonL);
            report("L from the first list goes to the overview, not the settings", app.snapshot().overview && app.snapshot().screen == "Main", app.snapshot().screen);
            person.press(ButtonR);
            report("and R back round", app.snapshot().tab == 0, format("%d", app.snapshot().tab));
            report("the + menu has the settings", chooseInMenu(person, app, "Settings ...") && app.snapshot().screen == "Options", app.snapshot().screen);
            person.shot("real_settings_screen");
            person.press(ButtonL);
            person.press(ButtonR);
            report("L and R do nothing in the settings", app.snapshot().screen == "Options" && app.snapshot().tab == 0, app.snapshot().screen);
            person.press(ButtonB);
            report("B on the settings goes back to the list", app.snapshot().screen == "Main" && app.snapshot().dialog.empty() && app.snapshot().tab == 0, app.snapshot().screen + " " + app.snapshot().dialog);
            person.press(ButtonB);
            report("and B there asks to quit", !app.wantsToQuit() && app.snapshot().dialog == "Quit hacBrewPackLZ?", app.snapshot().dialog);
            person.shot("real_quit_settings");
            person.press(ButtonA);
            report("and A goes", app.wantsToQuit());
        }
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            // Something's on the screen before what was there last time is read, which is what takes a while on a full card.
            bool drawnEarly = false;
            size_t rowsThen = 0;
            app.whenItCanBeDrawn = [&] {
                drawnEarly = true;
                rowsThen = app.snapshot().rows.size();
                std::vector<u32> pixels(1280 * 720);
                Canvas canvas(pixels.data(), 1280, 720, 1280);
                app.drawOpening(canvas);
                writePng(shots + "/real_opening.png", pixels.data(), 1280, 720);
            };
            app.start();
            report("it shows it's opening before the lists are read", drawnEarly && rowsThen == 0 && !app.snapshot().rows.empty(), format("%d, %d then, %d after", drawnEarly ? 1 : 0, (int)rowsThen, (int)app.snapshot().rows.size()));
            Person person(app, shots);
            person.waitUntilIdle();
            std::string log = readText(root + "/data/log.txt");
            report("the answers are still there next time", log.find("Analyzing") == std::string::npos, log.substr(0, 300));
            report("as the log says", log.find("Remembered from last time") != std::string::npos);
            person.press(ButtonB);
            report("B asks even with nothing going on", !app.wantsToQuit() && app.snapshot().dialog == "Quit hacBrewPackLZ?", app.snapshot().dialog);
            person.press(ButtonB);
            report("and B again stays", !app.wantsToQuit() && app.snapshot().dialog.empty(), app.snapshot().dialog);
        }

        // A game that couldn't be analyzed doesn't get tried again every time, only when it's asked for.
        {
            std::string answers = readText(root + "/data/analysis.txt");
            size_t tab = answers.find('\t');
            size_t end = answers.find('\n', tab);
            writeText(root + "/data/analysis.txt", answers.substr(0, tab + 1) + "failed It didn't work for some reason" + answers.substr(end));
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            std::string log = readText(root + "/data/log.txt");
            report("what couldn't be worked out isn't tried again by itself", log.find("Analyzing") == std::string::npos);
            bool said = false;
            for (auto& row : app.snapshot().rows)
                said = said || row.note == "It didn't work for some reason";
            report("and it says why", said);
            std::string line;
            for (auto& row : app.snapshot().all)
                line = row.state == "Failed" ? row.second : line;
            report("on the list, plainly, and where to read the rest", line == "Something went wrong. Its details say what.", line);
            person.shot("real_remembered_failure");
            App::Snapshot failedOne = app.snapshot();
            size_t which = 0;
            while (which < failedOne.rows.size() && failedOne.rows[which].note != "It didn't work for some reason")
                which++;
            report("and it comes up unticked", which < failedOne.rows.size() && !failedOne.rows[which].ticked);
            for (size_t i = 0; i < which; i++)
                person.press(ButtonDown);
            // The list says it in a few plain words, so the failure itself is in its details.
            bool about = chooseInMenu(person, app, "Details") && person.waitFor([&] { return app.snapshot().insideReady; }, 60);
            std::string noted;
            for (auto& note : app.snapshot().detailsNotes)
                noted += note + "; ";
            report("and its details say it in full", about && noted.find("It didn't work for some reason") != std::string::npos, noted);
            person.shot("real_about_failure");
            person.press(ButtonB);
            report("which close again", app.snapshot().screen == "Main" && app.snapshot().dialog.empty(), app.snapshot().screen + " " + app.snapshot().dialog);
            person.press(ButtonA);
            chooseInMenu(person, app, "Analyze the ticked games again");
            person.waitUntilIdle();
            bool allKnown = true;
            for (auto& row : app.snapshot().rows)
                allKnown = allKnown && row.hasEstimate && row.note != "It didn't work for some reason";
            report("until it's asked to", allKnown);
        }
        // One that wanted keys gets another go each time, as they may have been dumped again since.
        {
            std::string answers = readText(root + "/data/analysis.txt");
            size_t tab = answers.find('\t');
            size_t end = answers.find('\n', tab);
            writeText(root + "/data/analysis.txt", answers.substr(0, tab + 1) + "failed The key area key for generation 0b is not in your keys, it is needed for x.nca" + answers.substr(end));
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            bool allKnown = true;
            for (auto& row : app.snapshot().rows)
                allKnown = allKnown && row.hasEstimate && row.note.find("not in your keys") == std::string::npos;
            report("a game that wanted keys is tried again by itself", allKnown);
            report("and that isn't kept", readText(root + "/data/analysis.txt").find("not in your keys") == std::string::npos);
        }
        startOver(root);
        sys::removeFile(root + "/data/list.cache");
        sys::removeTree(root + "/sd/games");
    }

    // Where apps keep their own things is only looked through near the top, and hidden folders not at all, as that's where thousands of
    // folders with no games in them are.
    {
        const std::string& alone = nsps.size() > 2 ? nsps[2] : nsps[0];
        Bytes bytes = readWhole(alone);
        auto put = [&](const std::string& folder) {
            sys::makeDirectories(folder);
            sys::File out(folder + "/alone.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        };
        auto console = freshConsole();
        sys::removeTree(root + "/sd/games");
        put(root + "/sd/switch/someapp/games");
        put(root + "/sd/switch/someapp/cache/deep");
        put(root + "/sd/.hidden");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            std::string log = readText(root + "/data/log.txt");
            size_t at = log.find("Went through");
            std::string said = at == std::string::npos ? "" : log.substr(at, log.find('\n', at) - at);
            report("a game file just inside an app's folder is found, and not those deeper down or in hidden folders", said.find("found 1 game files") != std::string::npos, said);
            report("and what's left out is said", said.find("left out 2 ") != std::string::npos, said);
        }
        sys::removeTree(root + "/sd/switch");
        sys::removeTree(root + "/sd/.hidden");
    }

    // The list on the screen comes first.
    {
        sys::makeDirectories(root + "/sd/many");
        for (int i = 0; i < 1500; i++)
            writeText(root + "/sd/many/" + format("nothing %d.nsp", i), "not a game");
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonR);
        person.waitFor([&] { return app.snapshot().scanning; }, 5);
        person.press(ButtonL);
        report("going back to a list goes back to it", app.snapshot().tab == 0);
        person.waitUntilIdle();
        std::string log = readText(root + "/data/log.txt");
        report("and the other one carries on being looked through", log.find("Stopped") == std::string::npos && log.find("of them opened") != std::string::npos, log.substr(log.size() > 300 ? log.size() - 300 : 0));
        sys::removeTree(root + "/sd/many");
        sys::removeFile(root + "/data/list.cache");
    }

    // A list that's taking a while, as a big drive would, stops with B, rather than the app, and stays stopped until it's refreshed.
    {
        sys::makeDirectories(root + "/sd/many");
        for (int i = 0; i < 1500; i++)
            writeText(root + "/sd/many/" + format("nothing %d.nsp", i), "not a game");
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonR);
        person.waitFor([&] { return app.snapshot().scanning; }, 5);
        person.shot("real_files_looking");
        person.press(ButtonB);
        report("B while looking doesn't quit", !app.wantsToQuit());
        person.waitFor([&] { return !app.snapshot().scanning && app.snapshot().toast.find("Stopped looking") == 0; }, 10);
        report("it stops looking, and says so", !app.snapshot().scanning && app.snapshot().toast.find("Stopped looking") == 0, app.snapshot().toast);
        person.shot("real_files_stopped");
        person.waitUntilIdle();
        std::string log = readText(root + "/data/log.txt");
        report("and doesn't start again by itself", log.find("Stopped looking for game files") != std::string::npos && log.find("of them opened") == std::string::npos,
               log.substr(log.size() > 300 ? log.size() - 300 : 0));
        report("after which B quits as before", (person.press(ButtonB), app.wantsToQuit() || !app.snapshot().dialog.empty()));
        sys::removeTree(root + "/sd/many");
        sys::removeFile(root + "/data/list.cache");
    }

    // Games that small with nothing else to them are hidden, unless that's turned off.
    {
        auto console = freshConsole();
        sys::removeTree(root + "/output");
        {
            TitleSet set(keyset);
            set.add(std::make_shared<FileArchive>(nsps.size() > 2 ? nsps[2] : nsps[0]));
            set.group();
            extractTitle(set.jobs.at(0), set, root + "/output/extracted");
        }
        std::string game;
        for (auto& entry : sys::list(root + "/output/extracted"))
            game = root + "/output/extracted/" + entry.name;
        sys::removeTree(game + "/romfs");
        i64 bytes = ExtractedGame::open(game).inputBytes;
        if (bytes < (1 << 20)) {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToTab(person, app, 1);
            person.waitUntilIdle();
            report("a game under 1 MB stays out of the list", app.snapshot().rows.empty(), format("%d", (int)app.snapshot().rows.size()));
            goToOption(person, app, "Hide games under 1 MB");
            person.press(ButtonRight);
            goToTab(person, app, 1);
            person.waitUntilIdle();
            person.settle();
            report("until that's turned off", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));
        } else {
            printf("  that game is too large to try this with: %lld bytes\n", (long long)bytes);
        }
        sys::removeTree(root + "/output");
        startOver(root);
        sys::removeFile(root + "/data/list.cache");
    }

    // Updating itself.
    if (const char* folder = getenv("UPDATE_DIR")) {
        std::string dir = folder;
        const std::string listing = "https://gitlab.com/api/v4/projects/ismaellozanoperezserrano%2Fhacbrewpacklz/releases?per_page=1";
        const std::string base = "https://gitlab.com/ismaellozanoperezserrano/hacbrewpacklz/-/releases/v9.9.9/downloads/";
        std::string program = root + "/program.bin";
        auto attempt = [&](const std::function<void(HostPlatform&)>& setUp) {
            writeText(program, "the old program");
            auto console = freshConsole();
            HostPlatform platform(root, keys, console.get());
            platform.online = true;
            platform.program = program;
            sys::makeDirectories(root + "/data");
            writeText(root + "/data/settings.txt", "updates=0\nmoresettings=1\nwritelog=1\nmeasureall=0\ndeleteasked=1\n");
            std::string text = "[{\"name\":\"hacBrewPackLZ 9.9.9\",\"tag_name\":\"v9.9.9\",\"description\":\"\"}]";
            platform.web[listing] = Bytes(text.begin(), text.end());
            platform.web[base + "hacbrewpacklz-update.txt"] = readWhole(dir + "/hacbrewpacklz-update.txt");
            platform.web[base + "hacbrewpacklz-update.sig"] = readWhole(dir + "/hacbrewpacklz-update.sig");
            platform.web[base + "program.bin"] = readWhole(dir + "/program.bin");
            setUp(platform);
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitUntilIdle();
            goToOption(person, app, "Check for a new version");
            person.press(ButtonA);
            person.waitFor([&] { return !app.snapshot().dialog.empty() || app.snapshot().updateState.find("latest") != std::string::npos; }, 10);
            App::Snapshot result = app.snapshot();
            person.shot("real_update_" + std::to_string(sys::list(shots).size()));
            return result;
        };

        Bytes wanted = readWhole(dir + "/program.bin");
        App::Snapshot done = attempt([](HostPlatform&) {});
        report("a signed release gets installed", readWhole(program) == wanted, done.dialog + " " + done.dialogText);
        report("and says so", done.dialog.find("Updated to version 9.9.9") == 0, done.dialog);

        done = attempt([&](HostPlatform& platform) { platform.web[base + "hacbrewpacklz-update.sig"][20] ^= 1; });
        report("a bad signature keeps the old program", readText(program) == "the old program" && done.dialogText.find("signature") != std::string::npos, done.dialogText);

        done = attempt([&](HostPlatform& platform) { platform.web[base + "hacbrewpacklz-update.txt"][10] ^= 1; });
        report("so does a changed list of what's in the release", readText(program) == "the old program" && done.dialogText.find("signature") != std::string::npos, done.dialogText);

        done = attempt([&](HostPlatform& platform) { platform.web[base + "program.bin"][4] ^= 1; });
        report("so does a damaged download", readText(program) == "the old program" && done.dialogText.find("isn't what the release says") != std::string::npos, done.dialogText);

        done = attempt([&](HostPlatform& platform) {
            std::string older = "[{\"tag_name\":\"v1.0.0\"}]";
            platform.web[listing] = Bytes(older.begin(), older.end());
        });
        report("an older release gets left alone", readText(program) == "the old program" && done.updateState.find("latest") != std::string::npos, done.updateState);

        done = attempt([&](HostPlatform& platform) { platform.online = false; });
        report("not being online gets said", readText(program) == "the old program" && done.dialog == "Not connected", done.dialog);
        startOver(root);

        // Left as it is to begin with, it goes and looks by itself.
        {
            writeText(program, "the old program");
            auto console = freshConsole();
            HostPlatform platform(root, keys, console.get());
            platform.online = true;
            platform.program = program;
            std::string text = "[{\"tag_name\":\"v9.9.9\"}]";
            platform.web[listing] = Bytes(text.begin(), text.end());
            platform.web[base + "hacbrewpacklz-update.txt"] = readWhole(dir + "/hacbrewpacklz-update.txt");
            platform.web[base + "hacbrewpacklz-update.sig"] = readWhole(dir + "/hacbrewpacklz-update.sig");
            platform.web[base + "program.bin"] = readWhole(dir + "/program.bin");
            App app(platform);
            app.start();
            Person person(app, shots);
            person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 30);
            report("it updates itself without being asked", readWhole(program) == wanted && app.snapshot().dialog.find("Updated to version 9.9.9") == 0, app.snapshot().dialog);
        }
        startOver(root);
    }

    // Too old a firmware.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        platform.newFirmware = false;
        platform.battery = 12;
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        person.press(ButtonX);
        report("too old a firmware gets told so", app.snapshot().dialog.find("too old") != std::string::npos, app.snapshot().dialog);
        person.shot("real_old_firmware");
        person.press(ButtonA);

    }

    // What's been done goes out of the way, and what's next is in front of whoever comes back.
    {
        auto console = freshConsole();
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        App::Snapshot before = app.snapshot();
        report("there are games to choose from", before.rows.size() >= 2, format("%d", (int)before.rows.size()));
        if (before.rows.size() >= 2) {
            std::string done = before.rows[0].name, next = before.rows[1].name;
            person.press(ButtonY);
            if (app.snapshot().tickHint == "Untick all")
                person.press(ButtonY);
            if (app.snapshot().rows[0].ticked == false)
                person.press(ButtonA);
            for (size_t i = 1; i < before.rows.size(); i++) {
                person.press(ButtonDown);
                if (app.snapshot().rows[i].ticked)
                    person.press(ButtonA);
            }
            person.press(ButtonX);
            report("only the first is going", app.snapshot().dialog == "Compress this game?", app.snapshot().dialog);
            person.press(ButtonA);
            person.waitUntilIdle();
            person.press(ButtonA);
            person.waitUntilIdle();
            App::Snapshot after = app.snapshot();
            report("the game that's been done goes to the end of the list", after.rows.back().name == done, after.rows.back().name);
            report("and the next one's at the top", after.rows[0].name == next, after.rows[0].name);
            person.shot("real_done_at_the_end");
        }
    }

    // A game whose base can't be read doesn't count as having gone, whatever its DLC can do.
    {
        auto console = freshConsole();
        for (u64 id : console->listApplications()) {
            InstalledGame game = console->describe(id);
            bool hasDlc = std::any_of(game.metas.begin(), game.metas.end(), [](const InstalledMeta& meta) { return meta.key.type == Cnmt::MetaAddOnContent; });
            if (!hasDlc)
                continue;
            for (auto& meta : game.metas) {
                if (meta.key.type != Cnmt::MetaApplication)
                    continue;
                for (auto& content : meta.contents) {
                    if (content.type == Cnmt::ContentTypeProgram)
                        sys::removeFile(console->contentPath(meta.storage, content.id));
                }
            }
        }
        HostPlatform platform(root, keys, console.get());
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        bool saysWhy = false, bogus = false;
        for (auto& row : app.snapshot().rows) {
            saysWhy = saysWhy || !row.note.empty();
            bogus = bogus || (!row.note.empty() && row.hasEstimate);
        }
        report("a game with its base missing says so", saysWhy);
        bool tickedAnyway = false;
        for (auto& row : app.snapshot().rows)
            tickedAnyway = tickedAnyway || (!row.note.empty() && row.ticked);
        report("and doesn't stay ticked", !tickedAnyway);
        report("rather than claiming it would all go", !bogus);
        person.shot("real_base_missing");
    }

    // The first time it's opened.
    {
        auto console = freshConsole();
        sys::removeTree(root + "/data");
        sys::removeTree(root + "/config");
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            Person person(app, shots);
            person.readsWelcome = true;
            person.settle();
            report("the welcome screen comes first", app.snapshot().screen == "Welcome", app.snapshot().screen);
            person.shot("real_welcome");
            for (auto& item : app.snapshot().welcome)
                printf("  %s\n", item.c_str());
            report("a minimum of 5% to begin with", optionValue(app, "Minimum saving") == "5%", optionValue(app, "Minimum saving"));
            // Every copy is checked, so that's not asked.
            std::vector<std::string> welcome = app.snapshot().welcome;
            bool asksAboutChecking = std::any_of(welcome.begin(), welcome.end(), [](const std::string& item) { return item.rfind("Check what's written", 0) == 0; });
            report("checking isn't asked about", !asksAboutChecking);
            App::Snapshot first = app.snapshot();
            report("and it starts on what's installed", first.welcome.size() >= 7 && first.welcome[0] == "Installed games: Replace them", first.welcome.empty() ? "" : first.welcome[0]);
            report("game files get installed to begin with", first.welcome.size() >= 7 && first.welcome[1] == "Game files and folders: Install them", first.welcome.size() > 1 ? first.welcome[1] : "");
            report("and updates are automatic", first.welcome.size() >= 7 && first.welcome[4] == "Keep this app up to date: On", first.welcome.size() > 4 ? first.welcome[4] : "");
            person.press(ButtonRight);
            report("which can be changed", app.snapshot().welcome[0] == "Installed games: Save an NSP" && optionValue(app, "Installed games") == "Save an NSP", app.snapshot().welcome[0]);
            person.press(ButtonLeft);
            person.press(ButtonDown);
            person.press(ButtonDown);
            person.press(ButtonA);
            report("choosing a folder goes to the file explorer", app.snapshot().screen == "Browse", app.snapshot().screen);
            person.press(ButtonMinus);
            report("and back to the welcome screen", app.snapshot().screen == "Welcome", app.snapshot().screen);
            person.press(ButtonDown);
            person.press(ButtonRight);
            report("the minimum saving is a choice", app.snapshot().welcome[3] == "Minimum saving: 10%", app.snapshot().welcome[3]);
            person.shot("real_welcome_safe");
            person.press(ButtonLeft);
            for (int i = 0; i < 8; i++)
                person.press(ButtonDown);
            person.press(ButtonA);
            report("starting goes to the list", app.snapshot().screen == "Main", app.snapshot().screen);
            person.waitUntilIdle();
            report("what's on the list got looked at in the meantime", !app.snapshot().rows.empty());
            person.press(ButtonX);
            person.press(ButtonB);
            report("and it's remembered", readText(root + "/data/settings.txt").find("welcomed=1") != std::string::npos);
        }
        {
            HostPlatform platform(root, keys, console.get());
            App app(platform);
            app.start();
            report("it only comes up the once", app.snapshot().screen == "Main", app.snapshot().screen);
            Person person(app, shots);
            person.readsWelcome = true;
            person.settle();
            goToOption(person, app, "Welcome screen");
            person.press(ButtonA);
            report("and it can be brought back", app.snapshot().screen == "Welcome", app.snapshot().screen);
            person.press(ButtonPlus);
            report("and + leaves it", app.snapshot().screen == "Options", app.snapshot().screen);
        }
    }

    // A game file that's set to be saved as an NSP, installed from the + menu instead, and the folder chooser along the way.
    {
        sys::removeTree(root + "/console7");
        wipeData(root);
        sys::removeTree(root + "/sd/games");
        sys::makeDirectories(root + "/sd/games/more");
        sys::removeTree(root + "/output");
        const std::string& alone = nsps.size() > 2 ? nsps[2] : nsps[0];
        {
            Bytes bytes = readWhole(alone);
            sys::File out(root + "/sd/games/one to install.nsp", sys::File::Mode::Create);
            out.write(0, bytes.data(), bytes.size());
        }
        writeText(root + "/sd/games/not a game.txt", "nothing to see");
        SimConsole console(root + "/console7", keyset);
        HostPlatform platform(root, keys, &console);
        App app(platform);
        app.start();
        Person person(app, shots);
        person.waitUntilIdle();
        report("nothing's installed to begin with", app.snapshot().rows.empty(), format("%d", (int)app.snapshot().rows.size()));
        person.press(ButtonR);
        person.waitUntilIdle();
        report("the game file is on the list, and nothing else", app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));

        goToMenuRow(person, app, "Only look in one folder");
        person.press(ButtonA);
        report("the + menu opens a folder chooser", app.snapshot().screen == "Browse", app.snapshot().screen);
        person.press(ButtonMinus);
        report("and - closes it", app.snapshot().screen == "Main", app.snapshot().screen);
        goToMenuRow(person, app, "Only look in one folder");
        person.press(ButtonA);
        person.press(ButtonA);
        App::Snapshot inside = app.snapshot();
        report("in folders", !inside.browseEntries.empty() && inside.browseEntries[0] == "games", inside.browseEntries.empty() ? "" : inside.browseEntries[0]);
        person.press(ButtonA);
        inside = app.snapshot();
        report("with only folders listed", inside.browseEntries.size() == 1 && inside.browseEntries[0] == "more", inside.browseEntries.empty() ? "" : inside.browseEntries.back());
        person.press(ButtonMinus);

        goToMenuRow(person, app, "Install this game");
        person.press(ButtonA);
        bool asked = person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
        report("installing it asks first", asked && app.snapshot().dialog == "Install this game?", app.snapshot().dialog);
        person.shot("real_install_confirm");
        person.press(ButtonB);
        person.settle();
        report("saying no changes nothing", app.snapshot().screen == "Main" && console.listApplications().empty(), app.snapshot().screen);
        goToMenuRow(person, app, "Install this game");
        person.press(ButtonA);
        person.waitFor([&] { return !app.snapshot().dialog.empty(); }, 60);
        person.press(ButtonA);
        person.waitUntilIdle();
        report("and it installs", app.snapshot().resultsTitle == "Finished", app.snapshot().resultsTitle + " " + app.snapshot().resultsDetail);
        person.shot("real_install_results");
        person.press(ButtonA);
        person.press(ButtonL);
        person.waitUntilIdle();
        person.settle();
        report("on the list of what's installed", app.snapshot().tab == 0 && app.snapshot().rows.size() == 1, format("%d", (int)app.snapshot().rows.size()));
        report("and the file is kept, as it was set to be saved", sys::exists(root + "/sd/games/one to install.nsp"));
        std::string problem = console.checkConsistent(keyset);
        report("and it's whole", problem.empty() && console.listApplications().size() == 1, problem);
        auto stray = console.strayFiles();
        report("with nothing left lying around", stray.empty(), stray.empty() ? "" : stray[0]);
        sys::removeTree(root + "/sd/games");
    }

    // Installing from a PC running hacbrewpacklz send, over the network, when there's one to try with: HBP_TEST_PC says where it is, and
    // HBP_TEST_PC_SHARE which folder it's sharing.
    pcInstall();

    printf("%d passed, %d failed\n", g_passes, g_failures);
    return g_failures > 0 ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 1 << 16);
    std::string keys;
    std::vector<std::string> plain;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "-k")
            keys = argv[++i];
        else
            plain.push_back(arg);
    }
    // Nowhere to send reports, other than the stand-in a test gives it.
    _putenv_s("HBP_TEST_REPORT_SITE", "none");
    try {
        if (plain.size() == 2 && plain[0] == "icon")
            return writeIcon(plain[1]);
        if (plain.size() == 2 && plain[0] == "fonts")
            return runFonts(plain[1]);
        if (plain.size() == 2 && plain[0] == "hashtree")
            return runHashTree(atoi(plain[1].c_str()));
        if (plain.size() < 3) {
            printf("app_test -k keys folder shots demo\napp_test -k keys folder shots real base.nsp update.nsp [other.nsp]\napp_test fonts shots\napp_test icon file.jpg\n");
            return 2;
        }
        sys::makeDirectories(plain[0]);
        sys::makeDirectories(plain[1]);
        if (plain[2] == "demo")
            return runDemo(keys, plain[0], plain[1]);
        if (plain[2] == "check") {
            // An optional seed and number of steps, then the files.
            size_t next = 3;
            auto number = [&](unsigned fallback) {
                if (next < plain.size() && !plain[next].empty() && std::all_of(plain[next].begin(), plain[next].end(), ::isdigit))
                    return (unsigned)strtoul(plain[next++].c_str(), nullptr, 10);
                return fallback;
            };
            unsigned seed = number(1);
            int steps = (int)number(12);
            return runCheck(keys, plain[0], plain[1], seed, steps, std::vector<std::string>(plain.begin() + (long)next, plain.end()));
        }
        return runReal(keys, plain[0], plain[1], std::vector<std::string>(plain.begin() + 3, plain.end()));
    } catch (const std::exception& e) {
        printf("FAIL  %s\n", e.what());
        return 1;
    }
}
