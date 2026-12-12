// A pretend console, kept in a folder, that behaves as the real services do where it matters: contents are files named after their
// IDs, metas and records are small files that change all at once, and placeholders stay behind if the power goes. It can also be told
// to lose power at its Nth call, which is how the replacement of a game gets tested at every step.
#pragma once

#include <atomic>
#include <mutex>

#include <map>

#include "../core/console.h"

namespace hbp {

/// Thrown where the power goes. Nothing that runs after this counts, as the real thing wouldn't get that far.
struct PowerCut {};

class SimConsole : public ConsoleApi {
public:
    SimConsole(std::string folder, const Keyset& keyset);

    /// Starts from a list of NSPs, as if they'd been installed.
    void install(const std::vector<std::string>& nspPaths, Storage storage);
    std::vector<u64> cardApplications() override;

    /// The Nth call from now on loses power. Zero means it never does.
    void losePowerAt(int call) {
        _powerCutAt = call;
        _calls = 0;
        _powerLost = false;
    }
    /// The power has gone, so nothing tidies up after itself.
    bool powerLost() const { return _powerLost; }
    int calls() const { return _calls; }
    /// The firmware refuses to mount anything, as without sigpatches.
    void setFirmwareRefuses(bool refuses) { _firmwareRefuses = refuses; }
    /// Reads of written contents come back with a wrong byte.
    void setCardCorrupts(bool corrupts) { _cardCorrupts = corrupts; }
    /// What's free from now on, which goes down as copies are written and up as contents are deleted. -1 for plenty.
    void setFree(Storage storage, i64 bytes);
    /// How big the storage says it is, which sets what stays free on it (roomToKeepOn). 0 for a console that won't say.
    void setTotal(Storage storage, i64 bytes) { _total[storage == Storage::Sd ? 1 : 0] = bytes; }
    /// The least that was free since setFree.
    i64 lowestFree(Storage storage) const { return _lowest[storage == Storage::Sd ? 1 : 0]; }
    /// What a copy being written takes on the storage, or gives back.
    void take(Storage storage, i64 bytes);
    /// What's free, as a copy being written asks for it: refused from the Nth time on, once refuseFreeFrom is given.
    i64 freeForWriter(Storage storage);
    int freeAsked() const { return _freeAsked; }
    void refuseFreeFrom(int asked) {
        _freeAsked = 0;
        _refuseFreeFrom = asked;
    }
    /// Whether this part is there goes unanswered, as when the console turns the question down.
    void refuseToSay(const MetaKey& key) { _unanswered.push_back(key); }
    /// What the system's Archive Software leaves: the game's list, and nothing it lists.
    void archive(u64 applicationId);
    /// What the home menu would show for a game.
    void setAppearance(u64 applicationId, std::string name, Bytes icon) { _appearance[applicationId] = {std::move(name), std::move(icon)}; }

    /// Every game on the home menu has all it needs. Returns what's wrong, if anything.
    std::string checkConsistent(const Keyset& keyset);
    /// Contents and placeholders nothing refers to.
    std::vector<std::string> strayFiles();

    std::vector<u64> listApplications() override;
    std::vector<InstalledPart> installedParts() override;
    /// What's installed can't be read, as with an SD card whose content list the system turns down.
    bool partsRefused = false;
    /// The home menu's list turns down being changed from the Nth time on, as a damaged one does. Zero means it never does.
    void refuseRecordsFrom(int asked) {
        _recordsAsked = 0;
        _refuseRecordsFrom = asked;
        _refuseRecordsOnce = false;
    }
    /// The same, for that one time only.
    void refuseRecordsOnce(int asked) {
        refuseRecordsFrom(asked);
        _refuseRecordsOnce = true;
    }
    InstalledGame describe(u64 applicationId) override;
    void readControl(InstalledGame& game) override;
    SourcePtr openContent(Storage storage, const ContentId& id, i64 size) override;
    void addTitleKeys(TicketStore& store, const Keyset& keyset) override;
    i64 freeBytes(Storage storage) override;
    i64 totalBytes(Storage storage) override;
    std::unique_ptr<ContentWriter> createContent(Storage storage, i64 size) override;
    void deletePlaceholder(Storage storage, const std::string& token) override;
    bool hasContent(Storage storage, const ContentId& id) override;
    void deleteContent(Storage storage, const ContentId& id) override;
    void setLaunchVersion(u64 applicationId, u32 version) override { launchVersions[applicationId] = version; }
    std::map<u64, u32> launchVersions;
    std::vector<VersionFigures> versionFigures(const std::vector<u64>& applicationIds) override {
        std::vector<VersionFigures> figures;
        for (u64 id : applicationIds) {
            VersionFigures game;
            game.application = id;
            game.launchRequired = launchVersions.count(id) ? launchVersions[id] : 0;
            if (versionList.count(id)) {
                game.listed = true;
                game.newest = versionList[id].first;
                game.required = versionList[id].second;
            }
            figures.push_back(game);
        }
        return figures;
    }
    /// What the console's version list says of a game, set by a test: the newest version, then the required one.
    std::map<u64, std::pair<u32, u32>> versionList;
    /// The game the app has been opened through, as the homebrew menu is by holding R on one.
    u64 runsThrough = 0;
    void setMeta(Storage storage, const MetaKey& key, const Bytes& installMeta) override;
    Bytes getMeta(Storage storage, const MetaKey& key) override;
    bool hasMeta(Storage storage, const MetaKey& key) override;
    void removeMeta(Storage storage, const MetaKey& key) override;
    void setRecords(u64 applicationId, const std::vector<std::pair<MetaKey, Storage>>& records) override;
    std::vector<std::pair<MetaKey, Storage>> records(u64 applicationId) override;
    std::unique_ptr<FirmwareView> mountGameData(Storage storage, const ContentId& id, u64 programId) override;
    std::unique_ptr<FirmwareView> mountLogo(Storage storage, const ContentId& id, u64 programId) override;

    /// Called by what it hands out, too.
    void tick();

    /// How often names and icons have been read, which is what takes the time on the real thing.
    std::atomic<int> controlReads{0};
    /// Set by a test, what reading a game's name and icon takes, in milliseconds, so something can be done while it's read.
    std::atomic<int> slowControlMs{0};
    /// Writes of new contents, and how many of them started or ended inside one of the 16 KB blocks the console encrypts an installed game
    /// in on the SD card, other than where the content ends. Each of those has that block written twice on the real thing.
    std::atomic<int> contentWrites{0};
    std::atomic<int> blockSplittingWrites{0};

    std::string contentPath(Storage storage, const ContentId& id) const;
    std::string placeholderPath(Storage storage, const std::string& token) const;
    bool cardCorrupts() const { return _cardCorrupts; }

private:
    std::string storageFolder(Storage storage) const;
    std::string metaPath(Storage storage, const MetaKey& key) const;
    std::string recordsPath(u64 applicationId) const;

    std::string _folder;
    const Keyset& _keyset;
    std::atomic<int> _calls{0};
    int _powerCutAt = 0;
    bool _powerLost = false;
    bool _firmwareRefuses = false;
    bool _cardCorrupts = false;
    i64 _free[2] = {-1, -1};
    i64 _total[2] = {64LL << 30, 64LL << 30};
    std::atomic<i64> _used[2]{};
    std::mutex _takeLock;
    i64 _lowest[2] = {INT64_MAX, INT64_MAX};
    int _freeAsked = 0;
    int _refuseFreeFrom = 0;
    int _recordsAsked = 0;
    int _refuseRecordsFrom = 0;
    bool _refuseRecordsOnce = false;
    int _nextPlaceholder = 1;
    std::vector<Bytes> _tickets;
    std::vector<MetaKey> _unanswered;
    std::map<u64, std::pair<std::string, Bytes>> _appearance;
};

}  // namespace hbp
