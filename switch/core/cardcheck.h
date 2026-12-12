// Check the SD card: test files fill the free space, each megabyte with a pattern of its own place, and are read back. It finds fake
// cards, which say they hold more than they do, parts that fail, and the card's real speed. The quick check writes the first file whole,
// for the speed, and only the first megabyte of each file after it, which reaches the whole card for little written: about 1 GB, and 1 MB
// for every GB free. Plain C++ over CardCheckFiles, so the tests can give it pretend cards.
#pragma once

#include "common.h"

#include <functional>

namespace hbp {

/// How big each piece is. The tests make them smaller.
struct CardCheckSizes {
    /// What one pattern covers, and what's written at the start of each file after the first.
    i64 block = 1LL << 20;
    /// Each test file. FAT32 holds up to 4 GB in one.
    i64 file = 1LL << 30;
    /// Left free while it runs, for what the console writes by itself meanwhile, and in case the power goes and the files stay until the
    /// next opening. It doesn't grow with the card, as those writes don't.
    i64 keep = 256LL << 20;
};

/// The test files, on the card or pretend. Each throws ToolError when the card won't do it.
class CardCheckFiles {
public:
    virtual ~CardCheckFiles() = default;
    /// A file of that size, set aside and not written.
    virtual void create(int file, i64 size) = 0;
    virtual void write(int file, i64 at, const u8* data, size_t size) = 0;
    /// Done writing it.
    virtual void close(int file) = 0;
    virtual void read(int file, i64 at, u8* data, size_t size) = 0;
};

struct CardCheckPlan {
    int files = 0;
    /// The free space it reaches.
    i64 tested = 0;
    /// What it writes.
    i64 written = 0;
    /// About how long it takes, at the speeds given.
    double seconds = 0;
};

/// What it would do with this much free, at these speeds in bytes a second. No files when there isn't room for the first and what's kept.
CardCheckPlan planCardCheck(i64 freeBytes, const CardCheckSizes& sizes = {}, double writeRate = 25e6, double readRate = 70e6);

struct CardCheckResult {
    enum class Kind { Good, Fake, Failing, StoppedTakingWrites, Refused, TooFull, Stopped };
    Kind kind = Kind::Good;
    /// The free space it reached, and what it wrote.
    i64 tested = 0;
    i64 written = 0;
    /// Fake: about how much the card really holds.
    i64 realBytes = 0;
    /// Failing: what came back different or couldn't be read.
    i64 badBytes = 0;
    /// How far into the free space it first showed: Fake, Failing, StoppedTakingWrites.
    i64 at = 0;
    /// Bytes a second, from the first file. 0 when it didn't get that far.
    double writeRate = 0, readRate = 0;
    /// What happened, in full, for the log.
    std::string detail;
};

/// 1 writing, 2 reading back; what's done of how much, in bytes.
using CardCheckProgress = std::function<void(int phase, i64 done, i64 total)>;

/// Runs a quick check. `used` is what's on the card already, to say how much a fake one really holds. stopAsked is asked between
/// megabytes, and now gives seconds. The files are left: whoever made the folder deletes it, whatever happens.
CardCheckResult checkCard(CardCheckFiles& files, i64 freeBytes, i64 used, u64 seed, const std::function<bool()>& stopAsked, const CardCheckProgress& progress,
                          const std::function<double()>& now, const CardCheckSizes& sizes = {});

/// The pattern of one place, in blocks from the start of the free space: what's written there and expected back. No two places, and no two
/// checks, look alike. The size is a multiple of 8, and at least 32.
void cardCheckPattern(i64 place, u64 seed, u8* out, size_t size);

}  // namespace hbp
