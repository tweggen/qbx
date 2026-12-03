// Gate for QBX-153 -- when the render dialog offers MP3, and what it says when
// it does not.
//
// Since QBX-145 (#236) SRenderDialog enables its MP3 option only when
// audio::mp3ExportAvailable( project rate, project channels, &reason ) says
// yes, and otherwise greys it out with the probe's reason as the tooltip. The
// render neither resamples nor folds channels, and the dialog deliberately does
// NOT offer to fold a wide project to stereo (proposal 36 B8 decision 3,
// servicesui/CONTRACT.md inv. 2a). A regression either greys MP3 out for
// everyone or offers it for a project the writer then refuses at render time.
//
// What this pins, against a real SProject with an SStdMixer root, one dialog
// per project (the MP3 radio is found by its object name, "formatMp3"):
//
//   a. 48 kHz stereo, 44.1 kHz mono, and no project at all (the dialog's own
//      48 kHz / 2 fallback): MP3 ENABLED, no tooltip, and choosing it gives
//      RenderParams{ format MP3 } and an .mp3 output path.
//   b. 6 channels at 48 kHz: DISABLED, the tooltip names the channel limit,
//      and the channel count still comes from the project (no fold offered).
//   c. 96 kHz and 88.2 kHz stereo: DISABLED, the tooltip names the rate.
//   d. A disabled MP3 cannot be chosen: clicking it leaves WAV checked and the
//      render params on WAV.
//
// The "MP3 selected, then the project becomes unsupported" path does not exist
// in this dialog: the project is fixed at construction, the probe runs once in
// createFormatGroup(), and the dialog is modal, so nothing can change the
// project under an open dialog. Case d is what the dialog does instead.
//
// A box whose libsndfile has no MPEG encoder answers "no" for every project.
// There, an "enabled" case asserts the dialog is DISABLED with the probe's own
// reason in the tooltip (the ticket's fallback); Linux CI has the encoder
// (libsndfile1), and tw_sinks' mp3_writer test already requires it there.
//
// QBX-154 replaces the MP3 bitrate spin box: checkMp3Chosen() is where a case
// about the bitrate the dialog hands the render belongs, and Mp3Case can grow a
// field for it.
//
// Same shape as render_progress_dialog_test: a real SProject against a
// StubAppContext, offscreen, no audio device.

#include "app/model/sappcontext.h"
#include "app/model/sobject.h"
#include "app/model/sproject.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/servicesui/srenderdialog.h"

#include "tw/graph/tw303aenv.h"
#include "tw/render/render_session.h"

#include <QApplication>
#include <QFileInfo>
#include <QRadioButton>
#include <QString>

#include <cstdio>
#include <memory>
#include <string>

namespace {

int g_failures = 0;

void check( bool ok, const QString &what )
{
    const QByteArray w = what.toUtf8();
    if( ok ) { std::printf( "ok   %s\n", w.constData() ); return; }
    std::printf( "FAIL %s\n", w.constData() );
    ++g_failures;
}

class StubAppContext : public SAppContext {
public:
    SProject *getCurrentProject() const override { return nullptr; }
    tw303aEnvironment *get303aEnvironment() const override { return &env_; }
    void rewireSpeaker() override {}
    bool isSLinkSelected( SLink * ) const override { return false; }
    void setSelectionFromPaths( const QList<QList<int>> & ) override {}
    void addSelectionFromPaths( const QList<QList<int>> & ) override {}
    void removeSelectionFromPaths( const QList<QList<int>> & ) override {}
    void toggleSelectionFromPaths( const QList<QList<int>> & ) override {}
    QList<QList<int>> getCurrentSelectionPaths() const override { return {}; }
    QString testOutputDir() const override { return QString(); }
    bool ensureOutputDirExists() const override { return false; }
    bool startRender( const audio::RenderParams &, QString * ) override { return false; }
    bool isRenderingActive() const override { return false; }
    void setPlaybackRunning( bool ) override {}
    offset_t getGlobalLocatorPos() const override { return 0; }

private:
    mutable tw303aEnvironment env_;
};

// One project shape and what the dialog must do with it. rate/channels of 0
// mean "no project": the dialog is built with a null SProject.
struct Mp3Case {
    const char *name;
    int rate;
    int channels;
    bool enabled;               // MP3 offered (on a box whose libsndfile encodes MP3)
    const char *reasonNames;    // for a disabled case: what the tooltip must name
};

const Mp3Case kCases[] = {
    { "a. 48 kHz stereo",      48000, 2, true,  nullptr },
    { "a. 44.1 kHz mono",      44100, 1, true,  nullptr },
    { "a. no project",             0, 0, true,  nullptr },
    { "b. 6 channels at 48 kHz", 48000, 6, false, "one or two channels; this render has 6" },
    { "c. 96 kHz stereo",      96000, 2, false, "no 96000 Hz sample rate" },
    { "c. 88.2 kHz stereo",    88200, 2, false, "no 88200 Hz sample rate" },
};

std::unique_ptr<SProject> makeProject( int rate, int channels )
{
    // The root a new project gets (SActionRunner, SMainWindow::newProject).
    std::unique_ptr<SProject> project( new SProject );
    project->setRootComponent( new SStdMixer( project.get() ) );
    project->setSRate( rate );
    project->setChannels( channels );
    return project;
}

QRadioButton *formatRadio( SRenderDialog &dlg, const char *objectName )
{
    return dlg.findChild<QRadioButton *>( QString::fromLatin1( objectName ) );
}

// MP3 is checked: what the dialog hands the render. QBX-154's bitrate case
// goes here.
void checkMp3Chosen( SRenderDialog &dlg, const QString &tag )
{
    const audio::RenderParams p = dlg.getRenderParams();
    check( p.format == audio::AudioFormat::MP3, tag + ": choosing MP3 renders MP3" );
    check( QFileInfo( QString::fromStdString( p.outputPath ) ).suffix() == "mp3",
           tag + ": ...to an .mp3 path" );
}

void runCase( const Mp3Case &c )
{
    const QString tag = QString::fromLatin1( c.name );
    std::unique_ptr<SProject> project;
    if( c.rate > 0 ) {
        project = makeProject( c.rate, c.channels );
        check( project->getSRate() == c.rate && project->channels() == c.channels,
               tag + ": the project took its rate and width" );
    }
    const std::uint32_t rate = c.rate > 0 ? (std::uint32_t) c.rate : 48000u;
    const std::uint32_t channels = c.rate > 0 ? (std::uint32_t) c.channels : 2u;

    SRenderDialog dlg( project.get() );
    QRadioButton *mp3 = formatRadio( dlg, "formatMp3" );
    QRadioButton *wav = formatRadio( dlg, "formatWav" );
    check( mp3 && wav, tag + ": the dialog has radios named formatMp3 and formatWav" );
    if( !mp3 || !wav ) return;

    check( wav->isChecked() && !mp3->isChecked(), tag + ": the dialog opens on WAV" );

    // What the probe itself says about this project, for the fallback below and
    // for the log.
    std::string probeReason;
    const bool probeYes = audio::mp3ExportAvailable( rate, channels, &probeReason );

    if( c.enabled && !probeYes ) {
        // No MPEG encoder on this box: the dialog must still say so, with the
        // probe's reason. (The ticket's fallback; CI does not take it.)
        std::printf( "note %s: this libsndfile cannot encode MP3 (%s); "
                     "asserting the reason instead\n",
                     c.name, probeReason.c_str() );
        check( !mp3->isEnabled(), tag + ": no encoder, so MP3 is disabled" );
        check( mp3->toolTip().contains( QString::fromStdString( probeReason ) ),
               tag + ": ...and the tooltip carries the probe's reason" );
        return;
    }

    if( c.enabled ) {
        check( mp3->isEnabled(), tag + ": MP3 is ENABLED" );
        check( mp3->toolTip().isEmpty(), tag + ": ...with no reason tooltip" );
        if( !mp3->toolTip().isEmpty() )
            std::printf( "     tooltip \"%s\"\n", mp3->toolTip().toUtf8().constData() );
        mp3->click();
        check( mp3->isChecked(), tag + ": ...and can be chosen" );
        checkMp3Chosen( dlg, tag );
        return;
    }

    // A project MP3 cannot carry.
    check( !mp3->isEnabled(), tag + ": MP3 is DISABLED" );
    const QString tip = mp3->toolTip();
    check( tip.startsWith( "MP3 is not available for this project: " ),
           tag + ": the tooltip says MP3 is not available for this project" );
    check( tip.contains( QString::fromLatin1( c.reasonNames ) ),
           tag + QString( ": ...and names it (\"%1\")" ).arg( c.reasonNames ) );
    check( tip.contains( QString::fromStdString( probeReason ) ),
           tag + ": ...in the probe's own words" );
    if( !tip.contains( QString::fromLatin1( c.reasonNames ) ) )
        std::printf( "     tooltip \"%s\"\n", tip.toUtf8().constData() );

    // d. It cannot be chosen anyway, and the render stays on WAV.
    mp3->click();
    check( !mp3->isChecked() && wav->isChecked(),
           tag + ": d. clicking the disabled MP3 leaves WAV checked" );
    check( dlg.getRenderParams().format == audio::AudioFormat::WAV,
           tag + ": d. ...and the render params stay WAV" );

    // B8 decision 3: no fold. The width the render gets is the project's.
    check( dlg.getRenderParams().channels == c.channels,
           tag + ": the render keeps the project's channel count (no fold to stereo)" );
}

}  // namespace

int main( int argc, char **argv )
{
    QApplication app( argc, argv );

    StubAppContext ctx;
    SAppContext::setInstance( &ctx );

    for( const Mp3Case &c : kCases ) runCase( c );

    if( g_failures ) {
        std::printf( "\n%d check(s) FAILED\n", g_failures );
        return 1;
    }
    std::printf( "\nall checks passed\n" );
    return 0;
}
