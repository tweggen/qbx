# tw/core — CONTRACT

Purpose: the bottom of the dependency graph — value types and pure utilities
every other module builds on. Nothing here knows about components, pages,
files, or the app.

Public headers: twtypes.h (sample_t/offset_t/length_t/idx_t, preview_t,
SAMPLE_NORM_*), twformat.h (twFormat + capability domains), twfraction.h
(exact rational arithmetic for positions), twconvert.h (twConvertFrames —
format conversion, NO rate change), generation_promise.h
(std::future-based generation gate), exc.h, twsyslog.h, twlog.h (TwLog — the
process-wide log sink and the TW_LOG* macros; proposal 24).
twqtfree.h (QBX-305: twQtFreeScope, the Qt-free claim a raw std::thread makes
for its work, and twQtFreeWatch, the test seam that counts QObjects constructed
inside an open scope through Qt's qtHookData table; adoption's own
QAdoptedThread is one of them, so the count sees adoption by any route).
twutf8path.h (QBX-151: twFopenUtf8 / twSfOpenUtf8, opening a UTF-8 path on
every platform -- on Windows by widening it and calling _wfopen / sf_wchar_open,
because a narrow path is read in the ANSI code page there. Header-only, and
twSfOpenUtf8 is a template so tw/core never names libsndfile: it resolves
sf_open / sf_wchar_open where a module that links libsndfile instantiates it.
That is a carve-out from "nothing here knows about files", made because
tw/sinks and tw/analysis both need it and tw/core is the only module both may
include. QBX-399 added twRemoveUtf8 / twRenameUtf8 (_wremove / _wrename on
Windows) and routed TwLog's file sink through all three: smaragd.log is opened
AND rotated by its UTF-8 path, since a sink that opened its file but missed
its renames would append past fileMaxBytes for ever. QBX-419 added
twMkpathUtf8, with which the sink creates its directory.)
twutf8args.h (QBX-403: twUtf8Args, a program's command-line arguments as
UTF-8 -- on Windows from the wide command line, GetCommandLineW +
CommandLineToArgvW, because the narrow argv of main() is the ANSI code page
there; elsewhere argv as it is. Plus twWideToUtf8, the inverse of twUtf8ToWide.
Header-only; a Windows caller links shell32. A shipped program that takes a
path on its command line reads it through here, as smaragd_pluginprobe does.)

Depends on: QtCore only. Forbidden: every other tw/ module, anything app/.

Threading: everything is a value type or stateless function except
GenerationPromise and TwLog, both internally synchronized. TwLog is callable
from any thread including the RT audio callback (see invariant 5).

Invariants:
1. This module includes NOTHING from the rest of the project.
2. twConvertFrames converts sample type/channels only; sample-RATE conversion
   is tw/sources (twResampler / viewAtRate) — never add it here.
3. Fraction is exact: position math that must round-trip through project
   files goes through Fraction, not double (see proposal 04).
4. TwLog is plain C++ — no QObject, no signals, no Qt types on its producer
   path. Engine and worker threads log through it, and they must never touch
   Qt (docs/contracts/THREADING.md).
5. A thread that calls TwLog::markNonBlocking() (the RT audio callback) never
   waits: it truncates at TW_LOG_RT_MAX and try_locks, counting a drop.
   THIS IS A BEHAVIOUR AND IS GATED AS ONE (QBX-193). It was gated for a time
   by a wall-clock worst case -- `worst single logf < 2000us` over 300 ms of
   five-way contention -- which measures the SCHEDULER: one descheduling of the
   probe thread breaks any microsecond bound with the design working perfectly
   (measured 25 failures in 60 runs on an unmodified tree, and it turned CI red
   on a PR whose entire diff was a markdown paragraph). The gate is now
   deterministic: a test holds the sink's mutex through TwLog::SinkLockForTest,
   so try_lock CANNOT succeed, and one non-blocking call must then return,
   count exactly one drop, and leave the ring unchanged -- no clock involved.
   NO THROUGHPUT FLOOR SEPARATES THE TWO IMPLEMENTATIONS, measured rather than
   assumed: starve the non-blocking thread of CPU and its throughput collapses
   towards the blocking threads it competes with (626,505-769,873 calls idle,
   but 134,259-252,420 under 36 spinners on 12 cores, against 118,015-128,879
   for a blocking build idle -- the ranges overlap, and a ratio against one
   noise thread fails for the same reason). So the contention test asserts only
   that a losing non-blocking producer DROPS -- a blocking build reports
   exactly zero drops on every host -- and prints the rest.
6. TwLog IS IMMORTAL. TwLog::instance() returns a heap instance that is created
   once and NEVER destroyed, so a record emitted from any thread at any point
   in process teardown can never lock a destroyed mutex. A function-local
   `static TwLog inst` could not hold that property: it is constructed at the
   FIRST log call (inside main) and is therefore destroyed EARLY -- before
   namespace-scope statics that own threads, one of which is the plugin
   registry, whose scan thread logs while it is being joined. That combination
   hung the process after PASS (plan/STATE.md 2026-08-16). The consequence is
   that shutdown() -- flush + join the file writer -- is an EXPLICIT call from
   the app's orderly teardown (main.cpp's smaragdOrderlyShutdown, on every path
   out of main including the --test-case std::exit), never a destructor.
   Logging after shutdown() is safe and reaches the ring; it just does not
   reach the file. Asserted by twlog_test (late records from a fresh thread,
   plus an atexit handler registered before the sink exists).

7. **String→double parsing in `parseFractionOrDouble` is LOCALE-INDEPENDENT**
   (found 2026-08-21: every clip time-COMPRESSED with `resize-clip
   stretch="0.5"` rendered as digital silence, on Linux only). `std::stod`/
   `strtod` read the C library's GLOBAL locale — the one `std::setlocale()`
   mutates — not the separate C++ `std::locale` mechanism, and Qt's platform
   integration calls `setlocale(LC_ALL, "")` while constructing `QApplication`
   (confirmed by probe, including under `QT_QPA_PLATFORM=offscreen`) whenever
   the environment's `LC_NUMERIC` names a comma-decimal locale — e.g.
   `de_DE.UTF-8`, an ordinary developer-machine setting on Linux, and never
   seen on Windows because the Win32 CRT does not adopt `LC_NUMERIC` from the
   environment on its own. Every `.qxp`/`.qxa` attribute this parser reads is
   written with `.` as the decimal point, so under a comma locale
   `std::stod("0.5")` silently parsed only the leading `"0"` and returned
   `0.0` — collapsing to `Fraction(0)`, which every caller downstream (e.g.
   `twGrainSource`'s ctor) then clamps away from zero as if no stretch had
   been requested at all. `parseDoubleInvariant()` (a `std::istringstream`
   imbued with `std::locale::classic()` — a mechanism `setlocale()` cannot
   touch) is the ONLY correct way to parse a decimal literal anywhere in this
   codebase; never add a bare `std::stod`/`std::strtod` call on a value that
   came from a project file, a script attribute, or any other portable
   spelling.

**Toolchain constraint — no `thread_local` with a non-trivial destructor.**
On MinGW-w64 GCC 13.1.0 (x86_64-posix-seh, the Windows build compiler), a
`thread_local std::string`/`std::vector`/anything needing `__cxa_thread_atexit`
corrupts the heap once ~3+ threads touch it — STATUS_HEAP_CORRUPTION
(0xc0000374), reproduced 10/10 in an 8-thread program with no project code
linked in. POD thread_locals (bool, integers, pointers, plain arrays) are fine
and are what twlog.cc and tw_freeze_context.h use. This applies to the whole
codebase, not just this module.

**A resize keeps the ring; a seq is never reused (QBX-405).**
`TwLog::setCapacity()` keeps the newest resident records that fit, at their own
seq, and never moves nextSeq. It used to clear the ring and restart nextSeq at
0, and main() calls it only after SApplication's constructor has logged
(the user's log options live in SSettings, which needs the application): every
constructor record -- the "no plugin probe executable" warning that would have
shown QBX-404 among them -- was gone before setFileSink() replayed "from the
oldest resident record". For the same reason `setConsole(true, /*replay*/true)`
first writes the resident records at or below minLevel() that a tee which was
off never printed, under the ring's lock, so none is lost or printed twice.
Gated by twlog_test (testResizeKeepsResident) and, end to end through main(),
by qxa.early_log.

**The file sink makes its directory, or says once that it cannot (QBX-419).**
`setFileSink()` is handed the config directory, which on a first run (or with
a fresh SMARAGD_CONFIG_DIR) does not exist until the first settings write. The
writer opened smaragd.log in it without creating it, so such a run wrote no
log at all and said nothing. Its open now creates the directory and every
missing parent first (`twMkpathUtf8`, twutf8path.h: std::filesystem through
u8path, so the name stays intact on Windows), and when the directory cannot
be made or the file cannot be opened it logs ONE warning in category "log"
(`log file: cannot ...`) per setFileSink(), into the ring where the console
and the log dock show it, instead of dropping the records silently. Gated by
twlog_test (testFileSinkCreatesItsDir) and, through a GUI start whose config
directory does not exist, by qxa.early_log's file pass.

How to test: `ctest -R 'exact_arithmetic|serialization_roundtrip|twfraction|timemap|twlog'`
(five executables under core/tests/, linking only tw_core). twlog_test covers
ring wraparound accounting, 8-thread seq density, category interning against
address reuse, the non-blocking path (deterministically, by holding the lock --
see invariant 5), and the immortality of the sink (invariant 6).

TwLog::SinkLockForTest is a TEST SEAM and nothing in the app or the engine may
construct one. Its holder may not log, and may not call firstSeq(), nextSeq() or
snapshot(): all of those take the mutex it is holding and std::mutex is not
recursive. droppedCount() is lock-free and is the one counter readable from
inside the guard.

Known debt: QtCore dependency (QString in twfraction.cpp tail); SAMPLE_NORM_*
are macros; DTOR_DEL macro survives for legacy call sites.
