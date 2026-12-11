// Unit tests for the TwLog sink (proposal 24 §8.4).
//
// The three properties that matter, because the rest of the system is built on
// them: the ring's wraparound accounting is exact, concurrent producers never
// lose or duplicate a seq, and a non-blocking (realtime) producer never waits.

#include "tw/core/twlog.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

using tw::LogLevel;
using tw::LogRecord;
using tw::TwLog;

// ============================================================================
// Test Framework
// ============================================================================

class TestRunner {
public:
    int passCount = 0;
    int failCount = 0;

    void assertTrue(const std::string& testName, bool condition) {
        if (condition) {
            passCount++;
            std::cout << "PASS " << testName << std::endl;
        } else {
            failCount++;
            std::cout << "FAIL " << testName << std::endl;
        }
    }

    void assertEqualU(const std::string& testName, uint64_t actual, uint64_t expected) {
        if (actual == expected) {
            passCount++;
            std::cout << "PASS " << testName << std::endl;
        } else {
            failCount++;
            std::cout << "FAIL " << testName << " (got " << actual
                      << ", expected " << expected << ")" << std::endl;
        }
    }

    void printSummary() {
        std::cout << "\n" << passCount << " passed, " << failCount << " failed"
                  << std::endl;
    }
};

// ============================================================================
// The file sink under a non-ASCII directory (QBX-399)
// ============================================================================
//
// The app hands setFileSink() the config directory as UTF-8 (QString::
// toStdString()). The sink opened smaragd.log with a bare fopen and rotated it
// with a bare rename/remove, all of which read a narrow path in the ANSI code
// page on Windows: under a profile like C:\Users\Jörg the log was never
// written. This writes through the sink into "qbx399_ä_日本" (日本 is outside
// every ANSI code page) and checks, through std::filesystem -- the wide API on
// Windows, so it names what the user would see -- that
//   - smaragd.log is there under exactly that name, holding the last record;
//   - rotation with keep=1 RENAMED it to smaragd.log.1 (a missed rename leaves
//     the reopen appending to a file past its cap: no .1, and an oversize log);
//   - rotation with keep=0 REMOVED it (a missed remove has the same symptom
//     without the .1) -- the only way to see the remove on Linux, where a
//     rename onto an existing name replaces it and so hides a missed remove;
//   - nothing else was created in the directory.
// On Linux and macOS a narrow path is UTF-8 already, so this passes with the
// bare calls too; the failure it pins is a Windows one.
//
// Run FIRST: setFileSink() starts from the oldest resident record, and the
// later tests fill the ring with hundreds of thousands. It leaves the sink shut
// down, so testShutdownIsSafe still takes the no-writer path.

namespace fs = std::filesystem;

static std::string slurp(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);   // fs::path: the wide open on Windows
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static int countEntries(const fs::path& dir)
{
    std::error_code ec;
    int n = 0;
    for (const auto& e : fs::directory_iterator(dir, ec)) { (void)e; ++n; }
    return n;
}

static void testFileSinkNonAsciiDir(TestRunner& runner)
{
    std::cout << "\n-- file sink under a non-ASCII directory (QBX-399) --" << std::endl;

    TwLog& log = TwLog::instance();
    const size_t kCap = 4096;   // ~45 records of the size below per file
    // UTF-8 spelled as bytes, so the source encoding the compiler assumes
    // cannot change what is tested: "qbx399_ä_日本".
    const fs::path root = fs::current_path()
        / fs::u8path("qbx399_\xC3\xA4_\xE6\x97\xA5\xE6\x9C\xAC");
    std::error_code ec;
    fs::remove_all(root, ec);

    for (const int keep : {1, 0}) {
        const std::string tag = "keep=" + std::to_string(keep) + ": ";
        const fs::path dir = root / ("k" + std::to_string(keep));
        fs::create_directories(dir, ec);
        runner.assertTrue(tag + "created the non-ASCII directory",
                          !ec && fs::is_directory(dir));

        log.setFileSink(dir.u8string(), kCap, keep);
        // ~16 caps' worth, so the sink rotates many times, and keep=1's second
        // rotation removes a .1 that is really there.
        for (int i = 0; i < 700; ++i)
            TW_LOGI("qbx399", "filler record %04d, padding it out to about ninety bytes", i);
        TW_LOGI("qbx399", "qbx399-last-record keep=%d", keep);
        log.shutdown();   // drains every record to the file and closes it

        const fs::path cur = dir / "smaragd.log";
        const fs::path old = dir / "smaragd.log.1";
        const bool curThere = fs::is_regular_file(cur, ec);
        runner.assertTrue(tag + "smaragd.log exists under the UTF-8 directory", curThere);
        const uintmax_t curSize = curThere ? fs::file_size(cur, ec) : 0;
        runner.assertTrue(tag + "smaragd.log holds the last record",
                          curThere && slurp(cur).find("qbx399-last-record keep="
                                                      + std::to_string(keep)) != std::string::npos);
        runner.assertTrue(tag + "rotation kept smaragd.log under its cap ("
                              + std::to_string(curSize) + " < " + std::to_string(kCap) + " bytes)",
                          curThere && curSize < kCap);
        if (keep == 1) {
            const bool oldThere = fs::is_regular_file(old, ec);
            runner.assertTrue(tag + "rotation renamed it to smaragd.log.1", oldThere);
            runner.assertTrue(tag + "smaragd.log.1 is one full file (>= cap - one record)",
                              oldThere && fs::file_size(old, ec) + 200 >= kCap);
        }
        const int entries = countEntries(dir);
        runner.assertTrue(tag + "nothing else was created in the directory ("
                              + std::to_string(entries) + " entries)",
                          entries == (keep == 1 ? 2 : 1));
    }

    fs::remove_all(root, ec);
}

// ============================================================================
// The file sink creates its directory, or says once that it cannot (QBX-419)
// ============================================================================
//
// main() hands setFileSink() the config directory, which on a first run (or
// with a fresh SMARAGD_CONFIG_DIR) does not exist until the first settings
// write. The sink opened smaragd.log in it without creating it, so such a run
// wrote no log at all, and said nothing about it. Here:
//   - a directory two levels below one that does not exist, under a non-ASCII
//     name, ends up holding smaragd.log with the record;
//   - a directory that CANNOT be made (its parent is a regular file) leaves
//     exactly one warning in the ring, in category "log", naming it.
// Runs second, right after the QBX-399 test and for the same reason.

static void testFileSinkCreatesItsDir(TestRunner& runner)
{
    std::cout << "\n-- file sink creates its directory (QBX-419) --" << std::endl;

    TwLog& log = TwLog::instance();
    const fs::path root = fs::current_path()
        / fs::u8path("qbx419_\xC3\xA4_\xE6\x97\xA5\xE6\x9C\xAC");
    std::error_code ec;
    fs::remove_all(root, ec);

    // 1. A missing directory, missing parents included.
    const fs::path dir = root / "config" / "Smaragd";
    runner.assertTrue("the directory does not exist beforehand", !fs::exists(root, ec));
    log.setFileSink(dir.u8string(), 8u * 1024u * 1024u, 1);
    TW_LOGI("qbx419", "qbx419-record-in-a-fresh-dir");
    log.shutdown();   // drains every record to the file and closes it
    const fs::path file = dir / "smaragd.log";
    runner.assertTrue("the sink created the directory and smaragd.log in it",
                      fs::is_regular_file(file, ec));
    runner.assertTrue("...holding the record",
                      slurp(file).find("qbx419-record-in-a-fresh-dir") != std::string::npos);

    // 2. A directory that cannot be made: its parent is a regular file. The
    // root is made here, not left to part 1, so this part stands on its own.
    fs::create_directories(root, ec);
    const fs::path blocker = root / "blocker";
    { std::ofstream(blocker) << "not a directory\n"; }
    const fs::path bad = blocker / "Smaragd";
    const uint64_t b = log.nextSeq();
    log.setFileSink(bad.u8string(), 8u * 1024u * 1024u, 1);
    for (int i = 0; i < 3; ++i)
        TW_LOGI("qbx419", "qbx419-record-without-a-file %d", i);
    log.shutdown();
    std::vector<LogRecord> out;
    log.snapshot(b, log.nextSeq(), out);
    int reports = 0;
    bool namesDir = false;
    for (const LogRecord& r : out) {
        if (std::string(TwLog::categoryName(r.catId)) == "log"
            && r.text.rfind("log file: ", 0) == 0) {
            ++reports;
            namesDir = r.text.find(bad.u8string()) != std::string::npos;
            std::cout << "  report: " << r.text << std::endl;
        }
    }
    runner.assertEqualU("a directory that cannot be made is reported exactly once",
                        (uint64_t)reports, 1);
    runner.assertTrue("...naming the directory", namesDir);
    runner.assertTrue("...at warn", [&] {
        for (const LogRecord& r : out)
            if (r.text.rfind("log file: ", 0) == 0) return r.level == LogLevel::Warn;
        return false;
    }());
    runner.assertTrue("...and nothing was created under the blocker",
                      !fs::exists(bad, ec) && fs::is_regular_file(blocker, ec));

    fs::remove_all(root, ec);
}

// ============================================================================
// Ring wraparound accounting
// ============================================================================

static void testRingWraparound(TestRunner& runner)
{
    TwLog& log = TwLog::instance();
    log.setConsole(false);
    log.setMinLevel(LogLevel::Trace);
    log.setCapacity(64);

    // Seqs are relative to `b`: setCapacity keeps what the tests above logged
    // (QBX-405), so the ring does not start empty and nextSeq does not start
    // at 0. b + 64 records first, so every record resident below is this
    // test's own.
    const uint64_t b = log.nextSeq() + 64;
    for (int i = 0; i < 64; ++i) log.logf(LogLevel::Info, "test", __FILE__, __LINE__, "prefill %d", i);
    runner.assertEqualU("prefilled: nextSeq", log.nextSeq(), b);
    runner.assertEqualU("prefilled: firstSeq", log.firstSeq(), b - 64);

    for (int i = 0; i < 40; ++i) log.logf(LogLevel::Info, "test", __FILE__, __LINE__, "record %d", i);

    runner.assertEqualU("under capacity: nextSeq", log.nextSeq(), b + 40);
    runner.assertEqualU("under capacity: firstSeq", log.firstSeq(), b + 40 - 64);

    // Push past capacity: the oldest 40 must fall out.
    for (int i = 40; i < 104; ++i) log.logf(LogLevel::Info, "test", __FILE__, __LINE__, "record %d", i);

    runner.assertEqualU("over capacity: nextSeq", log.nextSeq(), b + 104);
    runner.assertEqualU("over capacity: firstSeq advanced", log.firstSeq(), b + 104 - 64);

    // snapshot() must clamp to what is still resident, not invent records.
    std::vector<LogRecord> out;
    size_t n = log.snapshot(0, log.nextSeq(), out);
    runner.assertEqualU("snapshot(0,next) clamps to capacity", n, 64);
    runner.assertTrue("snapshot starts at firstSeq",
                      !out.empty() && out.front().seq == b + 104 - 64);
    runner.assertTrue("snapshot ends at nextSeq-1",
                      !out.empty() && out.back().seq == b + 103);

    // Contents must match the seq, i.e. we read the slot we think we do.
    bool contentsOk = true;
    for (const LogRecord& r : out) {
        char expect[64];
        std::snprintf(expect, sizeof expect, "record %d", (int)(r.seq - b));
        if (r.text != expect) { contentsOk = false; break; }
    }
    runner.assertTrue("snapshot contents match their seq", contentsOk);

    // A sub-range in the middle.
    n = log.snapshot(b + 50, b + 60, out);
    runner.assertEqualU("sub-range count", n, 10);
    runner.assertTrue("sub-range start", !out.empty() && out.front().seq == b + 50);

    // A fully-evicted range yields nothing rather than garbage.
    n = log.snapshot(b, b + 10, out);
    runner.assertEqualU("fully evicted range is empty", n, 0);

    // An entirely-future range likewise.
    n = log.snapshot(b + 500, b + 600, out);
    runner.assertEqualU("future range is empty", n, 0);
}

// ============================================================================
// A resize KEEPS what is resident, and a sink attached after it gets it
// (QBX-405)
// ============================================================================
//
// main() can size the ring only once SApplication's constructor has logged
// into it: the user's log options live in SSettings, which needs the
// application. setCapacity() used to clear the ring and restart nextSeq at 0,
// so every record of the constructor -- "no plugin probe executable" among
// them, the one line that would have shown QBX-404 -- was gone before
// setFileSink() replayed "from the oldest resident record".
static void testResizeKeepsResident(TestRunner& runner)
{
    std::cout << "\n-- a resize keeps the resident records (QBX-405) --" << std::endl;

    TwLog& log = TwLog::instance();
    log.setConsole(false);
    log.setMinLevel(LogLevel::Trace);

    // `out` is exactly "keep <firstIdx>" .. at seq firstSeq ..., 16 of them.
    auto textsAre = [](const std::vector<LogRecord>& out, uint64_t firstSeq,
                       int firstIdx) {
        if (out.size() != 16) return false;
        for (size_t i = 0; i < out.size(); ++i) {
            char expect[32];
            std::snprintf(expect, sizeof expect, "keep %d", firstIdx + (int)i);
            if (out[i].seq != firstSeq + i || out[i].text != expect) return false;
        }
        return true;
    };

    // 16 slots, 40 records: [b+24, b+40) resident, the first 24 lapped.
    log.setCapacity(16);
    const uint64_t b = log.nextSeq();
    for (int i = 0; i < 40; ++i)
        log.logf(LogLevel::Info, "resize", __FILE__, __LINE__, "keep %d", i);

    // GROW. Nothing moves, and the 24 lapped records do NOT come back as the
    // empty slots of a bigger ring.
    log.setCapacity(1000);
    runner.assertEqualU("grow: nextSeq unchanged", log.nextSeq(), b + 40);
    runner.assertEqualU("grow: firstSeq is the oldest that was resident",
                        log.firstSeq(), b + 24);
    std::vector<LogRecord> out;
    log.snapshot(0, log.nextSeq(), out);
    runner.assertTrue("grow: the 16 resident records survive, at their own seq",
                      textsAre(out, b + 24, 24));

    // SHRINK below what is resident: the NEWEST that fit stay.
    for (int i = 40; i < 70; ++i)
        log.logf(LogLevel::Info, "resize", __FILE__, __LINE__, "keep %d", i);
    log.setCapacity(16);
    runner.assertEqualU("shrink: nextSeq unchanged", log.nextSeq(), b + 70);
    runner.assertEqualU("shrink: firstSeq keeps the newest 16", log.firstSeq(), b + 54);
    log.snapshot(0, log.nextSeq(), out);
    runner.assertTrue("shrink: the newest 16 survive, at their own seq",
                      textsAre(out, b + 54, 54));

    // ... and the resized ring laps at its new size.
    log.logf(LogLevel::Info, "resize", __FILE__, __LINE__, "keep %d", 70);
    runner.assertEqualU("after the shrink one more record laps the oldest",
                        log.firstSeq(), b + 55);
    log.snapshot(0, log.nextSeq(), out);
    runner.assertTrue("after the shrink the ring holds keep 55..70",
                      textsAre(out, b + 55, 55));

    // MAIN()'S ORDER: a record logged before the resize reaches a file sink
    // attached after it.
    log.setCapacity(4096);
    TW_LOGW("resize", "qbx405-logged-before-the-resize");
    log.setCapacity(100000);
    const fs::path dir = fs::current_path() / "qbx405_sink";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    log.setFileSink(dir.u8string(), 8u * 1024u * 1024u, 1);
    TW_LOGI("resize", "qbx405-logged-after-the-sink");
    log.shutdown();   // drains every record to the file and closes it
    const std::string file = slurp(dir / "smaragd.log");
    runner.assertTrue("a record logged before setCapacity reaches a file sink attached after it",
                      file.find("qbx405-logged-before-the-resize") != std::string::npos);
    runner.assertTrue("...and the sink writes what comes after it too",
                      file.find("qbx405-logged-after-the-sink") != std::string::npos);
    fs::remove_all(dir, ec);
}

// ============================================================================
// One record per line
// ============================================================================

static void testLineSplitting(TestRunner& runner)
{
    TwLog& log = TwLog::instance();
    log.setCapacity(64);

    const uint64_t b = log.nextSeq();
    log.logf(LogLevel::Info, "test", __FILE__, __LINE__, "alpha\nbeta\ngamma");
    runner.assertEqualU("embedded newlines split into records", log.nextSeq() - b, 3);

    std::vector<LogRecord> out;
    log.snapshot(b, b + 3, out);
    runner.assertTrue("line 1", out.size() == 3 && out[0].text == "alpha");
    runner.assertTrue("line 2", out.size() == 3 && out[1].text == "beta");
    runner.assertTrue("line 3", out.size() == 3 && out[2].text == "gamma");

    const uint64_t b2 = log.nextSeq();
    log.logf(LogLevel::Info, "test", __FILE__, __LINE__, "trailing newline\n");
    log.snapshot(b2, b2 + 1, out);
    runner.assertTrue("trailing newline stripped, not turned into a blank record",
                      log.nextSeq() == b2 + 1 && out.size() == 1 &&
                      out[0].text == "trailing newline");
}

// ============================================================================
// Level gating
// ============================================================================

static void testLevelGate(TestRunner& runner)
{
    TwLog& log = TwLog::instance();
    log.setCapacity(64);
    log.setMinLevel(LogLevel::Warn);
    const uint64_t b = log.nextSeq();

    log.logf(LogLevel::Error, "test", __FILE__, __LINE__, "error passes");
    log.logf(LogLevel::Warn,  "test", __FILE__, __LINE__, "warn passes");
    log.logf(LogLevel::Info,  "test", __FILE__, __LINE__, "info is dropped");
    log.logf(LogLevel::Debug, "test", __FILE__, __LINE__, "debug is dropped");

    runner.assertEqualU("minLevel gates at the call site", log.nextSeq() - b, 2);
    log.setMinLevel(LogLevel::Trace);
}

// ============================================================================
// Category and thread interning
// ============================================================================

static void testInterning(TestRunner& runner)
{
    TwLog& log = TwLog::instance();
    log.setCapacity(64);

    const uint64_t b = log.nextSeq();
    log.logf(LogLevel::Info, "devices",  __FILE__, __LINE__, "a");
    log.logf(LogLevel::Info, "schedule", __FILE__, __LINE__, "b");
    log.logf(LogLevel::Info, "devices",  __FILE__, __LINE__, "c");

    std::vector<LogRecord> out;
    log.snapshot(b, b + 3, out);
    runner.assertTrue("same category interns to the same id",
                      out.size() == 3 && out[0].catId == out[2].catId);
    runner.assertTrue("distinct categories get distinct ids",
                      out.size() == 3 && out[0].catId != out[1].catId);
    runner.assertTrue("category id resolves back to its name",
                      out.size() == 3 &&
                      std::string(TwLog::categoryName(out[0].catId)) == "devices");

    const uint16_t devicesId = out.empty() ? 0xFFFF : out[0].catId;

    // Same text through a different pointer must NOT create a second id --
    // otherwise the dock's category filter would list "devices" twice.
    std::string dyn = "devi";
    dyn += "ces";
    log.logf(LogLevel::Info, dyn.c_str(), __FILE__, __LINE__, "d");
    log.snapshot(b + 3, b + 4, out);
    runner.assertTrue("category interned by text, not just pointer",
                      out.size() == 1 && out[0].catId == devicesId);

    // A recycled address must not inherit the dead string's category. Force the
    // case: let a heap string die, then log a DIFFERENT category and check it
    // did not get filed under the old name.
    uint16_t recycledId = 0xFFFF;
    {
        std::string tmp = "ephemeral-category";
        log.logf(LogLevel::Info, tmp.c_str(), __FILE__, __LINE__, "e");
        log.snapshot(b + 4, b + 5, out);
        recycledId = out.empty() ? 0xFFFF : out[0].catId;
    }
    for (int i = 0; i < 32; ++i) {          // churn the allocator
        std::string reuse = "recycled-slot-XXXXX";
        log.logf(LogLevel::Info, reuse.c_str(), __FILE__, __LINE__, "r%d", i);
    }
    std::vector<LogRecord> tail;
    log.snapshot(log.nextSeq() - 1, log.nextSeq(), tail);
    runner.assertTrue("a recycled address does not inherit a dead category",
                      tail.size() == 1 && tail[0].catId != recycledId &&
                      std::string(TwLog::categoryName(tail[0].catId)) ==
                          "recycled-slot-XXXXX");
}

// ============================================================================
// Concurrency: no lost, no duplicated seq
// ============================================================================

static void testConcurrentProducers(TestRunner& runner)
{
    TwLog& log = TwLog::instance();
    log.setConsole(false);
    log.setMinLevel(LogLevel::Trace);

    const int kThreads = 8;
    const int kPerThread = 4000;
    const int kTotal = kThreads * kPerThread;

    // Ring larger than the total, so nothing is evicted and we can check the
    // full set rather than a window.
    log.setCapacity(kTotal + 1024);
    const uint64_t b = log.nextSeq();   // what the ring kept is not this test's

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&log, t, kPerThread] {
            char name[32];
            std::snprintf(name, sizeof name, "producer-%d", t);
            TwLog::nameThread(name);
            for (int i = 0; i < kPerThread; ++i)
                log.logf(LogLevel::Info, "conc", __FILE__, __LINE__, "t%d i%d", t, i);
        });
    }
    for (std::thread& th : threads) th.join();

    runner.assertEqualU("every record landed", log.nextSeq() - b, (uint64_t)kTotal);

    std::vector<LogRecord> out;
    log.snapshot(b, log.nextSeq(), out);
    runner.assertEqualU("snapshot returns them all", out.size(), (size_t)kTotal);

    // Each seq appears exactly once and in order; no torn text.
    bool seqOk = true, textOk = true;
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i].seq != b + i) { seqOk = false; break; }
        const std::string& s = out[i].text;
        if (s.size() < 4 || s[0] != 't' || s.find(" i") == std::string::npos)
            { textOk = false; break; }
    }
    runner.assertTrue("seq is dense and strictly increasing", seqOk);
    runner.assertTrue("no torn/interleaved message text", textOk);

    // Every producer thread got its own interned slot.
    std::set<uint32_t> slots;
    for (const LogRecord& r : out) slots.insert(r.threadId);
    runner.assertEqualU("one thread slot per producer", slots.size(), (size_t)kThreads);
}

// ============================================================================
// The non-blocking (realtime) path must never wait
// ============================================================================
//
// INVARIANT 5 IS A BEHAVIOUR, NOT A LATENCY, AND IS NOW GATED AS ONE (QBX-193).
// This was one test that kept the worst single `logf` latency of an RT thread
// over 300 ms of five-way contention and asserted `worst < 2000us`. The intent
// was right -- the point of try_lock IS a bounded worst case -- but a worst
// case over 300 ms of five contending threads is dominated by OS SCHEDULING,
// not by the lock: one descheduling of the probe thread exceeds any microsecond
// bound with the design working perfectly. Measured on an unmodified tree, 60
// consecutive runs of this binary: 35 passed, 25 FAILED, the failures arriving
// in one contiguous block while the load average was 4.51 -- min 2820us,
// median 4989us, max 11452us, which is 5.7x the bound. It turned CI red on a
// PR whose entire diff was one paragraph of markdown, and again on a release
// gate (QBX-200), where the same run reported 211,295 records dropped to
// contention: the machine was saturated, which is the condition a wall-clock
// ceiling is least able to survive.
//
// Worse, the load-INSENSITIVE property sat beside it unasserted:
//
//     runner.assertTrue("contention was reported as drops, not stalls ...",
//                       true);   // informational: any value is correct
//
// `assertTrue(..., true)` asserts nothing, so the only real gate on "the RT
// path never waits" was a measurement of the scheduler. Relaxing the number
// would have left the design ungated; raising it makes the test meaningless at
// any load. So it is split in two, which is this project's standing rule --
// assert load-sensitive quantities as floors and the load-insensitive
// structure exactly:
//
//   1. testNonBlockingDropsRatherThanWaits -- the real gate, and it contains
//      no clock at all. The test HOLDS the sink's mutex, so try_lock cannot
//      succeed and the drop is a fact rather than a probability.
//   2. testNonBlockingUnderContention -- the five-thread scenario, kept
//      because it is the only place the two paths run concurrently for real,
//      with its load-sensitive quantities asserted as FLOORS and the worst-case
//      latency REPORTED rather than asserted.

// (1) THE DETERMINISTIC HALF, and the one that gates the design.
//
// Hold the lock, make exactly ONE non-blocking call, and the promise becomes
// observable without a clock: the call returns, the drop counter moves by
// exactly one, and the ring does not grow. Release, and the next call lands.
//
// WHY IT CANNOT HANG WHEN THE PROPERTY IS BROKEN: a build whose non-blocking
// path took a blocking acquire would wait on the held lock forever. So the call
// is made on its own thread and awaited with a bounded `wait_for`, and the
// guard is released before the future is joined. That timeout is NOT a latency
// bound -- it is a deadlock escape, and any value orders of magnitude above
// scheduling noise does the same job -- so this test has no tolerance that load
// can break. A blocking build fails it in about a second instead of timing the
// suite out.
static void testNonBlockingDropsRatherThanWaits(TestRunner& runner)
{
    TwLog& log = TwLog::instance();
    log.setConsole(false);
    log.setMinLevel(LogLevel::Trace);
    log.setCapacity(4096);

    // Deltas, never absolutes: the sink is a process-wide singleton and the
    // tests above have already written to this ring.
    const uint64_t seqBefore     = log.nextSeq();
    const uint64_t droppedBefore = log.droppedCount();

    std::future<void> call;
    bool     returnedWhileHeld = false;
    uint64_t droppedDelta      = 0;

    {
        // Inside this scope THIS thread may not log, and may not call
        // nextSeq()/firstSeq()/snapshot(): all of them take the very mutex the
        // guard holds, and std::mutex is not recursive. droppedCount() is
        // lock-free, so it is the one counter readable from in here.
        TwLog::SinkLockForTest held(log);

        call = std::async(std::launch::async, [&log] {
            TwLog::markNonBlocking();
            TwLog::nameThread("rt-probe");
            log.logf(LogLevel::Warn, "rt", __FILE__, __LINE__, "one rt record");
        });

        returnedWhileHeld =
            call.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
        if (returnedWhileHeld)
            droppedDelta = log.droppedCount() - droppedBefore;
    }

    // The lock is free again, so a call that BLOCKED (a broken build) completes
    // here instead of deadlocking the test process.
    call.wait();

    runner.assertTrue("a non-blocking logf RETURNS while the lock is held",
                      returnedWhileHeld);
    runner.assertEqualU("...counting exactly one drop", droppedDelta, 1);
    runner.assertEqualU("...and the dropped record never reached the ring",
                        log.nextSeq(), seqBefore);
    // A build that blocks rather than drops fails all three, and all three name
    // the same cause. That is deliberate: the pass/fail counts stay comparable
    // between a good and a broken run, which a skip would not do.

    // THE OTHER HALF OF THE PROMISE: dropping is what CONTENTION costs, not
    // what the path always does. With the lock free, the same call must land --
    // otherwise "never waits" could be satisfied by never logging at all.
    const uint64_t droppedAtRelease = log.droppedCount();
    std::thread after([&log] {
        TwLog::markNonBlocking();
        TwLog::nameThread("rt-probe-2");
        log.logf(LogLevel::Warn, "rt", __FILE__, __LINE__, "one rt record");
    });
    after.join();

    runner.assertEqualU("with the lock free the same call LANDS",
                        log.nextSeq(), seqBefore + 1);
    runner.assertEqualU("...and counts no drop",
                        log.droppedCount(), droppedAtRelease);
}

// (2) THE CONTENTION HALF. It asserts the BEHAVIOUR and reports the numbers.
//
// Four noise threads hammer the lock while one non-blocking thread logs as fast
// as it can for 300 ms. Nothing here is a tolerance on time, and -- measured,
// see below -- nothing here is a throughput floor either.
//
// WHY THERE IS NO THROUGHPUT FLOOR, THOUGH QBX-193 ASKED FOR ONE. The ticket
// proposed raising the old `rtCalls > 100` to "something a BLOCKING
// implementation could not reach". No such number exists, because a
// non-blocking producer's advantage requires it to be SCHEDULED: starve it of
// CPU and its throughput collapses towards the blocking threads it competes
// with, while the design is working perfectly. Measured on the 12-core dev box,
// same binary, only the emit path changed:
//
//   non-blocking (try_lock, shipped), idle         : 626,505-769,873 calls
//   blocking acquire (sabotage S1), idle           : 118,015-128,879 calls
//   non-blocking (shipped), 36 spinners on 12 cores: 134,259-252,420 calls
//
// The third row OVERLAPS the second, so an absolute floor between them does not
// exist. A RATIO against one noise thread in the same run was tried next and
// fails for the same reason: 4.05-5.60x idle, but 1.18-2.2x under that load, so
// a 2x floor failed 23 runs in 60. (For scale, the OLD 2000us ceiling failed
// 60 of those same 60.) A floor low enough to be safe everywhere is one a
// blocking build also clears, which gates nothing.
//
// So the load-sensitive quantities are PRINTED and the load-INSENSITIVE
// behaviour is asserted: a non-blocking producer that loses the race DROPS, and
// a blocking one never drops at all (sabotage S1 reports exactly zero). The
// deterministic test above is where the design is really gated; this one proves
// the two paths survive each other for real and that the scenario contends.

// The scenario has to have RUN. Deliberately far below anything either
// implementation reaches, because it is not a performance claim: 1000 calls
// over 300 ms is 3.3 per millisecond, and a box that cannot manage that has
// told us something other than whether try_lock works.
static const uint64_t kScenarioRanFloor = 1000;

static void testNonBlockingUnderContention(TestRunner& runner)
{
    TwLog& log = TwLog::instance();
    log.setConsole(false);
    log.setMinLevel(LogLevel::Trace);
    log.setCapacity(4096);

    const uint64_t droppedBefore = log.droppedCount();

    std::atomic<bool> stop{false};
    std::atomic<int64_t> worstUs{0};
    std::atomic<uint64_t> rtCalls{0};
    std::atomic<uint64_t> noiseCalls{0};

    // Hammer the lock from ordinary threads so the RT thread genuinely contends.
    std::vector<std::thread> noise;
    for (int t = 0; t < 4; ++t) {
        noise.emplace_back([&log, &stop, &noiseCalls] {
            while (!stop.load(std::memory_order_relaxed)) {
                log.logf(LogLevel::Info, "noise", __FILE__, __LINE__, "filler filler filler");
                noiseCalls.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }

    std::thread rt([&log, &stop, &worstUs, &rtCalls] {
        TwLog::markNonBlocking();
        TwLog::nameThread("audio-rt");
        while (!stop.load(std::memory_order_relaxed)) {
            const auto t0 = std::chrono::steady_clock::now();
            log.logf(LogLevel::Warn, "rt", __FILE__, __LINE__, "rt tick %llu",
                     (unsigned long long)rtCalls.load(std::memory_order_relaxed));
            const auto dt = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - t0).count();
            if (dt > worstUs.load(std::memory_order_relaxed))
                worstUs.store(dt, std::memory_order_relaxed);
            rtCalls.fetch_add(1, std::memory_order_relaxed);
        }
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    stop.store(true, std::memory_order_relaxed);
    rt.join();
    for (std::thread& th : noise) th.join();

    const uint64_t calls    = rtCalls.load();
    const uint64_t perNoise = noiseCalls.load() / 4;
    const uint64_t dropped  = log.droppedCount() - droppedBefore;

    // REPORTED, NOT ASSERTED -- all three. The worst case is the number the old
    // bound gated on, and what it is honestly good for is telling a reader how
    // loaded the machine was. The throughput and the ratio are here so that a
    // future reader can repeat the measurement in the comment above rather than
    // trust it. None of them costs a pass count.
    std::cout << "INFO rt=" << calls << " calls vs " << perNoise
              << " per blocking producer (ratio "
              << (perNoise ? (double)calls / (double)perNoise : 0.0) << "x), "
              << dropped << " dropped, worst single RT logf " << worstUs.load()
              << "us -- all REPORTED, none asserted: every one of them is a"
                 " property of the scheduler as much as of the code (QBX-193)"
              << std::endl;

    runner.assertTrue("the contention scenario ran (rt calls=" +
                          std::to_string(calls) + " >= " +
                          std::to_string(kScenarioRanFloor) + ")",
                      calls >= kScenarioRanFloor);

    // THE LOAD-INSENSITIVE BEHAVIOUR, and the only assertion here that gates
    // the design: under real contention a non-blocking producer loses the race
    // sometimes, and when it does it DROPS. A build that waits instead reports
    // exactly zero drops however loaded the machine is, so this bites sabotage
    // S1 on every host. It also keeps the scenario from going vacuous -- a run
    // in which the RT thread never once lost the race would prove nothing.
    runner.assertTrue("contention was reported as drops, not stalls (dropped=" +
                          std::to_string(dropped) + ")",
                      dropped > 0);
}

// ============================================================================
// The sink is IMMORTAL, and shutdown() is not a destructor
// ============================================================================
//
// A late record -- from a background thread that outlives main, or from an
// atexit handler running after static destruction -- must never be able to
// touch a destroyed mutex. It used to: the singleton was a function-local
// `static TwLog inst`, constructed at the first log call (inside main) and
// therefore destroyed BEFORE namespace-scope statics that own threads. The
// plugin registry is one of those; its scan thread logged into the corpse, the
// std::system_error escaped, and the process abort()ed after printing PASS
// (plan/STATE.md 2026-08-16).
//
// Two halves are asserted here. The cheap half: shutdown() is idempotent and
// logging after it still works, from this thread and from a fresh one. The
// sharp half is the atexit handler registered at the very top of main(), BEFORE
// anything in this process has called TwLog::instance() -- destructor and
// atexit registrations run in one LIFO order, so a handler registered first
// runs LAST, after the sink's destructor would have run. With an immortal sink
// it is simply a log call; with the old one it was undefined behaviour that
// reliably terminated this binary.
static void testShutdownIsSafe(TestRunner& runner)
{
    std::cout << "\n-- shutdown() is safe, and late records do not crash --"
              << std::endl;

    TwLog& log = TwLog::instance();

    // testFileSinkNonAsciiDir shut its file sink down again, so no writer
    // runs here and this is the no-op path.
    log.shutdown();
    log.shutdown();   // idempotent

    const uint64_t before = log.nextSeq();
    TW_LOGI("shutdown", "logged after shutdown, from the main thread");

    std::atomic<bool> threadOk{false};
    std::thread late([&threadOk] {
        TW_LOGI("shutdown", "logged after shutdown, from a thread started after it");
        threadOk.store(true, std::memory_order_relaxed);
    });
    late.join();

    runner.assertTrue("a thread started after shutdown() can still log",
                      threadOk.load(std::memory_order_relaxed));
    runner.assertTrue("records emitted after shutdown() still reach the ring",
                      log.nextSeq() == before + 2);

    // And the sink is still usable afterwards: shutting down does not poison it.
    log.shutdown();
    runner.assertTrue("shutdown() after a late record is still safe", true);
}

// ============================================================================

int main()
{
    // Registered FIRST, before any TwLog::instance() call in this process, so
    // it runs LAST -- after the point at which a mortal sink would already be
    // destroyed. See testShutdownIsSafe above.
    std::atexit([] {
        TW_LOGI("atexit", "logged from an atexit handler, after static destruction");
    });

    TestRunner runner;

    std::cout << "=== TwLog ===" << std::endl;
    testFileSinkNonAsciiDir(runner);   // first: see its comment
    testFileSinkCreatesItsDir(runner);
    testRingWraparound(runner);
    testResizeKeepsResident(runner);
    testLineSplitting(runner);
    testLevelGate(runner);
    testInterning(runner);
    testConcurrentProducers(runner);
    testNonBlockingDropsRatherThanWaits(runner);
    testNonBlockingUnderContention(runner);
    testShutdownIsSafe(runner);

    runner.printSummary();

    return runner.failCount > 0 ? 1 : 0;
}
