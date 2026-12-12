#include "cardcheck.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace hbp {

namespace {

constexpr char Magic[8] = {'h', 'b', 'p', 'l', 'z', 'c', 'h', 'k'};
constexpr u64 Golden = 0x9E3779B97F4A7C15ULL;

/// splitmix64: quick, and every place's stream is its own.
u64 next(u64& state) {
    u64 z = (state += Golden);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

void put64(u8* at, u64 value) { memcpy(at, &value, 8); }

u64 get64(const u8* at) {
    u64 value;
    memcpy(&value, at, 8);
    return value;
}

/// Whose pattern a block holds, when it's one of this check's: its place, or -1.
i64 placeIn(const u8* data, size_t size, u64 seed) {
    if (size < 32 || memcmp(data, Magic, 8) != 0 || get64(data + 16) != seed)
        return -1;
    u64 place = get64(data + 8);
    return get64(data + 24) == (place ^ seed ^ Golden) ? (i64)place : -1;
}

}  // namespace

void cardCheckPattern(i64 place, u64 seed, u8* out, size_t size) {
    // The place itself first, so a block found somewhere else says where it belongs.
    memcpy(out, Magic, 8);
    put64(out + 8, (u64)place);
    put64(out + 16, seed);
    put64(out + 24, (u64)place ^ seed ^ Golden);
    u64 state = seed ^ ((u64)place * Golden);
    for (size_t i = 32; i + 8 <= size; i += 8)
        put64(out + i, next(state));
}

CardCheckPlan planCardCheck(i64 freeBytes, const CardCheckSizes& sizes, double writeRate, double readRate) {
    CardCheckPlan plan;
    i64 usable = freeBytes - sizes.keep;
    if (usable < sizes.file)
        return plan;
    i64 whole = usable / sizes.file;
    i64 rest = usable % sizes.file / sizes.block * sizes.block;
    plan.files = (int)(whole + (rest > 0 ? 1 : 0));
    plan.tested = whole * sizes.file + rest;
    plan.written = sizes.file + (plan.files - 1) * sizes.block;
    // Each file after the first: its block written, read back, the first block read again, and the file made.
    double first = (double)sizes.file / writeRate + (double)sizes.file / readRate;
    double each = (double)sizes.block / writeRate + 3.0 * (double)sizes.block / readRate + 0.05;
    plan.seconds = first + (plan.files - 1) * each;
    return plan;
}

CardCheckResult checkCard(CardCheckFiles& files, i64 freeBytes, i64 used, u64 seed, const std::function<bool()>& stopAsked, const CardCheckProgress& progress,
                          const std::function<double()>& now, const CardCheckSizes& sizes) {
    CardCheckResult result;
    CardCheckPlan plan = planCardCheck(freeBytes, sizes);
    if (plan.files == 0) {
        result.kind = CardCheckResult::Kind::TooFull;
        result.detail = format("%s free, and the check needs %s", formatSize(freeBytes).c_str(), formatSize(sizes.file + sizes.keep).c_str());
        return result;
    }
    // Where each file starts, in blocks from the start of the free space, and how big it is.
    std::vector<i64> startOf, sizeOf;
    {
        i64 at = 0, left = plan.tested;
        for (int f = 0; f < plan.files; f++) {
            i64 size = std::min(sizes.file, left);
            startOf.push_back(at / sizes.block);
            sizeOf.push_back(size);
            at += size;
            left -= size;
        }
    }
    const size_t block = (size_t)sizes.block;
    Bytes data(block), expected(block);
    auto report = [&](int phase, i64 done, i64 total) {
        if (progress)
            progress(phase, done, total);
    };
    auto stop = [&] { return stopAsked && stopAsked(); };

    bool wrapped = false;
    i64 wrapDistance = 0;
    // Reads one block back: whether it's as it was written. One holding another place's pattern is a card that wraps round, and how far
    // apart the two are is how much it really holds. One that can't be read is as bad as one that came back different.
    auto readBack = [&](int file, i64 offset, i64 place) {
        try {
            files.read(file, offset, data.data(), block);
        } catch (const ToolError& e) {
            if (refusedBySystem(e.what()) || saysFileSystemDamaged(e))
                throw;
            return false;
        }
        cardCheckPattern(place, seed, expected.data(), block);
        if (memcmp(data.data(), expected.data(), block) == 0)
            return true;
        i64 other = placeIn(data.data(), block, seed);
        if (other >= 0 && other != place) {
            i64 distance = other > place ? other - place : place - other;
            wrapDistance = wrapped ? std::min(wrapDistance, distance) : distance;
            wrapped = true;
        }
        return false;
    };
    auto stopped = [&] {
        result.kind = CardCheckResult::Kind::Stopped;
        result.detail = format("stopped after writing %s", formatSize(result.written).c_str());
        return result;
    };

    i64 firstBlocks = 0;  // of the first file, written
    int filesWritten = 0; // whose blocks were written
    bool ended = false;   // it stopped writing before the end, as the card stopped taking writes or showed it ends
    bool tookNoMore = false;
    i64 endedAt = 0;      // in blocks
    std::string why;
    i64 place = 0;
    try {
        // 1. The first file, whole: the speed, and a stretch read back in full.
        double started = now();
        files.create(0, sizeOf[0]);
        filesWritten = 1;
        for (i64 b = 0; b * sizes.block < sizeOf[0]; b++) {
            if (stop())
                return stopped();
            place = b;
            cardCheckPattern(b, seed, data.data(), block);
            files.write(0, b * sizes.block, data.data(), block);
            firstBlocks = b + 1;
            result.written += sizes.block;
            report(1, result.written, plan.written);
        }
        files.close(0);
        double took = now() - started;
        result.writeRate = took > 0 ? (double)sizeOf[0] / took : 0;

        // 2. The first block of every file after it, each read straight back: a card that loses what's past its end has lost it already.
        // The very first block is read again too: on a card that wraps round, what's written past its end lands on what's at its start,
        // and among these files that's where it shows first.
        for (int f = 1; f < plan.files; f++) {
            if (stop())
                return stopped();
            place = startOf[(size_t)f];
            files.create(f, sizeOf[(size_t)f]);
            filesWritten = f + 1;
            cardCheckPattern(place, seed, data.data(), block);
            files.write(f, 0, data.data(), block);
            files.close(f);
            result.written += sizes.block;
            report(1, result.written, plan.written);
            if (!readBack(f, 0, place)) {
                ended = true;
                endedAt = place;
                why = "what was just written didn't read back";
                break;
            }
            if (!readBack(0, 0, 0)) {
                ended = true;
                endedAt = place;
                why = "the first test file's start changed";
                break;
            }
        }
    } catch (const ToolError& e) {
        if (refusedBySystem(e.what())) {
            result.kind = CardCheckResult::Kind::Refused;
            result.detail = e.what();
            return result;
        }
        if (saysFileSystemDamaged(e)) {
            result.kind = CardCheckResult::Kind::Failing;
            result.at = place * sizes.block;
            result.detail = std::string("the system said the file system is damaged: ") + e.what();
            return result;
        }
        // The card took no more: what was written is read back to see why.
        ended = tookNoMore = true;
        endedAt = place;
        why = e.what();
    }

    // 3. Everything written, read back.
    std::vector<i64> bad;
    i64 checked = 0, readBytes = 0;
    try {
        double started = now();
        for (i64 b = 0; b < firstBlocks; b++) {
            if (stop())
                return stopped();
            if (!readBack(0, b * sizes.block, b))
                bad.push_back(b);
            checked++;
            readBytes += sizes.block;
            report(2, readBytes, result.written);
        }
        double took = now() - started;
        if (firstBlocks * sizes.block == sizeOf[0] && took > 0)
            result.readRate = (double)sizeOf[0] / took;
        for (int f = 1; f < filesWritten; f++) {
            if (stop())
                return stopped();
            // One the card wouldn't make or write to wasn't written.
            if (tookNoMore && startOf[(size_t)f] >= endedAt)
                break;
            if (!readBack(f, 0, startOf[(size_t)f]))
                bad.push_back(startOf[(size_t)f]);
            checked++;
            readBytes += sizes.block;
            report(2, readBytes, result.written);
        }
    } catch (const ToolError& e) {
        result.kind = refusedBySystem(e.what()) ? CardCheckResult::Kind::Refused : CardCheckResult::Kind::Failing;
        result.detail = e.what();
        return result;
    }

    i64 lastFile = std::max(filesWritten - 1, 0);
    result.tested = ended ? endedAt * sizes.block : startOf[(size_t)lastFile] * sizes.block + sizeOf[(size_t)lastFile];
    std::string said = format("wrote %s in %d files, read back %lld blocks of %s", formatSize(result.written).c_str(), filesWritten, (long long)checked,
                              formatSize(sizes.block).c_str());
    if (!why.empty())
        said += "; stopped writing " + formatSize(endedAt * sizes.block) + " into the free space: " + why;

    // Every block from one place on bad, with the ones before it fine: the card ends there, whatever it says.
    i64 badAfterFirst = 0;
    if (!bad.empty()) {
        for (i64 b = 0; b < firstBlocks; b++)
            badAfterFirst += b >= bad.front() ? 1 : 0;
        for (int f = 1; f < filesWritten; f++)
            badAfterFirst += startOf[(size_t)f] >= bad.front() && !(tookNoMore && startOf[(size_t)f] >= endedAt) ? 1 : 0;
    }
    bool endsThere = !bad.empty() && (i64)bad.size() == badAfterFirst && (bad.size() >= 2 || ended);
    if (wrapped) {
        result.kind = CardCheckResult::Kind::Fake;
        result.realBytes = wrapDistance * sizes.block;
        result.at = bad.empty() ? endedAt * sizes.block : bad.front() * sizes.block;
        said += format("; a block held the pattern of a place %s away: the card wraps round", formatSize(result.realBytes).c_str());
    } else if (endsThere) {
        result.kind = CardCheckResult::Kind::Fake;
        result.at = bad.front() * sizes.block;
        result.realBytes = used + result.at;
        said += format("; everything from %s into the free space on came back wrong", formatSize(result.at).c_str());
    } else if (!bad.empty()) {
        result.kind = CardCheckResult::Kind::Failing;
        result.at = bad.front() * sizes.block;
        result.badBytes = (i64)bad.size() * sizes.block;
        said += format("; %lld blocks came back wrong, the first %s into the free space", (long long)bad.size(), formatSize(result.at).c_str());
    } else if (tookNoMore) {
        result.kind = CardCheckResult::Kind::StoppedTakingWrites;
        result.at = endedAt * sizes.block;
    } else {
        result.kind = CardCheckResult::Kind::Good;
    }
    result.detail = said;
    return result;
}

}  // namespace hbp
