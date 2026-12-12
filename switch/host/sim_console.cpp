#include "sim_console.h"

#include <algorithm>
#include <map>
#include <set>

namespace hbp {

namespace {

constexpr i64 SimTotal = 64LL << 30;

Bytes readAll(const std::string& path) {
    sys::File file(path, sys::File::Mode::Read);
    Bytes data((size_t)file.size());
    if (!data.empty())
        file.read(0, data.data(), data.size());
    return data;
}

void writeAll(const std::string& path, const void* data, size_t size) {
    // All at once, as a commit to the real database is.
    std::string temp = path + ".new";
    {
        sys::File file(temp, sys::File::Mode::Create);
        file.write(0, data, size);
    }
    sys::removeFile(path);
    sys::renameFile(temp, path);
}

std::string keyName(const MetaKey& key) { return format("%016llx_%u_%d", (unsigned long long)key.id, key.version, key.type); }

/// Holds room the way the console's own (NxWriter) does: all of it for a known size, and for one that isn't known yet, steps of this as it
/// grows, as roomToHold allows.
constexpr i64 GrowBy = 1LL << 30;

class SimWriter : public ContentWriter {
public:
    SimWriter(SimConsole& console, Storage storage, std::string token, i64 size) : _console(console), _storage(storage), _token(std::move(token)), _size(size) {}

    /// A step of its own, as on a console, so the power can go between the journal knowing of it and its being made.
    void create() override {
        _console.tick();
        i64 total = _console.totalBytes(_storage);
        if (_size < 0 && total <= 0)
            throw ToolError(roomNotKnown(storageName(_storage), "no answer"));
        i64 held = _size >= 0 ? _size : roomToHold(0, 0, GrowBy, _console.freeForWriter(_storage), roomToKeepOn(total));
        if (held < 0)
            throw ToolError(noRoomToKeep(storageName(_storage), roomToKeepOn(total), total));
        if (_size >= 0 && held > _console.freeBytes(_storage))
            throw ToolError("Couldn't get room for a new copy (2005-0007)");
        _file.reset(new sys::File(_console.placeholderPath(_storage, _token), sys::File::Mode::Create));
        hold(held);
    }

    ~SimWriter() override {
        if (_file) {
            _file.reset();
            if (!_console.powerLost()) {
                sys::removeFile(_console.placeholderPath(_storage, _token));
                hold(0);
            }
        }
    }

    std::string token() const override { return _token; }

    void write(i64 offset, const void* data, size_t size) override {
        _console.tick();
        i64 end = offset + (i64)size;
        if (end > _room) {
            if (_size >= 0)
                throw ToolError("Internal error: more was written than the placeholder was made for");
            i64 total = _console.totalBytes(_storage);
            i64 wanted = roomToHold(_room, end, GrowBy, _console.freeForWriter(_storage), roomToKeepOn(total));
            if (wanted < 0)
                throw ToolError(noRoomToKeep(storageName(_storage), roomToKeepOn(total), total));
            hold(wanted);
        }
        _file->write(offset, data, size);
        _end = std::max(_end, end);
        _writes.emplace_back(offset, end);
    }

    void setSize(i64 size) override {
        _console.tick();
        _file->setSize(size);
        _size = size;
        hold(size);
    }

    void holdAs(const ContentId& temporary) override {
        _console.tick();
        _file.reset();
        sys::renameFile(_console.placeholderPath(_storage, _token), _console.contentPath(_storage, temporary));
        _held = temporary;
        _isHeld = true;
    }

    void finishAs(const ContentId& id) override {
        if (_isHeld) {
            // Back to being a placeholder, and then on to its real name, as two steps that the power can go between.
            _console.tick();
            sys::renameFile(_console.contentPath(_storage, _held), _console.placeholderPath(_storage, _token));
        } else if (_size >= 0 && _end != _size) {
            throw ToolError("Internal error: less was written than the placeholder was made for");
        }
        _console.tick();
        _file.reset();
        sys::renameFile(_console.placeholderPath(_storage, _token), _console.contentPath(_storage, id));
        // How it was written, now that where it ends is known.
        constexpr i64 Block = 0x4000;
        for (auto& write : _writes) {
            _console.contentWrites++;
            if (write.first % Block != 0 || (write.second % Block != 0 && write.second != _end))
                _console.blockSplittingWrites++;
        }
    }

private:
    /// What the placeholder takes on the storage from now on.
    void hold(i64 bytes) {
        _console.take(_storage, bytes - _room);
        _room = bytes;
    }

    SimConsole& _console;
    Storage _storage;
    std::string _token;
    i64 _size;
    i64 _room = 0;
    std::unique_ptr<sys::File> _file;
    i64 _end = 0;
    std::vector<std::pair<i64, i64>> _writes;
    ContentId _held;
    bool _isHeld = false;
};

class SimContent : public DataSource {
public:
    SimContent(SimConsole& console, const std::string& path, i64 size) : _console(console), _path(path), _size(size) {}
    i64 length() const override { return _size; }
    void read(i64 offset, void* buffer, size_t count) override {
        _console.tick();
        // The real thing holds nothing open between reads, so what's being read can be deleted.
        sys::File file(_path, sys::File::Mode::Read);
        file.read(offset, buffer, count);
        if (_console.cardCorrupts() && count > 0)
            ((u8*)buffer)[count / 2] ^= 0x40;
    }

private:
    SimConsole& _console;
    std::string _path;
    i64 _size;
};

}  // namespace

SimConsole::SimConsole(std::string folder, const Keyset& keyset) : _folder(std::move(folder)), _keyset(keyset) {
    // A game card's games are installed there by the tests, as the system has them while a card is in.
    for (Storage storage : {Storage::Sd, Storage::Nand, Storage::GameCard}) {
        sys::makeDirectories(storageFolder(storage) + "/contents");
        sys::makeDirectories(storageFolder(storage) + "/placeholders");
        sys::makeDirectories(storageFolder(storage) + "/metas");
    }
    sys::makeDirectories(_folder + "/records");
    sys::makeDirectories(_folder + "/tickets");
    sys::makeDirectories(_folder + "/hashes");

    // Placeholders from before a power cut stay where they are, but new ones mustn't collide with them.
    for (Storage storage : {Storage::Sd, Storage::Nand}) {
        for (auto& entry : sys::list(storageFolder(storage) + "/placeholders"))
            _nextPlaceholder = std::max(_nextPlaceholder, atoi(entry.name.c_str()) + 1);
    }
}

void SimConsole::tick() {
    _calls++;
    if (_powerCutAt > 0 && _calls >= _powerCutAt) {
        _powerLost = true;
        throw PowerCut();
    }
}

std::string SimConsole::storageFolder(Storage storage) const { return _folder + (storage == Storage::Sd ? "/sd" : storage == Storage::GameCard ? "/gamecard" : "/nand"); }
std::string SimConsole::contentPath(Storage storage, const ContentId& id) const { return storageFolder(storage) + "/contents/" + id.hex() + ".nca"; }
std::string SimConsole::placeholderPath(Storage storage, const std::string& token) const { return storageFolder(storage) + "/placeholders/" + token; }
std::string SimConsole::metaPath(Storage storage, const MetaKey& key) const { return storageFolder(storage) + "/metas/" + keyName(key); }
std::string SimConsole::recordsPath(u64 applicationId) const { return _folder + format("/records/%016llx.txt", (unsigned long long)applicationId); }

void SimConsole::install(const std::vector<std::string>& nspPaths, Storage storage) {
    std::map<u64, std::vector<std::pair<MetaKey, Storage>>> byApplication;
    for (auto& path : nspPaths) {
        auto archive = std::make_shared<FileArchive>(path);
        for (auto& entry : archive->entries()) {
            if (endsWithNoCase(entry.name, ".tik")) {
                Bytes ticket((size_t)entry.size);
                archive->open(entry)->read(0, ticket.data(), ticket.size());
                std::string name = _folder + "/tickets/" + entry.name;
                writeAll(name, ticket.data(), ticket.size());
                continue;
            }
            if (!endsWithNoCase(entry.name, ".nca"))
                continue;
            ContentId id;
            if (!ContentId::parse(entry.name.substr(0, 32), id))
                throw ToolError("Unexpected NCA name in " + path + ": " + entry.name);
            SourcePtr source = archive->open(entry);
            sys::File out(contentPath(storage, id), sys::File::Mode::Create);
            Bytes buffer(1 << 20);
            Sha256 hash;
            for (i64 done = 0; done < entry.size;) {
                size_t n = (size_t)std::min<i64>((i64)buffer.size(), entry.size - done);
                source->read(done, buffer.data(), n);
                out.write(done, buffer.data(), n);
                hash.update(buffer.data(), n);
                done += (i64)n;
            }
            // Not every game file's NCAs are named after their hash, and that needn't mean anything's wrong with them.
            u8 result[32];
            hash.finish(result);
            if (memcmp(result, id.bytes, 16) != 0)
                writeAll(_folder + "/hashes/" + id.hex(), result, 16);
        }

        TitleSet set(_keyset);
        set.add(archive);
        TicketStore tickets(_keyset);
        for (auto& entry : archive->entries()) {
            if (!endsWithNoCase(entry.name, ".cnmt.nca"))
                continue;
            NcaFile nca(archive->open(entry), entry.name, _keyset, tickets);
            const NcaFsSection* section = nullptr;
            for (int i = 0; i < NcaFile::SectionCount && !section; i++) {
                if (nca.section(i) && nca.section(i)->fsType() == NcaFsSection::FsPartition)
                    section = nca.section(i);
            }
            auto pfs = nca.openPfs0(*section, nullptr);
            for (auto& file : pfs->files()) {
                if (!endsWithNoCase(file.name, ".cnmt"))
                    continue;
                ContentMeta meta = ContentMeta::parse(pfs->readAll(file), entry.name);
                NcaInfo info;
                ContentId metaId;
                ContentId::parse(entry.name.substr(0, 32), metaId);
                memcpy(info.hash, metaId.bytes, 16);
                info.size = entry.size;
                MetaKey key{meta.titleId, meta.version, meta.type, 0};
                Bytes blob = installMetaFrom(meta, info);
                writeAll(metaPath(storage, key), blob.data(), blob.size());

                u64 application = meta.type == Cnmt::MetaApplication ? meta.titleId : meta.linkedId();
                if (meta.type == Cnmt::MetaAddOnContent)
                    application = meta.linkedId();
                byApplication[application].emplace_back(key, storage);
            }
        }
    }
    for (auto& item : byApplication) {
        auto existing = records(item.first);
        for (auto& record : item.second) {
            if (std::find_if(existing.begin(), existing.end(), [&](auto& e) { return e.first == record.first; }) == existing.end())
                existing.push_back(record);
        }
        setRecords(item.first, existing);
    }
}

std::vector<u64> SimConsole::cardApplications() {
    tick();
    std::vector<u64> list;
    for (u64 application : listApplications()) {
        auto found = records(application);
        if (std::any_of(found.begin(), found.end(), [](const std::pair<MetaKey, Storage>& record) { return record.second == Storage::GameCard && record.first.type == Cnmt::MetaApplication; }))
            list.push_back(application);
    }
    return list;
}

std::vector<u64> SimConsole::listApplications() {
    tick();
    std::vector<u64> list;
    for (auto& entry : sys::list(_folder + "/records"))
        list.push_back(strtoull(entry.name.c_str(), nullptr, 16));
    std::sort(list.begin(), list.end());
    return list;
}

std::vector<InstalledPart> SimConsole::installedParts() {
    tick();
    if (partsRefused)
        throw ToolError("Couldn't read what's installed on the SD card (2005-0002)");
    std::vector<InstalledPart> parts;
    for (Storage storage : {Storage::Nand, Storage::Sd}) {
        for (auto& entry : sys::list(storageFolder(storage) + "/metas")) {
            unsigned long long id;
            unsigned version;
            int type;
            if (sscanf(entry.name.c_str(), "%llx_%u_%d", &id, &version, &type) != 3)
                continue;
            InstalledPart part;
            part.key.id = id;
            part.key.version = version;
            part.key.type = (u8)type;
            part.storage = storage;
            // As the console's content list has it: a game is its own, and an update or DLC names its game first thing after the header.
            Bytes blob = readAll(metaPath(storage, part.key));
            part.applicationId = type == Cnmt::MetaApplication ? id : blob.size() >= 16 ? rd64(blob.data() + 8) : 0;
            parts.push_back(part);
        }
    }
    return parts;
}

InstalledGame SimConsole::describe(u64 applicationId) {
    tick();
    InstalledGame game;
    game.applicationId = applicationId;
    if (applicationId == runsThrough)
        game.blocked = "hacBrewPackLZ is open through this game: open it from another one";
    for (auto& record : records(applicationId)) {
        InstalledMeta meta;
        meta.key = record.first;
        meta.storage = record.second;
        // As the console has it: where its list says first, then the SD card, then its own storage. A game card's part with the card out is
        // listed without its contents, a part not there at all is noted as such, and one it won't say anything about is neither.
        if (std::any_of(_unanswered.begin(), _unanswered.end(), [&](const MetaKey& key) { return key == record.first; }))
            continue;
        std::vector<Storage> places{record.second};
        if (record.second != Storage::GameCard)
            places.insert(places.end(), {Storage::Sd, Storage::Nand});
        auto there = std::find_if(places.begin(), places.end(), [&](Storage storage) { return sys::exists(metaPath(storage, record.first)); });
        if (there == places.end()) {
            if (record.second == Storage::GameCard)
                game.metas.push_back(meta);
            else
                game.emptyRecords.push_back(record);
            continue;
        }
        meta.storage = *there;
        Bytes blob = readAll(metaPath(meta.storage, record.first));
        int extended = rd16(blob.data());
        int count = rd16(blob.data() + 2);
        if (meta.key.type == Cnmt::MetaApplication)
            meta.attributes = blob[6];
        for (int i = 0; i < count; i++) {
            const u8* info = blob.data() + 8 + extended + i * 0x18;
            InstalledContent content;
            memcpy(content.id.bytes, info, 16);
            content.size = (i64)rd32(info + 0x10) | (i64)info[0x14] << 32;
            content.type = info[0x16];
            content.idOffset = info[0x17];
            meta.contents.push_back(content);
        }
        game.metas.push_back(meta);
    }
    return game;
}

void SimConsole::readControl(InstalledGame& game) {
    tick();
    if (int slow = slowControlMs.load())
        sys::sleepMs(slow);
    auto appearance = _appearance.find(game.applicationId);
    game.name = appearance != _appearance.end() ? appearance->second.first : format("Game %016llx", (unsigned long long)game.applicationId);
    if (appearance != _appearance.end())
        game.icon = appearance->second.second;
    controlReads++;
}

SourcePtr SimConsole::openContent(Storage storage, const ContentId& id, i64 size) {
    tick();
    std::string path = contentPath(storage, id);
    if (!sys::exists(path))
        throw ToolError("Content " + id.hex() + " isn't there");
    return std::make_shared<SimContent>(*this, path, size);
}

void SimConsole::addTitleKeys(TicketStore& store, const Keyset&) {
    tick();
    for (auto& entry : sys::list(_folder + "/tickets")) {
        Bytes ticket = readAll(_folder + "/tickets/" + entry.name);
        store.addTicket(ticket.data(), ticket.size());
    }
}

i64 SimConsole::freeBytes(Storage storage) {
    tick();
    int i = storage == Storage::Sd ? 1 : 0;
    return (_free[i] >= 0 ? _free[i] : SimTotal) - _used[i];
}

void SimConsole::setFree(Storage storage, i64 bytes) {
    int i = storage == Storage::Sd ? 1 : 0;
    _free[i] = bytes;
    _used[i] = 0;
    _lowest[i] = bytes >= 0 ? bytes : SimTotal;
}

void SimConsole::take(Storage storage, i64 bytes) {
    int i = storage == Storage::Sd ? 1 : 0;
    // Copies can be written on more than one thread, and the lowest figure has to see every one of them.
    std::lock_guard<std::mutex> hold(_takeLock);
    _used[i] += bytes;
    _lowest[i] = std::min(_lowest[i], (_free[i] >= 0 ? _free[i] : SimTotal) - _used[i]);
}

i64 SimConsole::freeForWriter(Storage storage) {
    if (_refuseFreeFrom > 0 && ++_freeAsked >= _refuseFreeFrom)
        throw ToolError(roomNotKnown(storageName(storage), "2002-3005"));
    return freeBytes(storage);
}

i64 SimConsole::totalBytes(Storage storage) { return _total[storage == Storage::Sd ? 1 : 0]; }

std::unique_ptr<ContentWriter> SimConsole::createContent(Storage storage, i64 size) {
    tick();
    return std::make_unique<SimWriter>(*this, storage, format("%d", _nextPlaceholder++), size);
}

void SimConsole::deletePlaceholder(Storage storage, const std::string& token) {
    tick();
    std::string path = placeholderPath(storage, token);
    i64 size = sys::exists(path) ? sys::File(path, sys::File::Mode::Read).size() : 0;
    if (sys::removeFile(path))
        take(storage, -size);
}

bool SimConsole::hasContent(Storage storage, const ContentId& id) {
    tick();
    return sys::exists(contentPath(storage, id));
}

void SimConsole::deleteContent(Storage storage, const ContentId& id) {
    tick();
    std::string path = contentPath(storage, id);
    i64 size = sys::exists(path) ? sys::File(path, sys::File::Mode::Read).size() : 0;
    if (sys::removeFile(path))
        take(storage, -size);
}

void SimConsole::setMeta(Storage storage, const MetaKey& key, const Bytes& installMeta) {
    tick();
    writeAll(metaPath(storage, key), installMeta.data(), installMeta.size());
}

Bytes SimConsole::getMeta(Storage storage, const MetaKey& key) {
    tick();
    std::string path = metaPath(storage, key);
    if (!sys::exists(path))
        throw ToolError("(2005-0008) That record isn't there");
    return readAll(path);
}

bool SimConsole::hasMeta(Storage storage, const MetaKey& key) {
    tick();
    return sys::exists(metaPath(storage, key));
}

void SimConsole::removeMeta(Storage storage, const MetaKey& key) {
    tick();
    sys::removeFile(metaPath(storage, key));
}

void SimConsole::setRecords(u64 applicationId, const std::vector<std::pair<MetaKey, Storage>>& list) {
    tick();
    if (_refuseRecordsFrom > 0 && ++_recordsAsked >= _refuseRecordsFrom && (!_refuseRecordsOnce || _recordsAsked == _refuseRecordsFrom)) {
        // As on a console: what it listed is taken away first (DeleteRecords), and then the new list is turned down.
        sys::removeFile(recordsPath(applicationId));
        throw ToolError("Couldn't tell the home menu about the new copy (2002-3005)");
    }
    std::string text;
    for (auto& record : list)
        text += format("%016llx %u %d %d\n", (unsigned long long)record.first.id, record.first.version, record.first.type, (int)record.second);
    if (list.empty())
        sys::removeFile(recordsPath(applicationId));
    else
        writeAll(recordsPath(applicationId), text.data(), text.size());
}

std::vector<std::pair<MetaKey, Storage>> SimConsole::records(u64 applicationId) {
    std::vector<std::pair<MetaKey, Storage>> list;
    std::string path = recordsPath(applicationId);
    if (!sys::exists(path))
        return list;
    Bytes data = readAll(path);
    std::string text(data.begin(), data.end());
    size_t position = 0;
    while (position < text.size()) {
        size_t end = text.find('\n', position);
        unsigned long long id;
        unsigned version;
        int type, storage;
        if (sscanf(text.substr(position, end - position).c_str(), "%llx %u %d %d", &id, &version, &type, &storage) == 4) {
            MetaKey key;
            key.id = id;
            key.version = version;
            key.type = (u8)type;
            list.emplace_back(key, (Storage)storage);
        }
        position = end + 1;
    }
    return list;
}

std::unique_ptr<FirmwareView> SimConsole::mountGameData(Storage storage, const ContentId& id, u64) {
    tick();
    if (_firmwareRefuses)
        throw ToolError("(2002-4502) NCA signature check failed");
    std::string path = contentPath(storage, id);
    i64 size;
    {
        sys::File file(path, sys::File::Mode::Read);
        size = file.size();
    }
    SourcePtr raw = std::make_shared<SimContent>(*this, path, size);
    // As the real thing does: only a Data NCA can be mounted this way.
    TicketStore tickets(_keyset);
    NcaFile nca(raw, id.hex(), _keyset, tickets);
    if (nca.contentType() != NcaContentType::Data && nca.contentType() != NcaContentType::PublicData)
        throw ToolError("(2002-4400) That's not a Data NCA");
    return readGameDataOf(raw, id.hex(), _keyset);
}

std::unique_ptr<FirmwareView> SimConsole::mountLogo(Storage storage, const ContentId& id, u64) {
    tick();
    if (_firmwareRefuses)
        throw ToolError("(2002-4502) NCA signature check failed");
    std::string path = contentPath(storage, id);
    i64 size;
    {
        sys::File file(path, sys::File::Mode::Read);
        size = file.size();
    }
    return readLogoOf(std::make_shared<SimContent>(*this, path, size), id.hex(), _keyset);
}

std::string SimConsole::checkConsistent(const Keyset&) {
    int saved = _powerCutAt;
    _powerCutAt = 0;
    std::string problem;
    for (u64 application : listApplications()) {
        InstalledGame game = describe(application);
        if (game.metas.empty())
            problem = format("%016llx has no content left", (unsigned long long)application);
        bool hasBase = false;
        for (auto& meta : game.metas) {
            hasBase = hasBase || meta.key.type == Cnmt::MetaApplication;
            for (auto& content : meta.contents) {
                std::string path = contentPath(meta.storage, content.id);
                if (!sys::exists(path)) {
                    problem = format("%016llx v%u is missing %s", (unsigned long long)meta.key.id, meta.key.version, content.id.hex().c_str());
                    continue;
                }
                // Each file's name is the start of its hash, and the whole of it has to be there and right.
                Bytes data = readAll(path);
                u8 hash[32];
                sha256(data.data(), data.size(), hash);
                Bytes expected(content.id.bytes, content.id.bytes + 16);
                std::string otherHash = _folder + "/hashes/" + content.id.hex();
                if (sys::exists(otherHash))
                    expected = readAll(otherHash);
                if ((i64)data.size() != content.size || memcmp(hash, expected.data(), 16) != 0)
                    problem = format("%016llx v%u has a damaged %s", (unsigned long long)meta.key.id, meta.key.version, content.id.hex().c_str());
            }
        }
        if (!hasBase)
            problem = format("%016llx has no base game", (unsigned long long)application);
        // The console's list of a game that's there names nothing that isn't, which would leave it looking archived, and nothing twice.
        for (auto& empty : game.emptyRecords)
            problem = format("%016llx lists %016llx v%u with nothing installed behind it", (unsigned long long)application, (unsigned long long)empty.first.id, empty.first.version);
        auto list = records(application);
        for (size_t i = 0; i < list.size(); i++) {
            for (size_t j = i + 1; j < list.size(); j++) {
                if (list[i].first == list[j].first && list[i].second == list[j].second)
                    problem = format("%016llx lists %016llx v%u twice", (unsigned long long)application, (unsigned long long)list[i].first.id, list[i].first.version);
            }
        }
    }
    _powerCutAt = saved;
    return problem;
}

void SimConsole::archive(u64 applicationId) {
    for (auto& meta : describe(applicationId).metas) {
        if (meta.storage == Storage::GameCard)
            continue;
        for (auto& content : meta.contents)
            sys::removeFile(contentPath(meta.storage, content.id));
        sys::removeFile(metaPath(meta.storage, meta.key));
    }
}

std::vector<std::string> SimConsole::strayFiles() {
    std::set<std::string> used;
    int saved = _powerCutAt;
    _powerCutAt = 0;
    for (u64 application : listApplications()) {
        for (auto& meta : describe(application).metas) {
            for (auto& content : meta.contents)
                used.insert(content.id.hex());
        }
    }
    _powerCutAt = saved;

    std::vector<std::string> stray;
    for (Storage storage : {Storage::Sd, Storage::Nand}) {
        for (auto& entry : sys::list(storageFolder(storage) + "/contents")) {
            if (!used.count(entry.name.substr(0, 32)))
                stray.push_back("content " + entry.name);
        }
        for (auto& entry : sys::list(storageFolder(storage) + "/placeholders"))
            stray.push_back("placeholder " + entry.name);
    }
    return stray;
}

}  // namespace hbp
