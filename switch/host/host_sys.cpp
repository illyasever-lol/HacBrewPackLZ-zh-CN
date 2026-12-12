// The engine's view of a PC, so that all of it can be run and tested here.
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <random>
#include <thread>

#include "../core/sys.h"
#include "../core/remote.h"

namespace fs = std::filesystem;

namespace hbp::sys {

double now() {
    using Clock = std::chrono::steady_clock;
    static const auto start = Clock::now();
    return std::chrono::duration<double>(Clock::now() - start).count();
}

void sleepMs(int milliseconds) { std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds)); }

void randomBytes(void* out, size_t size) {
    static std::mutex lock;
    static std::random_device device;
    std::lock_guard<std::mutex> guard(lock);
    u8* b = (u8*)out;
    for (size_t i = 0; i < size; i++)
        b[i] = (u8)device();
}

static fs::path toPath(const std::string& path) { return fs::u8path(path); }

/// For the tests: the system turning down every request about these files, '|' between them, while HBP_TEST_REFUSE names them, as a real
/// console has been seen to with files in the app's own folder at start-up. As there, a file that isn't there is said not to be, unless its
/// name has a ! in front: then making it is turned down too, as a tester's console did with log.txt each time the app opened.
static std::string refusedNames() {
    const char* refused = getenv("HBP_TEST_REFUSE");
    return refused && *refused ? std::string("|") + refused + "|" : std::string();
}

static bool refusedEvenIfMissing(const std::string& path) { return refusedNames().find("|!" + path + "|") != std::string::npos; }

static bool refusedForTest(const std::string& path) {
    if (refusedEvenIfMissing(path))
        return true;
    if (refusedNames().find("|" + path + "|") == std::string::npos)
        return false;
    std::error_code error;
    return fs::exists(toPath(path), error);
}

/// For the tests: the card turning down reads of a file partway through. HBP_TEST_REFUSE_READS is the end of its path, '|', and how many
/// reads of it go through first; every read after those is turned down, as a card that stops answering does.
static bool readRefusedForTest(const std::string& path) {
    static std::mutex lock;
    static std::string counting;
    static long left = 0;
    const char* test = getenv("HBP_TEST_REFUSE_READS");
    if (!test || !*test)
        return false;
    std::string asked = test;
    size_t bar = asked.rfind('|');
    if (bar == std::string::npos || bar == 0 || path.size() < bar || path.compare(path.size() - bar, bar, asked, 0, bar) != 0)
        return false;
    std::lock_guard<std::mutex> hold(lock);
    if (counting != asked) {
        counting = asked;
        left = atol(asked.c_str() + bar + 1);
    }
    return left-- <= 0;
}

/// For the tests: the card's link to the system closed from the other end (2001-0123), as two testers' consoles had it. HBP_TEST_CARD_CLOSES is
/// the end of a path, '|', and which request about it closes the link, 1 for the first, counted afresh whenever the setting changes; an empty end
/// counts every request. "|done" after that has the request carried out before the link closes, as the system may; "|open" counts only
/// what's asked of a file already open. As on the console (askCard in nx_sys.cpp), a request that finds the link closed is asked again over a
/// new one, the first time only, unless HBP_TEST_NO_NEW_LINK is 1; a file opened over a closed link stays closed; and it's said in the log. A
/// changed setting can close the new link in turn. With the setting empty again, the next request starts afresh, as an app opened again would.
enum class Over { Link, Closed, DoneThenClosed, DoneThenAskedAgain };

static std::mutex g_linkLock;
static int g_link = 0;
static bool g_linkClosed = false, g_newLinkTried = false, g_newLinkClosedNoted = false;
static std::string g_closesSetting;
static long g_closesLeft = 0;
static std::vector<std::string> g_linkNotes;

/// What becomes of a request about path. asksAgain is for what goes through askCard on the console; a file already open doesn't. *link is the
/// link it went over.
static Over overLink(const std::string& path, const char* asked, bool asksAgain = true, int* link = nullptr) {
    std::lock_guard<std::mutex> hold(g_linkLock);
    const char* test = getenv("HBP_TEST_CARD_CLOSES");
    std::string setting = test ? test : "";
    bool closesNow = false, done = false;
    if (setting != g_closesSetting) {
        g_closesSetting = setting;
        size_t bar = setting.find('|');
        g_closesLeft = bar == std::string::npos ? 0 : atol(setting.c_str() + bar + 1);
        if (setting.empty())
            g_link = 0, g_linkClosed = g_newLinkTried = g_newLinkClosedNoted = false;
    }
    auto endsWith = [&](const char* tail) { size_t n = strlen(tail); return setting.size() > n && setting.compare(setting.size() - n, n, tail) == 0; };
    // "|open" after the number counts only what's asked of a file already open, as reading it.
    bool counted = !endsWith("|open") || !asksAgain;
    if (!setting.empty() && !g_linkClosed && g_closesLeft > 0 && counted) {
        std::string end = setting.substr(0, setting.find('|'));
        if (path.size() >= end.size() && path.compare(path.size() - end.size(), end.size(), end) == 0 && --g_closesLeft == 0) {
            g_linkClosed = closesNow = true;
            done = endsWith("|done");
        }
    }
    if (link)
        *link = g_link;
    if (!g_linkClosed)
        return Over::Link;
    if (!asksAgain)
        return closesNow && done ? Over::DoneThenClosed : Over::Closed;
    bool wasOnNewLink = g_link > 0;
    if (wasOnNewLink) {
        if (!g_newLinkClosedNoted)
            g_linkNotes.push_back(format("The SD card's new link closed too (2001-0123), when asked to %s %s. Nothing more is tried until the app opens again", asked, path.c_str()));
        g_newLinkClosedNoted = true;
    } else if (!g_newLinkTried) {
        g_newLinkTried = true;
        const char* none = getenv("HBP_TEST_NO_NEW_LINK");
        bool works = !(none && strcmp(none, "1") == 0);
        if (works)
            g_link = 1, g_linkClosed = false;
        g_linkNotes.push_back(format("The SD card stopped answering (2001-0123), when asked to %s %s. %s", asked, path.c_str(),
                                     works ? "A new link to it worked, and what follows goes over that" : "A new link to it didn't work either (2001-0123)"));
    }
    if (link)
        *link = g_link;
    bool again = !wasOnNewLink && !g_linkClosed;
    if (closesNow && done)
        return again ? Over::DoneThenAskedAgain : Over::DoneThenClosed;
    return again ? Over::Link : Over::Closed;
}

/// Whether a file opened over this link can still be used.
static bool linkStillOpen(int link) {
    std::lock_guard<std::mutex> hold(g_linkLock);
    return link == g_link && !g_linkClosed;
}

static std::string closedCode() { return "(2001-0123)"; }

struct File::Impl {
    std::shared_ptr<remote::RemoteFile> remote;
    std::mutex lock;
    FILE* file = nullptr;
    std::string path;
    int link = 0;
};

/// What a request about a file that's open meets: a closed link (2001-0123) throws, either before it's done or after.
static void throughOpenFile(const std::string& path, int link, const char* asked, const std::function<void()>& request) {
    Over over = overLink(path, asked, false);
    if (over == Over::Closed || !linkStillOpen(link)) {
        if (over != Over::DoneThenClosed)
            throw ToolError(format("Couldn't %s '%s' %s", asked, path.c_str(), closedCode().c_str()));
    }
    request();
    if (over == Over::DoneThenClosed)
        throw ToolError(format("Couldn't %s '%s' %s", asked, path.c_str(), closedCode().c_str()));
}

File::File(const std::string& path, Mode mode, i64) : _impl(new Impl) {
    if (remote::isRemote(path)) {
        if (mode != Mode::Read)
            throw ToolError("Files on a PC can only be read");
        _impl->path = path;
        _impl->remote = remote::open(path);
        return;
    }
    if (refusedForTest(path)) {
        delete _impl;
        _impl = nullptr;
        throw ToolError(format("Couldn't open '%s' (2001-0106)", path.c_str()));
    }
    bool creates = mode == Mode::Create || mode == Mode::Sized;
    Over over = overLink(path, creates ? "create file" : "open file", true, &_impl->link);
    if (over == Over::Closed) {
        delete _impl;
        _impl = nullptr;
        throw ToolError(format("Couldn't %s '%s' %s", creates ? "create" : "open", path.c_str(), closedCode().c_str()));
    }
    _impl->path = path;
#ifdef _WIN32
    const wchar_t* flags = mode == Mode::Read ? L"rb" : creates ? L"w+b" : L"r+b";
    _impl->file = _wfopen(toPath(path).c_str(), flags);
#else
    const char* flags = mode == Mode::Read ? "rb" : creates ? "w+b" : "r+b";
    _impl->file = fopen(path.c_str(), flags);
#endif
    if (!_impl->file) {
        delete _impl;
        _impl = nullptr;
        throw ToolError(format("Couldn't open '%s'", path.c_str()));
    }
    // Done, and then the answer lost: asked again over a new link, a file just made is there already (2002-0002), as the console says.
    if (over == Over::DoneThenClosed || (over == Over::DoneThenAskedAgain && creates)) {
        fclose(_impl->file);
        delete _impl;
        _impl = nullptr;
        throw ToolError(format("Couldn't %s '%s' %s", creates ? "create" : "open", path.c_str(), over == Over::DoneThenClosed ? closedCode().c_str() : "(2002-0002)"));
    }
}

File::~File() { close(); }

i64 File::size() {
    if (_impl->remote)
        return _impl->remote->size();
    throughOpenFile(_impl->path, _impl->link, "read the size of", [] {});
    std::lock_guard<std::mutex> guard(_impl->lock);
#ifdef _WIN32
    _fseeki64(_impl->file, 0, SEEK_END);
    return _ftelli64(_impl->file);
#else
    fseeko(_impl->file, 0, SEEK_END);
    return ftello(_impl->file);
#endif
}

void File::setSize(i64 size) {
    flush();
    throughOpenFile(_impl->path, _impl->link, "resize", [&] {
        std::error_code error;
        fs::resize_file(toPath(_impl->path), (uintmax_t)size, error);
        if (error)
            throw ToolError(format("Couldn't resize '%s'", _impl->path.c_str()));
    });
}

/// As the SD card does it, so that what sets room aside gets tested: the file is that size until it's put right at the end.
bool File::reserve(i64 size) {
    try {
        setSize(size);
        return true;
    } catch (const ToolError&) {
        return false;
    }
}

static void seekTo(FILE* file, i64 offset) {
#ifdef _WIN32
    _fseeki64(file, offset, SEEK_SET);
#else
    fseeko(file, offset, SEEK_SET);
#endif
}

void File::read(i64 offset, void* buffer, size_t count) {
    if (_impl->remote) {
        _impl->remote->read(offset, buffer, count);
        return;
    }
    if (count == 0)
        return;
    if (readRefusedForTest(_impl->path))
        throw ToolError(format("Couldn't read '%s' (2001-0106)", _impl->path.c_str()));
    throughOpenFile(_impl->path, _impl->link, "read", [] {});
    std::lock_guard<std::mutex> guard(_impl->lock);
    seekTo(_impl->file, offset);
    if (fread(buffer, 1, count, _impl->file) != count)
        throw ToolError(format("'%s' ended earlier than expected", _impl->path.c_str()));
}

void File::write(i64 offset, const void* buffer, size_t count) {
    if (_impl->remote)
        throw ToolError("Files on a PC can only be read");
    if (count == 0)
        return;
    throughOpenFile(_impl->path, _impl->link, "write to", [&] {
        std::lock_guard<std::mutex> guard(_impl->lock);
        seekTo(_impl->file, offset);
        if (fwrite(buffer, 1, count, _impl->file) != count)
            throw ToolError(format("Couldn't write to '%s': the disk may be full", _impl->path.c_str()));
    });
}

void File::flush() {
    if (_impl && !_impl->remote)
        throughOpenFile(_impl->path, _impl->link, "flush", [&] { fflush(_impl->file); });
}

void File::close() {
    if (_impl && _impl->remote) {
        delete _impl;
        _impl = nullptr;
        return;
    }
    if (!_impl)
        return;
    fclose(_impl->file);
    delete _impl;
    _impl = nullptr;
}

Presence presence(const std::string& path) {
    if (remote::isRemote(path))
        return remote::isDirectory(path) || remote::fileSize(path) >= 0 ? Presence::There : Presence::Missing;
    if (refusedForTest(path))
        return Presence::CantTell;
    if (Over over = overLink(path, "check"); (over == Over::Closed || over == Over::DoneThenClosed))
        return Presence::CantTell;
    std::error_code error;
    return fs::exists(toPath(path), error) ? Presence::There : Presence::Missing;
}

bool exists(const std::string& path) { return presence(path) != Presence::Missing; }

bool isDirectory(const std::string& path) {
    if (remote::isRemote(path))
        return remote::isDirectory(path);
    if (refusedForTest(path))
        return false;
    if (Over over = overLink(path, "check"); (over == Over::Closed || over == Over::DoneThenClosed))
        return false;
    std::error_code error;
    return fs::is_directory(toPath(path), error);
}

Presence folderPresence(const std::string& path) {
    if (remote::isRemote(path))
        return remote::folderPresence(path);
    if (refusedForTest(path))
        return Presence::CantTell;
    if (Over over = overLink(path, "check"); (over == Over::Closed || over == Over::DoneThenClosed))
        return Presence::CantTell;
    std::error_code error;
    return fs::is_directory(toPath(path), error) ? Presence::There : Presence::Missing;
}

std::vector<DirEntry> list(const std::string& path, bool sizes, bool* refused) {
    if (remote::isRemote(path))
        return remote::list(path, refused);
    if (Over over = refusedForTest(path) ? Over::Closed : overLink(path, "open folder"); (over == Over::Closed || over == Over::DoneThenClosed)) {
        if (refused)
            *refused = true;
        return {};
    }
    // For the tests: a folder with "slow" in its path takes this long to list, as one on a slow card or drive can.
    const char* slow = getenv("HBP_TEST_SLOW_LIST_MS");
    if (slow && *slow && path.find("slow") != std::string::npos)
        std::this_thread::sleep_for(std::chrono::milliseconds(atoi(slow)));
    std::vector<DirEntry> entries;
    std::error_code error;
    for (auto& item : fs::directory_iterator(toPath(path), error)) {
        DirEntry entry;
        entry.name = item.path().filename().u8string();
        entry.isDirectory = item.is_directory();
        entry.size = entry.isDirectory ? 0 : sizes ? (i64)item.file_size(error) : -1;
        entries.push_back(entry);
    }
    return entries;
}

i64 fileSize(const std::string& path) {
    if (remote::isRemote(path))
        return remote::fileSize(path);
    if (refusedForTest(path))
        return -1;
    if (Over over = overLink(path, "open file"); (over == Over::Closed || over == Over::DoneThenClosed))
        return -1;
    std::error_code error;
    auto size = fs::file_size(toPath(path), error);
    return error ? -1 : (i64)size;
}

void makeDirectories(const std::string& path) {
    if (remote::isRemote(path))
        return;
    if (Over over = overLink(path, "make folder"); (over == Over::Closed || over == Over::DoneThenClosed))
        return;
    std::error_code error;
    fs::create_directories(toPath(path), error);
}

Refusals refusals() { return {}; }
std::vector<std::string> takeRefusalDetails() {
    std::lock_guard<std::mutex> hold(g_linkLock);
    std::vector<std::string> taken;
    taken.swap(g_linkNotes);
    return taken;
}

void makeDirectory(const std::string& path) {
    if (Over over = overLink(path, "make folder"); (over == Over::Closed || over == Over::DoneThenClosed))
        return;
    std::error_code error;
    fs::create_directory(toPath(path), error);
}

/// Deleted, or not, as the console's answer has it: once the answer's been lost, asked again over a new link, it's not there to delete.
bool removeFile(const std::string& path) {
    if (refusedForTest(path))
        return false;
    Over over = overLink(path, "delete file");
    if (over == Over::Closed)
        return false;
    std::error_code error;
    bool removed = fs::remove(toPath(path), error);
    return over == Over::Link && removed;
}

bool removeDirectory(const std::string& path) {
    Over over = overLink(path, "delete folder");
    if (over == Over::Closed)
        return false;
    std::error_code error;
    bool removed = fs::remove(toPath(path), error);
    return over == Over::Link && removed;
}

bool removeTree(const std::string& path) {
    Over over = overLink(path, "delete folder and all in it");
    if (over == Over::Closed)
        return false;
    std::error_code error;
    bool removed = fs::remove_all(toPath(path), error) > 0;
    return over == Over::Link && removed;
}

/// For the tests: renaming anything to HBP_TEST_REFUSE_RENAME turned down the first HBP_TEST_REFUSE_RENAME_TIMES times, and then let through,
/// as a card can turn a request down for a moment.
static bool renameRefusedForTest(const std::string& to) {
    static std::mutex lock;
    static std::string counting;
    static int left = 0;
    const char* path = getenv("HBP_TEST_REFUSE_RENAME");
    const char* times = getenv("HBP_TEST_REFUSE_RENAME_TIMES");
    if (!path || !*path || to != path)
        return false;
    std::lock_guard<std::mutex> hold(lock);
    // Counted afresh whenever what's asked for changes, the path or how many times.
    std::string asked = to + "|" + (times ? times : "1");
    if (counting != asked) {
        counting = asked;
        left = times ? atoi(times) : 1;
    }
    return left-- > 0;
}

void renameFile(const std::string& from, const std::string& to) {
    if (refusedEvenIfMissing(from) || refusedEvenIfMissing(to) || renameRefusedForTest(to))
        throw ToolError(format("Couldn't rename '%s' (2001-0106)", from.c_str()));
    Over over = overLink(from, "rename");
    if (over == Over::Closed)
        throw ToolError(format("Couldn't rename '%s' %s", from.c_str(), closedCode().c_str()));
    std::error_code error;
    fs::rename(toPath(from), toPath(to), error);
    if (error)
        throw ToolError(format("Couldn't rename '%s'", from.c_str()));
    // Done, and then the answer lost: asked again over a new link, what was renamed isn't there any more (2002-0001).
    if (over != Over::Link)
        throw ToolError(format("Couldn't rename '%s' %s", from.c_str(), over == Over::DoneThenClosed ? closedCode().c_str() : "(2002-0001)"));
}

i64 knownFreeSpace(const std::string& path) {
    if (remote::isRemote(path))
        return -1;
    if (Over over = overLink(path, "free space of"); (over == Over::Closed || over == Over::DoneThenClosed))
        return -1;
    // For the tests: a disk with this much free, less what the files in that folder take, so it goes down as one is written.
    if (const char* test = getenv("HBP_TEST_FREE_SPACE"); test && *test) {
        fs::path folder = fs::is_directory(toPath(path)) ? toPath(path) : toPath(path).parent_path();
        i64 used = 0;
        std::error_code error;
        for (auto& entry : fs::directory_iterator(folder, error)) {
            if (entry.is_regular_file(error))
                used += (i64)entry.file_size(error);
        }
        return std::max<i64>(strtoll(test, nullptr, 10) - used, 0);
    }
    std::error_code error;
    auto info = fs::space(toPath(path), error);
    return error ? -1 : (i64)info.available;
}

i64 freeSpace(const std::string& path) { return std::max<i64>(knownFreeSpace(path), 0); }

i64 totalSpace(const std::string& path) {
    if (Over over = overLink(path, "total space of"); (over == Over::Closed || over == Over::DoneThenClosed))
        return 0;
    std::error_code error;
    auto info = fs::space(toPath(path), error);
    return error ? 0 : (i64)info.capacity;
}

i64 largestFile(const std::string&) {
    // For the tests: a drive that, like FAT32, can't hold a file this large, scaled down to the tests' games.
    const char* test = getenv("HBP_TEST_LARGEST_FILE");
    return test && *test ? strtoll(test, nullptr, 10) : INT64_MAX;
}

i64 spareMemory() {
    // There's only as much as a test asks for.
    const char* wanted = getenv("HBP_TEST_SPARE_MEMORY");
    return wanted ? atoll(wanted) : 0;
}

i64 workMemory() {
    const char* wanted = getenv("HBP_TEST_WORK_MEMORY");
    return wanted && *wanted ? atoll(wanted) : INT64_MAX;
}

// The PC's heap isn't the console's, so there's nothing about it worth putting in a log.
HeapUse heapUse(bool) { return HeapUse(); }
std::string refusedAllocations() { return std::string(); }
void noteRefusalForLog(size_t) {}

void commit(const std::string& path) { overLink(path, "commit"); }

struct Mutex::Impl {
    std::mutex value;
};
Mutex::Mutex() : _impl(new Impl) {}
Mutex::~Mutex() { delete _impl; }
void Mutex::lock() { _impl->value.lock(); }
void Mutex::unlock() { _impl->value.unlock(); }
bool Mutex::tryLock() { return _impl->value.try_lock(); }

struct CondVar::Impl {
    std::condition_variable_any value;
};
CondVar::CondVar() : _impl(new Impl) {}
CondVar::~CondVar() { delete _impl; }
void CondVar::wait(Mutex& mutex) { _impl->value.wait(mutex); }
void CondVar::wakeOne() { _impl->value.notify_one(); }
void CondVar::wakeAll() { _impl->value.notify_all(); }

struct Thread::Impl {
    std::thread value;
};

Thread::~Thread() { join(); }

void Thread::start(std::function<void()> work, int, size_t, bool) {
    _impl = new Impl;
    _impl->value = std::thread(std::move(work));
}

void Thread::join() {
    if (!_impl)
        return;
    _impl->value.join();
    delete _impl;
    _impl = nullptr;
}

int workerCount() { return std::max(1, (int)std::thread::hardware_concurrency()); }
int workerCore(int) { return -1; }
void setInForeground(bool) {}
void giveWay(size_t) {}
bool workerShouldWait(int) { return false; }

}  // namespace hbp::sys
