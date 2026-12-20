// Gate for QBX-152 — SRenderAction reports the render's OUTCOME, not just
// whether a file was left behind.
//
// Since QBX-145 a write that fails mid-stream fails the RenderSession: FileSink
// keeps the first error, the render ends with lastSuccess() false and
// errorMessage() "Failed to write output file: <writer's reason>". The GUI saw
// that through the polling progress dialog; SRenderAction did not. It waited
// for isRenderingActive() to turn false and then checked only that the output
// file existed — and a writer that failed AFTER it opened its file leaves a
// partial file, so a `.qxa` <render> over a failed render reported success.
//
// What this pins, driving SRenderAction::apply() itself against a real
// SProject's root and a real RenderSession (the stub app context below starts
// the session exactly as SApplication::startRender does, minus the engine
// plumbing, and hands it out through SAppContext::renderSession()):
//
//   1. CONTROL: a render whose writer works is APPLIED and leaves its file.
//      Without it, an action that rejected every render would pass 2.
//   2. A WRITER THAT FAILS MID-STREAM is REJECTED, and the session's own
//      message reaches the log at warn level, where `assert-log` looks. The
//      file the failed render left behind EXISTS — asserted, because that is
//      exactly what made the old file-exists check report success, and a
//      fixture in which the file were missing would pass on the unfixed code.
//   3. A context that cannot hand out the session (renderSession() null) is
//      REJECTED, never read as success: no outcome is not a good outcome.
//   4. The file-exists check is still a SECOND guard: a render the session
//      calls successful but that wrote no file is rejected with its own line.
//
// Same shape as render_progress_dialog_test: a real SProject against a stub
// SAppContext, offscreen, no audio device.

#include "app/actions/srenderaction.h"
#include "app/model/sappcontext.h"
#include "app/model/sobject.h"
#include "app/model/sproject.h"
#include "app/objects/mixer/sstdmixer.h"

#include "tw/graph/tw303aenv.h"
#include "tw/graph/twcomponent.h"
#include "tw/render/render_session.h"
#include "tw/sinks/audio_file_writer.h"

#include <QApplication>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <atomic>
#include <cstdio>
#include <memory>
#include <string>

namespace {

int g_failures = 0;

void check( bool ok, const char *what )
{
    if( ok ) { std::printf( "ok   %s\n", what ); return; }
    std::printf( "FAIL %s\n", what );
    ++g_failures;
}

// ---------------------------------------------------------------------------
// Every warning, captured: the claim is about what a case's `assert-log` can
// see, and SRenderAction speaks through qWarning().
QMutex g_logMutex;
QStringList g_warnings;

void captureMessages( QtMsgType type, const QMessageLogContext &, const QString &msg )
{
    if( type == QtWarningMsg || type == QtCriticalMsg ) {
        QMutexLocker lock( &g_logMutex );
        g_warnings << msg;
    }
    std::fprintf( stderr, "%s\n", qPrintable( msg ) );
}

void clearWarnings()
{
    QMutexLocker lock( &g_logMutex );
    g_warnings.clear();
}

bool warned( const QString &text )
{
    QMutexLocker lock( &g_logMutex );
    for( const QString &w : g_warnings )
        if( w.contains( text ) ) return true;
    return false;
}

// ---------------------------------------------------------------------------
// The writers. Both wrap the REAL writer for the format, so the file on disk is
// a genuine one and only the named step misbehaves.

// open() and close() are the real writer's; write() passes the first `okWrites`
// calls through and fails every one after — a disk that fills up mid-render.
// The file is OPENED (it exists, with a header and the good blocks) before the
// first failure: that is the state the old check mistook for success.
class FailMidStreamWriter : public audio::AudioFileWriter {
public:
    FailMidStreamWriter( audio::AudioFormat fmt, int okWrites, std::atomic<int> *calls )
        : real_( audio::createAudioFileWriter( fmt ) ), okWrites_( okWrites ), calls_( calls ) {}
    bool open( const std::string &path, const audio::AudioFileConfig &cfg ) override
    {
        return real_ && real_->open( path, cfg );
    }
    bool write( const float *data, std::size_t frames ) override
    {
        const int n = ++*calls_;
        if( n > okWrites_ ) { err_ = "disk full (render_action_test)"; return false; }
        return real_->write( data, frames );
    }
    bool close() override { return real_->close(); }
    const char *errorMessage() const override
    {
        return err_.empty() ? real_->errorMessage() : err_.c_str();
    }
    void setQuality( int q ) override { real_->setQuality( q ); }

private:
    std::unique_ptr<audio::AudioFileWriter> real_;
    int okWrites_;
    std::atomic<int> *calls_;
    std::string err_;
};

// Succeeds at everything and writes NOTHING to disk: the render it serves
// reports success and leaves no file. Only the file-exists guard can see that.
class NoFileWriter : public audio::AudioFileWriter {
public:
    bool open( const std::string &, const audio::AudioFileConfig & ) override { return true; }
    bool write( const float *, std::size_t ) override { return true; }
    bool close() override { return true; }
    const char *errorMessage() const override { return ""; }
};

// ---------------------------------------------------------------------------
// The app context SRenderAction reaches through SAppContext::get(). startRender
// builds a FRESH RenderSession per render, as SApplication::startRender does
// ("always recreate"), installs this test's writer factory, and starts it on
// the project's root. renderSession() hands that session out — the seam
// SRenderAction reads the outcome through — unless `hideSession` is set.
class StubAppContext : public SAppContext {
public:
    enum class Writer { Real, FailMidStream, NoFile };

    SProject *getCurrentProject() const override { return project_; }
    tw303aEnvironment *get303aEnvironment() const override { return &env_; }
    void rewireSpeaker() override {}
    bool isSLinkSelected( SLink * ) const override { return false; }
    void setSelectionFromPaths( const QList<QList<int>> & ) override {}
    void addSelectionFromPaths( const QList<QList<int>> & ) override {}
    void removeSelectionFromPaths( const QList<QList<int>> & ) override {}
    void toggleSelectionFromPaths( const QList<QList<int>> & ) override {}
    QList<QList<int>> getCurrentSelectionPaths() const override { return {}; }
    QString testOutputDir() const override { return outputDir_; }
    bool ensureOutputDirExists() const override { return QDir().mkpath( outputDir_ ); }

    bool startRender( const audio::RenderParams &params, QString *error ) override
    {
        session_ = std::make_unique<audio::RenderSession>();
        const Writer w = writer;
        std::atomic<int> *calls = &writeCalls;
        const int okWrites = this->okWrites;
        if( w == Writer::FailMidStream ) {
            session_->setWriterFactory( [calls, okWrites]( audio::AudioFormat fmt ) {
                return std::unique_ptr<audio::AudioFileWriter>(
                    new FailMidStreamWriter( fmt, okWrites, calls ) );
            } );
        } else if( w == Writer::NoFile ) {
            session_->setWriterFactory( []( audio::AudioFormat ) {
                return std::unique_ptr<audio::AudioFileWriter>( new NoFileWriter );
            } );
        }
        SObject *root = project_ ? project_->masterRoot() : nullptr;
        std::shared_ptr<twComponent> comp = root ? root->getRootComponent() : nullptr;
        if( !session_->start( comp, params, 48000 ) ) {
            if( error ) *error = QString::fromUtf8( session_->errorMessage() );
            return false;
        }
        return true;
    }
    bool isRenderingActive() const override { return session_ && session_->isRunning(); }
    audio::RenderSession *renderSession() const override
    {
        return hideSession ? nullptr : session_.get();
    }
    void setPlaybackRunning( bool ) override {}
    offset_t getGlobalLocatorPos() const override { return 0; }

    void setProject( SProject *p ) { project_ = p; }
    void setOutputDir( const QString &d ) { outputDir_ = d; }

    Writer writer = Writer::Real;
    int okWrites = 1;
    bool hideSession = false;
    std::atomic<int> writeCalls{ 0 };

private:
    mutable tw303aEnvironment env_;
    SProject *project_ = nullptr;
    QString outputDir_;
    std::unique_ptr<audio::RenderSession> session_;
};

// A <render> element as a case would write it. durationSec bounds the render:
// an empty project's own duration is not what this test is about.
bool applyRender( SProject *project, const QString &filename )
{
    QDomDocument doc;
    QDomElement elem = doc.createElement( QStringLiteral("render") );
    elem.setAttribute( QStringLiteral("filename"), filename );
    elem.setAttribute( QStringLiteral("format"), QStringLiteral("wav") );
    elem.setAttribute( QStringLiteral("durationSec"), QStringLiteral("1.0") );
    SRenderAction action;
    if( !action.readXml( elem, 1 ) ) {
        std::printf( "     readXml refused the <render> element\n" );
        return false;
    }
    const SApplyResult r = action.apply( project );
    delete r.inverse;
    return r.applied;
}

void testControl( StubAppContext &ctx, SProject *project, const QString &dir )
{
    std::printf( "\n-- 1. control: a working writer\n" );
    ctx.writer = StubAppContext::Writer::Real;
    ctx.hideSession = false;
    clearWarnings();
    const bool applied = applyRender( project, QStringLiteral("ok.wav") );
    check( applied, "a render whose writer works is APPLIED" );
    check( QFileInfo::exists( QDir( dir ).filePath( QStringLiteral("ok.wav") ) ),
           "...and its file exists" );
    check( !warned( QStringLiteral("SRenderAction: render failed") ),
           "...and logs no render failure" );
}

void testFailMidStream( StubAppContext &ctx, SProject *project, const QString &dir )
{
    std::printf( "\n-- 2. the writer fails mid-stream\n" );
    ctx.writer = StubAppContext::Writer::FailMidStream;
    ctx.okWrites = 1;
    ctx.writeCalls = 0;
    ctx.hideSession = false;
    clearWarnings();
    const bool applied = applyRender( project, QStringLiteral("fail.wav") );

    // The fixture is what it claims: writes succeeded, then one failed, and
    // the partial file is on disk. Without these the rejection below could be
    // a render that never wrote, or a missing file the old check also caught.
    const int calls = ctx.writeCalls.load();
    std::printf( "     writer saw %d write call(s), the first %d passed\n",
                 calls, ctx.okWrites );
    check( calls > ctx.okWrites,
           "fixture: the writer FAILED after accepting a write (mid-stream)" );
    const QString path = QDir( dir ).filePath( QStringLiteral("fail.wav") );
    check( QFileInfo::exists( path ) && QFileInfo( path ).size() > 0,
           "fixture: the failed render LEFT A FILE (what fooled the old check)" );

    check( !applied, "a render whose writer fails mid-stream is REJECTED" );
    check( warned( QStringLiteral("SRenderAction: render failed: "
                                  "Failed to write output file: "
                                  "disk full (render_action_test)") ),
           "...and the session's message is logged at warn level" );
}

void testNoSession( StubAppContext &ctx, SProject *project )
{
    std::printf( "\n-- 3. a context that cannot report the outcome\n" );
    ctx.writer = StubAppContext::Writer::Real;
    ctx.hideSession = true;
    clearWarnings();
    const bool applied = applyRender( project, QStringLiteral("nosession.wav") );
    ctx.hideSession = false;
    check( !applied, "a render with no session to read the outcome from is REJECTED" );
    check( warned( QStringLiteral("SRenderAction: no render session") ),
           "...and says so" );
}

void testNoFile( StubAppContext &ctx, SProject *project )
{
    std::printf( "\n-- 4. a 'successful' render that wrote no file\n" );
    ctx.writer = StubAppContext::Writer::NoFile;
    ctx.hideSession = false;
    clearWarnings();
    const bool applied = applyRender( project, QStringLiteral("nofile.wav") );
    check( !applied, "a render that left no file is REJECTED (the second guard)" );
    check( warned( QStringLiteral("SRenderAction: no output file was produced") ),
           "...with the missing-file line" );
    check( !warned( QStringLiteral("SRenderAction: render failed") ),
           "...and not as a render failure (the session reported success)" );
}

}  // namespace

// This test's main(): run as `smaragd --unit-test render_action_test` (QBX-471),
// registered by smaragd_unit_test() in main/CMakeLists.txt.
int smaragdUnitTest_render_action_test( int argc, char **argv )
{
    qInstallMessageHandler( captureMessages );
    QApplication app( argc, argv );

    StubAppContext ctx;
    SAppContext::setInstance( &ctx );

    QTemporaryDir tmp;
    check( tmp.isValid(), "a temp directory for the renders" );
    ctx.setOutputDir( tmp.path() );

    {
        // The root a new project gets (SActionRunner, SMainWindow::newProject):
        // an empty SStdMixer, owned by the project.
        std::unique_ptr<SProject> project( new SProject );
        project->setRootComponent( new SStdMixer( project.get() ) );
        ctx.setProject( project.get() );
        SObject *rootObj = project->masterRoot();
        check( rootObj && rootObj->getRootComponent() != nullptr,
               "the project's root mixer has a component" );
        if( rootObj && rootObj->getRootComponent() ) {
            testControl( ctx, project.get(), tmp.path() );
            testFailMidStream( ctx, project.get(), tmp.path() );
            testNoSession( ctx, project.get() );
            testNoFile( ctx, project.get() );
        }
        ctx.setProject( nullptr );
    }

    if( g_failures ) {
        std::printf( "\n%d check(s) FAILED\n", g_failures );
        return 1;
    }
    std::printf( "\nall checks passed\n" );
    return 0;
}
