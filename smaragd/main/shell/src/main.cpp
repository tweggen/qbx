
#include <qapplication.h>
#include <QFontDatabase>
#include <QFont>
#include <QCommandLineParser>
#include <QEvent>
#include <QSettings>
#include <QTimer>
#include "smaragd_version.h"
#include "app/shell/sapplication.h"
#include "app/shell/smainwindow.h"
#include "app/model/sobject.h"
#include "app/testkit/sactionscript.h"
#include "app/testkit/sactionrunner.h"
#include "app/actions/sactionregistry.h"
#include "app/shell/ssettings.h"
#include "app/servicesui/soptions.h"
#include "app/theme/stheme.h"
#include "tw/core/twlog.h"
#include "tw/plugins/twplugindescriptor.h"
#include "sunittests.h"
#include <iostream>
#include <cstdlib>
#include <cstring>
#ifdef Q_OS_MACOS
#include <ApplicationServices/ApplicationServices.h>   // TransformProcessType
#endif

// Route Qt's qDebug/qInfo/qWarning/qCritical/qFatal into the TwLog sink.
//
// This is not merely re-plumbing. Qt's DEFAULT handler on Windows/MinGW writes
// to the Windows debug channel, not stderr, which is why these messages never
// reached a redirected log while the engine's syslog() output did — a defect
// recorded twice in plan/STATE.md, most recently as "qWarning() output is
// invisible in this Windows/MinGW build, so action-level diagnostics do not
// reach the test log". Installing this handler replaces that default outright,
// so every Qt message now leaves through the same file descriptor as the rest.
static void smaragdMessageHandler( QtMsgType type,
                                   const QMessageLogContext &ctx,
                                   const QString &msg )
{
    tw::LogLevel level;
    switch( type ) {
        case QtDebugMsg:    level = tw::LogLevel::Debug; break;
        case QtInfoMsg:     level = tw::LogLevel::Info;  break;
        case QtWarningMsg:  level = tw::LogLevel::Warn;  break;
        case QtCriticalMsg:
        case QtFatalMsg:
        default:            level = tw::LogLevel::Error; break;
    }

    // Qt's category is "default" for a bare qDebug(); prefix ours so the dock's
    // category filter separates Qt traffic from the engine's module categories.
    const char *cat = "qt";
    QByteArray catBuf;
    if( ctx.category && *ctx.category && qstrcmp( ctx.category, "default" ) != 0 ) {
        catBuf = QByteArray( "qt." ) + ctx.category;
        cat = catBuf.constData();
    }

    tw::TwLog::instance().logStr( level, cat, ctx.file, ctx.line,
                                  msg.toStdString() );

    // qFatal() must still abort — but not before the record reaches the file.
    if( type == QtFatalMsg ) {
        tw::TwLog::instance().shutdown();
        abort();
    }
}

// Parse a level name; returns false if `s` names no level.
static bool parseLogLevel( const QString &s, tw::LogLevel &out )
{
    const QString v = s.trimmed().toLower();
    if( v == "error" || v == "err" )  { out = tw::LogLevel::Error; return true; }
    if( v == "warn"  || v == "warning" ) { out = tw::LogLevel::Warn; return true; }
    if( v == "info" )                 { out = tw::LogLevel::Info;  return true; }
    if( v == "debug" )                { out = tw::LogLevel::Debug; return true; }
    if( v == "trace" )                { out = tw::LogLevel::Trace; return true; }
    return false;
}

// Orderly process teardown, run on EVERY way out of main -- including the
// std::exit() a --test-case run leaves through, where no stack object is
// destroyed and no destructor of ours runs at all.
//
// Order matters in one direction only: every thread that can still LOG must be
// gone before we stop reading records. It is no longer a CORRECTNESS
// requirement (the sink is immortal now, see twlog.cc), which is the point --
// this is the house "orderly runner teardown" pattern from the M2 sidecar-store
// fix, not a latch that a different ordering could break.
//
// What used to happen without it: a --test-case run with a COLD plugin cache
// exited while the startup plugin scan was still walking the machine's
// installed modules. Static destruction destroyed the log sink first, the scan
// thread's next TW_LOG locked a DESTROYED mutex, the resulting std::system_error
// escaped the scan lambda, std::terminate -> abort() blocked against the main
// thread waiting in ~twPluginRegistry, and the process hung forever after having
// printed PASS (plan/STATE.md 2026-08-16).
static void smaragdOrderlyShutdown()
{
    // Drain any WA_DeleteOnClose widget's posted deleteLater() BEFORE the
    // platform teardown that follows -- fixed 2026-08-23, found chasing a
    // SECOND SIGSEGV uncovered while fixing SPluginSlot::slotDestroying()
    // (spluginslot.h): once an editor closes correctly during project
    // teardown its QDialog::close() POSTS a deferred delete rather than
    // running it, and --test-case leaves through std::exit() with no event
    // loop pump in between. That deferred ~QWidget()/~QWindow() then ran from
    // an atexit hook AFTER the platform integration had already torn down --
    // reproduced with a three-line script (open a native editor, never close
    // it). Draining it here, with QApplication still fully alive, is what
    // makes the destruction happen at a point where it is safe.
    //
    // QBX-306 widened it from DeferredDelete only to ALL posted events, then
    // DeferredDelete, repeated (bounded) until nothing is left: a model
    // object's death is now a QUEUED re-checking functor, not a deleteLater()
    // (Qt 6.11's is once-only, and a revalidator worker may not call it
    // without Qt adopting it), and a DeferredDelete flush alone leaves that
    // functor -- and the object -- pending. What the
    // wider flush can still run here: everything is alive at this point
    // (QApplication, the main window, the project, the speaker and the scan
    // thread), so a queued slot delivered now meets the same objects the
    // runner's own processEvents() pump would have; nothing has been torn down
    // yet. See the model CONTRACT, invariant 8a.
    SObject::drainPendingDeletes();
    audio::pluginRegistry().stopScan();
    tw::TwLog::instance().shutdown();
}

// Plan 50 M5: the same one-line marker every Nassau plugin bundle carries, so
// that `strings` on any artifact in the product answers "which build is this?"
// the same way -- for an app that arrived without a build tree or a terminal.
//
// EXTERNAL LINKAGE and `used` on purpose: a file-scope const array nothing
// references is exactly what a Release build is entitled to discard. Verified
// with `strings` on the built bundle, not assumed.
extern "C" {
__attribute__((used)) const char smaragd_nassau_stamp[] = SMARAGD_STAMP;
}

// `--unit-test <name> [args...]` runs one of the C++ unit tests compiled into
// this binary (QBX-471) and returns its exit code; `--unit-test --list` prints
// their names, one per line. ctest runs each as its own process, under the name
// it always had.
//
// Called as the FIRST thing in main(), before the message handler, the log
// console, SMARAGD_CONFIG_DIR, test mode or SApplication: each test used to be
// its own executable whose main() set up exactly what it needed (its own
// QApplication, QCoreApplication or none at all), and it must meet the same
// bare process here. In particular nothing here constructs a Q*Application, so
// a test that builds its own never meets a second one. argv is handed over
// unchanged rather than shifted: on Windows QCoreApplication::arguments()
// re-reads the real (UTF-16) command line only while argc/argv match it.
//
// Only argv[1] is looked at, so `--unit-test` anywhere else on a normal command
// line means nothing. Windows: with the default console subsystem
// (SMARAGD_WIN_CONSOLE=ON, the same thing --test-case's TAP output relies on)
// stdout and the exit code reach ctest as they did from a test executable.
static int smaragdRunUnitTest( int argc, char *argv[] )
{
    const char *name = argc >= 3 ? argv[2] : nullptr;
    if( !name || !*name ) {
        std::cerr << "--unit-test: no test named; usage: --unit-test <name> [args...]"
                     " or --unit-test --list\n";
        return 2;
    }
    if( std::strcmp( name, "--list" ) == 0 ) {
        for( const SUnitTest *t = kSUnitTests; t->name; ++t )
            std::cout << t->name << '\n';
        return 0;
    }
    for( const SUnitTest *t = kSUnitTests; t->name; ++t ) {
        if( std::strcmp( name, t->name ) == 0 )
            return t->run( argc, argv );
    }
    std::cerr << "--unit-test: no unit test named '" << name
              << "' is compiled into this binary (--unit-test --list names them)\n";
    return 2;
}

int main( int argc, char *argv[] )
{
    if( argc >= 2 && std::strcmp( argv[1], "--unit-test" ) == 0 )
        return smaragdRunUnitTest( argc, argv );

    // The log sink comes up FIRST, before QApplication, so nothing in startup is
    // lost. The ring and the console tee are live immediately; the rotating file
    // is attached further down, once the config directory is known.
    qInstallMessageHandler( smaragdMessageHandler );
    tw::TwLog::nameThread( "gui" );
    tw::TwLog::instance().setConsole( SMARAGD_LOG_CONSOLE_DEFAULT ? true : false );

    // SMARAGD_CONFIG_DIR=<dir> MOVES THE PER-USER CONFIG (QBX-194): smaragd.ini
    // and everything SSettings::configDir() roots -- the plugin scan cache, the
    // media cache -- live under <dir>/<organisation>/ instead of the platform's
    // user config location. It is how the suite keeps a test from ever reading
    // or writing the developer's real settings: smaragd/CMakeLists.txt gives
    // EVERY qxa case its own directory, so no case can see what another wrote.
    // XDG_CONFIG_HOME does the same on Linux and macOS but not on Windows, where
    // QSettings asks the shell for AppData and no environment variable reaches
    // it; QSettings::setPath() is the one lever every platform honours.
    //
    // FIRST, before anything can construct SSettings: setPath() only reaches
    // QSettings objects created after it, and SSettings is a lazy singleton
    // whose first caller is further down this function.
    if( const QByteArray dir = qgetenv( "SMARAGD_CONFIG_DIR" ); !dir.isEmpty() )
        QSettings::setPath( QSettings::IniFormat, QSettings::UserScope,
                            QString::fromLocal8Bit( dir ) );

    // Detect headless test mode BEFORE QApplication is constructed. This has to
    // happen here and not one line later: the platform integration is built by
    // the QApplication constructor, and on macOS that is precisely where the
    // process is promoted to a foreground app (see below).
    bool headlessMode = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--test-case") == 0) {
            headlessMode = true;
            break;
        }
    }

    if (headlessMode) {
        // A headless case gets the CAPTURE backend by default: it pumps the
        // render callback on a real-time paced clock and keeps every frame, so
        // playback is observable (dump-playback-capture) instead of merely
        // "started". The platform backend is the wrong default here twice over —
        // a ctest run would open the real output device ~90 times and make noise
        // on the developer's machine, and its callback timing is at the mercy of
        // whatever else is playing.
        //
        // This must be set BEFORE SApplication is constructed: the speaker (and
        // with it the backend) is minted in that constructor, and createAudioBackend()
        // reads the variable exactly once, there.
        //
        // Only when unset — an explicit SMARAGD_AUDIO_BACKEND always wins, which
        // is how a case can still be run against the real device by hand.
        if (qEnvironmentVariableIsEmpty("SMARAGD_AUDIO_BACKEND"))
            qputenv("SMARAGD_AUDIO_BACKEND", "capture");

        // ... and the CAPTURE MIDI ports, for the same three reasons plus one
        // (proposal 37 D6, P7b): it records {hostTimeNs, port, bytes} in memory
        // so assert-midi-out has something to read; it keeps a headless suite
        // from opening - and sending notes at - whatever synth the developer
        // has plugged in; and it reports supportsTimestamps() == false ON
        // PURPOSE, so the recorded instant is when the message reached the
        // wire rather than when it was handed to a driver. The measurement is
        // then made against the AUDIO capture backend's independent block log,
        // never against the pump under test.
        //
        // Unlike the audio variable this one is read at every
        // createMidiOutput() call rather than once, so it does not have to be
        // set before SApplication - but it is set here anyway, next to its
        // sibling, so the two defaults are one paragraph rather than two.
        // Only when unset: an explicit SMARAGD_MIDI_BACKEND always wins.
        if (qEnvironmentVariableIsEmpty("SMARAGD_MIDI_BACKEND"))
            qputenv("SMARAGD_MIDI_BACKEND", "capture");

        // ... and the NULL audio INPUT (proposal 21 L0, design D9). Same three
        // reasons as its two siblings: a headless suite must not open the
        // developer's microphone ~90 times, what a real input device delivers
        // is whatever is in the room and therefore not assertable, and the
        // default must be overridable — a monitoring or recording case sets
        // SMARAGD_AUDIO_INPUT_BACKEND=file:<wav> and gets a device that
        // replays known audio on a paced clock.
        //
        // This changes nothing about the suite as it stands: no qxa case
        // records audio (there is no record verb yet), so nothing opened an
        // input device in the first place. It is set now so that the moment one
        // does, it does not reach hardware by accident.
        // Only when unset: an explicit SMARAGD_AUDIO_INPUT_BACKEND always wins.
        if (qEnvironmentVariableIsEmpty("SMARAGD_AUDIO_INPUT_BACKEND"))
            qputenv("SMARAGD_AUDIO_INPUT_BACKEND", "null");

        // ... and the DEVICE IDS, one rung up (QBX-329): what the developer
        // happens to have selected in Options must not decide what the suite
        // measures. Forcing the backends was not enough, because a device id
        // is also a settings KEY -- `audio/recordingOffsetMs/<device>` is
        // keyed on the input id, and the recorder falls back to the setting.
        // SSettings answers "default" in test mode and writes nothing, so the
        // developer's own selection survives. Gated by
        // record_input_device_test_mode.qxa.
        SSettings::setTestMode(true);

#ifdef Q_OS_LINUX
        // Same intent as the previous argv rewrite, minus the undefined
        // behaviour: that version built `new char*[argc + 2]`, filled every slot
        // and never wrote the argv[argc] == nullptr terminator the C standard
        // requires (it also leaked the array, and handed a heap array to a
        // QApplication that keeps the reference for the process lifetime).
        // qputenv reaches the platform selection the same way with none of that.
        //
        // The old code skipped itself when `-platform` appeared in argv; the env
        // var needs no such check, because an explicit `-platform` on the command
        // line outranks QT_QPA_PLATFORM in Qt's own resolution order. So an
        // operator override still wins, and it wins without us parsing for it.
        if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
            qputenv("QT_QPA_PLATFORM", "offscreen");
#endif
    }

    SApplication app( argc, argv );

#ifdef Q_OS_MACOS
    // Do not take over the desktop for a non-interactive run.
    //
    // Test mode never show()s a window (see the `!testMode && runMode` guard
    // below), yet a ctest run still puts a Smaragd tile in the Dock 106 times
    // and can pull the frontmost application away. The window is not the
    // culprit, which is why every window-level remedy is a no-op here
    // (Qt::WA_ShowWithoutActivating, Qt::WindowDoesNotAcceptFocus,
    // showMinimized(), never calling show()): they all describe a window, and
    // the process is promoted to a foreground app before one exists.
    //
    // Demote it back. This must run AFTER the QApplication constructor: that is
    // where the platform integration promotes the process, so anything set
    // earlier is simply overwritten.
    //
    // MEASURED, not assumed. Two things that look like the fix are not:
    //   - QT_MAC_DISABLE_FOREGROUND_APPLICATION_TRANSFORM=1, Qt's own gate on
    //     the promotion, changes nothing here -- sampling `background only` of
    //     the running process gives foreground=14/14 with the variable set and
    //     with it unset. For a BUNDLED .app, LaunchServices decides foreground
    //     status from the Info.plist, and Qt's gate never gets the last word.
    //   - LSUIElement / LSBackgroundOnly in the Info.plist would work, but a
    //     plist cannot be conditional: it would make the SHIPPED app dock-less.
    //
    // TransformProcessType is the one lever that is both effective and runtime,
    // so it can be applied only when --test-case is present. It is deprecated
    // but not removed, and it can only demote -- a process already promoted may
    // therefore flash in the Dock briefly before this runs.
    if (headlessMode) {
        ProcessSerialNumber psn = { 0, kCurrentProcess };
        TransformProcessType( &psn, kProcessTransformToUIElementApplication );
    }
#endif

    // Command-line parsing (Phase 1+: --run-actions, Phase 2+: --test-case, --list-actions)
    QCommandLineParser parser;
    // Plan 50 M5: --version prints what SApplication set, which leads with the
    // SUITE version (D5). This is the machine-readable surface the suite's
    // ci/stamp-check.sh uses, so "which build is this?" has an answer that does
    // not require opening a GUI.
    parser.addVersionOption();
    parser.addOption({"run-actions", "Execute an action script and keep the window open.", "file"});
    parser.addOption({"test-case", "Run an action script as a headless test (exit 0 on pass, 1 on fail).", "file"});
    parser.addOption({"list-actions", "List known action verbs and exit."});
    parser.addOption(QCommandLineOption(
        {"test-output-dir", "o"},
        "Directory for test artifacts (screenshots, renders, etc.).",
        "path"
    ));
    parser.addOption({"log-console",    "Tee the log to stderr."});
    parser.addOption({"no-log-console", "Do not tee the log to stderr."});
    parser.addOption({"log-level",
        "Log threshold: error, warn, info, debug, trace.", "level"});
    parser.process(app);

    // Resolve the log configuration, last wins:
    //   compile default -> persisted option -> environment -> command line.
    // The compile default was already applied above so that startup logging had
    // somewhere to go; from here the user's preferences take over.
    {
        tw::TwLog &log = tw::TwLog::instance();
        SSettings &settings = SSettings::instance();

        bool wantConsole =
            settings.value( SOpt::LogConsole, SOpt::def( SOpt::LogConsole ) ).toBool();

        tw::LogLevel level = tw::LogLevel::Debug;
        parseLogLevel( settings.value( SOpt::LogLevel,
                                       SOpt::def( SOpt::LogLevel ) ).toString(), level );

        if( const char *env = std::getenv( "SMARAGD_LOG_CONSOLE" ) )
            wantConsole = ( env[0] == '1' || env[0] == 'y' || env[0] == 'Y' ||
                            env[0] == 't' || env[0] == 'T' );
        if( const char *env = std::getenv( "SMARAGD_LOG_LEVEL" ) )
            parseLogLevel( QString::fromUtf8( env ), level );

        if( parser.isSet( "log-console" ) )    wantConsole = true;
        if( parser.isSet( "no-log-console" ) ) wantConsole = false;
        if( parser.isSet( "log-level" ) ) {
            if( !parseLogLevel( parser.value( "log-level" ), level ) ) {
                std::cerr << "Unknown --log-level '"
                          << parser.value( "log-level" ).toStdString()
                          << "'; expected error|warn|info|debug|trace\n";
                return 2;
            }
        }

        const int cap = settings.value( SOpt::LogCapacity,
                                        SOpt::def( SOpt::LogCapacity ) ).toInt();
        size_t wantCapacity = cap > 0 ? (size_t)cap : 200000;
        // A --test-case run gets a bigger ring. assert-log reads this ring,
        // and a case that renders for a minute can emit far more records
        // afterwards than the line it is asserting about — an eviction would
        // turn a real assertion into a silent false failure. Nothing is
        // pre-reserved per slot (twlog.cc), so the cost is proportional to
        // what actually gets logged.
        if( parser.isSet( "test-case" ) && wantCapacity < 1000000 ) {
            wantCapacity = 1000000;
        }
        // The ring has been collecting since before QApplication, and the
        // SApplication constructor above has logged into it: the vault, the
        // plugin registry's "no plugin probe executable". The user's log
        // options live in SSettings, so they can only be applied now, and
        // each of the three steps below keeps those records
        // (QBX-405): setCapacity keeps the newest that fit instead of
        // clearing, the level is set BEFORE the console so the replay honours
        // it, and a console turned on here first replays what it missed.
        log.setCapacity( wantCapacity );
        log.setMinLevel( level );
        log.setConsole( wantConsole, /*replayResident*/ true );

        // Phase two of init: setFileSink starts from the oldest resident
        // record, so everything logged before this point still reaches the
        // file.
        //
        // Headless test runs deliberately get NO file sink. The suite is 38
        // cases that would all append to the one smaragd.log in the user's
        // config directory — polluting it, and racing each other over the file
        // and its rotation the moment anyone runs `ctest -j`. Test diagnostics
        // belong on the console, which --log-console still provides.
        const bool headlessTest = parser.isSet( "test-case" );
        if( !headlessTest &&
            settings.value( SOpt::LogToFile, SOpt::def( SOpt::LogToFile ) ).toBool() )
            log.setFileSink( settings.configDir().toStdString(),
                             8u * 1024u * 1024u, 3 );

        TW_LOGI( "ui.shell", "%s starting; log level=%s console=%d dir=%s",
                 SMARAGD_PRODUCT_NAME,
                 tw::TwLog::levelName( level ), (int)wantConsole,
                 settings.configDir().toUtf8().constData() );
    }

    // --list-actions: output and exit before window creation
    if (parser.isSet("list-actions")) {
        QStringList names = SActionRegistry::instance().knownNames();
        names.sort();
        for (const QString &name : names) {
            std::cout << name.toStdString() << "\n";
        }
        smaragdOrderlyShutdown();
        return 0;
    }

    // Default UI font: the bundled FreeSans (embedded via resources/fonts.qrc),
    // rendered antialiased. If the font was not bundled into this build the
    // family stays the platform default; antialiasing is requested either way.
    {
        int fid = QFontDatabase::addApplicationFont(
            QStringLiteral( ":/fonts/FreeSans.ttf" ) );
        QFont uiFont = QApplication::font();
        if( fid != -1 ) {
            const QStringList fams = QFontDatabase::applicationFontFamilies( fid );
            if( !fams.isEmpty() ) uiFont.setFamily( fams.first() );
        }
        uiFont.setStyleStrategy( QFont::PreferAntialias );
        QApplication::setFont( uiFont );
    }

    // Widget style. AFTER the font (both are application-wide presentation and
    // belong together) and BEFORE the first widget: QApplication::setStyle()
    // re-polishes everything already built, and a widget polished by two styles
    // can keep the first one's palette. SMainWindow is constructed further down.
    //
    // The default under --test-case is "system", i.e. nothing is installed --
    // see STheme::resolve(), which owns that decision because it is the only
    // place that knows the run is headless. SMARAGD_UI_THEME overrides it, so a
    // future theme case can still ask for the real style explicitly.
    STheme::apply( app,
                   STheme::resolve(
                       SSettings::instance().value( SOpt::UiTheme,
                                                    SOpt::def( SOpt::UiTheme ) ).toString(),
                       parser.isSet( "test-case" ) ) );

    // Set test output directory if provided
    QString outputDir = parser.value("test-output-dir");
    if (outputDir.isEmpty()) {
        // Try environment variable fallback
        const char *envPath = std::getenv("SMARAGD_TEST_OUTPUT_DIR");
        if (envPath) {
            outputDir = QString::fromUtf8(envPath);
        }
    }
    if (!outputDir.isEmpty()) {
        app.setTestOutputDir(outputDir);
        if (!app.ensureOutputDirExists()) {
            std::cerr << "Warning: Failed to create output directory: " << outputDir.toStdString() << "\n";
            std::cerr.flush();
        }
    }

    // Determine test mode vs interactive mode
    bool testMode = parser.isSet("test-case");
    bool runMode = parser.isSet("run-actions");
    QString scriptPath = testMode ? parser.value("test-case") : parser.value("run-actions");

    // Before any window exists: the ONLY consumer today is
    // SApplication::notifyAudioOutputUnavailable(), which must never pop a
    // modal dialog under --test-case (nobody can dismiss it — the qoffscreen
    // failure mode again, a whole CTest timeout burned at ~0 s of CPU).
    app.setTestCaseMode( testMode );

    // Create main window (only shown in interactive mode)
    SMainWindow *win = new SMainWindow();
    if (!testMode && runMode) {
        // Script-driven interactive session: deterministic default window,
        // no per-user layout restore.
        win->move( 100, 100 );
        win->resize( 800, 600 );
        win->showMaximized();
    }

    // Execute action script if --run-actions or --test-case was provided
    if (runMode || testMode) {
        SActionScript script;
        if (script.readFile(scriptPath)) {
            SActionRunner runner;
            // --test-case tears the project down the instant the script ends
            // (proposal 27 M2, still load-bearing there); --run-actions is
            // documented to "keep the window open", so it must not — see
            // SActionRunner::run()'s teardownProject doc comment.
            SActionRunner::Result result = runner.run(script, app, /*teardownProject=*/testMode);

            if (!testMode) {
                // Bind the kept project into THIS window (central widget,
                // docks, title) — SActionRunner built it straight on
                // SApplication, never through fileNew()/openProjectFile(), so
                // without this the window would sit empty forever even though
                // app.getCurrentProject() holds a live, fully built project.
                win->adoptCurrentProject();
            }

            // Output results
            if (testMode) {
                // TAP-style output for test mode
                std::cout << (result.passed ? "PASS" : "FAIL") << " - " << scriptPath.toStdString() << "\n";
                if (!result.passed) {
                    std::cout << "# Actions applied: " << result.actionsApplied << "\n";
                    std::cout << "# Actions rejected: " << result.actionsRejected << "\n";
                    std::cout << "# Assertions failed: " << result.assertionsFailed << "\n";
                    if (!result.failures.isEmpty()) {
                        std::cout << "# Failures:\n";
                        for (const QString &failure : result.failures) {
                            std::cout << "#   - " << failure.toStdString() << "\n";
                        }
                    }
                }
                if (!result.artifacts.isEmpty()) {
                    std::cout << "# Artifacts:\n";
                    for (const QString &artifact : result.artifacts) {
                        std::cout << "#   - " << artifact.toStdString() << "\n";
                    }
                }
            } else {
                // Verbose output for run mode
                std::cout << "Script executed: " << (result.passed ? "PASS" : "FAIL") << "\n";
                std::cout << "  Actions applied: " << result.actionsApplied << "\n";
                std::cout << "  Actions rejected: " << result.actionsRejected << "\n";
                std::cout << "  Assertions failed: " << result.assertionsFailed << "\n";
                if (!result.failures.isEmpty()) {
                    std::cout << "  Failures:\n";
                    for (const QString &failure : result.failures) {
                        std::cout << "    - " << failure.toStdString() << "\n";
                    }
                }
                if (!result.artifacts.isEmpty()) {
                    std::cout << "  Artifacts:\n";
                    for (const QString &artifact : result.artifacts) {
                        std::cout << "    - " << artifact.toStdString() << "\n";
                    }
                }
            }
            std::cout.flush();
            std::cerr.flush();

            // Exit immediately in test mode -- but not before the orderly
            // teardown: std::exit() destroys no stack object, so this call
            // is the ONLY thing that stops the plugin scan thread and
            // flushes the log before static destruction begins.
            if (testMode) {
                smaragdOrderlyShutdown();
                std::exit(result.passed ? 0 : 1);
            }
        } else {
            std::cerr << "Failed to load script: " << script.error().toStdString() << "\n";
            std::cerr.flush();
            if (testMode) {
                smaragdOrderlyShutdown();
                std::exit(1);
            }
        }
    } else {
        // Interactive startup. Order matters and must not be changed casually:
        //
        //   1. openMostRecent()      — creates the project and with it the
        //                              central widget (the mixer view).
        //   2. restoreWindowLayout() — QMainWindow::restoreGeometry/restoreState.
        //                              Restoring earlier (without the central
        //                              widget, or before the final show) lands in
        //                              a Qt edge case: a geometry saved maximized
        //                              recreates the window directly maximized,
        //                              no resize transition is delivered, and the
        //                              restored dock/toolbar layout stays frozen
        //                              at the tiny pre-show size — all widgets
        //                              crammed overlapping into the top-left
        //                              corner.
        //   3. show()                — honors the maximized flag restoreGeometry
        //                              put on the window.
        //
        // First run (nothing saved yet): default placement, maximized.
        win->openMostRecent();
        if( win->restoreWindowLayout() ) {
            win->show();
        } else {
            win->move( 100, 100 );
            win->resize( 800, 600 );
            win->showMaximized();
            // Once the window has its maximized size, which on Windows is
            // only after the show has gone through the event loop.
            QTimer::singleShot( 0, win, [win] { win->applyDefaultDockWidths(); } );
        }

        // The audio-interface-unavailable check (see SMainWindow::
        // checkAudioOutputAtStartup and SApplication::
        // notifyAudioOutputUnavailable). Interactive-only BY PLACEMENT: this
        // line is unreachable from the runMode/testMode branch above, which
        // is what keeps a headless --test-case or a scripted --run-actions
        // session from ever seeing the dialog it can trigger — belt and
        // suspenders with SApplication::isTestCaseMode()'s own guard. After
        // the window is shown, so the probe's dialog (if any) appears on top
        // of a visible workspace rather than before anything is on screen.
        win->checkAudioOutputAtStartup();
    }

    app.exec();

    // Stop the plugin scan thread and flush the log's file writer before the
    // process tears down.
    TW_LOGI( "ui.shell", "%s exiting", SMARAGD_PRODUCT_NAME );
    smaragdOrderlyShutdown();
    return 0;
}
