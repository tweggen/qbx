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
// QBX-154: the MP3 bitrate. The dialog used a spin box over 128..320 in steps
// of 16, so it offered 144, 176, 208, 240, 272, 288 and 304 kbps -- none of
// them an MPEG-1 Layer III rate; LAME snapped each to a neighbour in silence.
// It is a non-editable combo now, found by its object name "mp3Bitrate".
// Wherever MP3 can be chosen (case a), checkMp3Chosen() pins:
//
//   e. the combo offers EXACTLY 128/160/192/224/256/320 kbps (the item data,
//      which is what the render gets, and the labels), cannot be typed into,
//      and opens on 192;
//   f. the kbps chosen is the RenderParams::quality the dialog hands the
//      render -- for every offered item, then the case's own `kbps`;
//   g. (48 kHz stereo only) that quality reaches the REAL writer: the dialog's
//      own params, rendered through a real audio::RenderSession (FileSink,
//      createAudioFileWriter, libsndfile/LAME) for 1.5 s at 48 kHz stereo,
//      give a file of the size the bitrate implies. The expectation is #236's:
//      mp3_writer_test measured 24960 / 37440 / 62400 bytes for 1.5 s at
//      48 kHz stereo at 128 / 192 / 320 kbps -- exactly 195 bytes per kbps
//      (65 CBR frames of 144 * kbps * 1000 / 48000 bytes; Info frame
//      included). So 160 kbps must come out at 31200 bytes; the band is
//      +-3 %, and the nearest wrong files -- 128 and 192 kbps, the Layer III
//      neighbours, -20 % / +20 % -- fall far outside it. (There is no 144 or
//      176 kbps file to confuse it with: measured, LAME writes a 144 kbps
//      request as 128 kbps, 24960 bytes, and 176 as 160 -- the old spin box's
//      silent snap.) 128, 192 and 320 are rendered as well, tying this path
//      to #236's numbers.
//
// The dialog does not remember a bitrate between runs (no QSettings), so there
// is no restore to gate: it always opens on 192.
//
// Same shape as render_progress_dialog_test: a real SProject against a
// StubAppContext, offscreen, no audio device.

#include "app/model/sappcontext.h"
#include "app/model/sobject.h"
#include "app/model/sproject.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/servicesui/srenderdialog.h"

#include "tw/graph/tw303aenv.h"
#include "tw/graph/twcomponent.h"
#include "tw/render/render_session.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QThread>
#include <QFileInfo>
#include <QRadioButton>
#include <QString>
#include <QStringList>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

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
    int kbps;                   // QBX-154: the bitrate an enabled case chooses last
    bool renderSizes;           // QBX-154 g: render through the real writer
};

const Mp3Case kCases[] = {
    { "a. 48 kHz stereo",      48000, 2, true,  nullptr, 160, true  },
    { "a. 44.1 kHz mono",      44100, 1, true,  nullptr, 320, false },
    { "a. no project",             0, 0, true,  nullptr, 128, false },
    { "b. 6 channels at 48 kHz", 48000, 6, false, "one or two channels; this render has 6", 0, false },
    { "c. 96 kHz stereo",      96000, 2, false, "no 96000 Hz sample rate", 0, false },
    { "c. 88.2 kHz stereo",    88200, 2, false, "no 88200 Hz sample rate", 0, false },
};

// The MPEG-1 Layer III bitrates within the writer's 128..320 clamp -- what the
// combo must offer, in this order, and nothing else.
const int kValidKbps[] = { 128, 160, 192, 224, 256, 320 };

// #236 (mp3_writer_test): 1.5 s at 48 kHz stereo is 24960 / 37440 / 62400
// bytes at 128 / 192 / 320 kbps, i.e. 195 bytes per kbps.
const long kBytesPerKbps = 195;
const double kSizeTolerance = 0.03;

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

long fileSize( const QString &path )
{
    const QFileInfo fi( path );
    return fi.exists() ? (long) fi.size() : -1;
}

// g. The dialog's own params, rendered through a real RenderSession (the
// production writer path: FileSink, createAudioFileWriter, libsndfile/LAME).
// Only the file and the extent are this test's; format and quality are the
// dialog's. The project's root is an empty SStdMixer, so the material is
// silence -- a CBR file's size does not depend on it.
void checkRenderedSize( SRenderDialog &dlg, QComboBox *combo, SProject *project,
                        int kbps, const QString &dir, const QString &tag )
{
    const QString t = tag + QString( ": g. %1 kbps" ).arg( kbps );
    combo->setCurrentIndex( combo->findData( kbps ) );
    audio::RenderParams p = dlg.getRenderParams();
    check( p.format == audio::AudioFormat::MP3 && p.quality == kbps,
           t + ": the dialog hands the render MP3 at this bitrate" );

    SObject *rootObj = project ? project->masterRoot() : nullptr;
    std::shared_ptr<twComponent> root = rootObj ? rootObj->getRootComponent() : nullptr;
    check( root != nullptr, t + ": the project's root mixer has a component" );
    if( !root ) return;

    const QString out = QDir( dir ).filePath( QString( "render_%1.mp3" ).arg( kbps ) );
    p.outputPath = out.toStdString();
    p.extent = audio::RenderParams::Extent::EntireProject;
    p.startTimeSec = 0.0;
    p.endTimeSec = 1.5;

    audio::RenderSession session;
    const bool started = session.start( root, p, (std::uint32_t) project->getSRate() );
    check( started, t + ": the render starts" );
    if( !started ) {
        std::printf( "     start() said: %s\n", session.errorMessage() );
        return;
    }
    QElapsedTimer timer;
    timer.start();
    while( session.isRunning() && timer.elapsed() < 60000 ) QThread::msleep( 5 );
    check( !session.isRunning() && session.lastSuccess(), t + ": the render succeeds" );
    if( !session.lastSuccess() ) {
        std::printf( "     error: %s\n", session.errorMessage() );
        return;
    }

    const long size = fileSize( out );
    const long expected = kBytesPerKbps * kbps;
    const long lo = (long) ( expected * ( 1.0 - kSizeTolerance ) );
    const long hi = (long) ( expected * ( 1.0 + kSizeTolerance ) );
    std::printf( "     %d kbps: %ld bytes (expected %ld, band %ld..%ld)\n",
                 kbps, size, expected, lo, hi );
    check( size >= lo && size <= hi,
           t + QString( ": the file has the size %1 kbps implies (%2 bytes +-3 %)" )
                   .arg( kbps ).arg( expected ) );
}

// MP3 is checked: what the dialog hands the render, and the bitrate it offers
// (QBX-154).
void checkMp3Chosen( SRenderDialog &dlg, const Mp3Case &c, SProject *project,
                     const QString &tag )
{
    const audio::RenderParams p = dlg.getRenderParams();
    check( p.format == audio::AudioFormat::MP3, tag + ": choosing MP3 renders MP3" );
    check( QFileInfo( QString::fromStdString( p.outputPath ) ).suffix() == "mp3",
           tag + ": ...to an .mp3 path" );

    // e. The offered bitrates.
    QComboBox *combo = dlg.findChild<QComboBox *>( QStringLiteral( "mp3Bitrate" ) );
    check( combo != nullptr, tag + ": e. the dialog has a combo named mp3Bitrate" );
    if( !combo ) return;
    check( !combo->isEditable(), tag + ": e. ...that cannot be typed into" );
    check( !combo->isHidden(), tag + ": e. ...shown while MP3 is chosen" );

    std::vector<int> offered;
    bool labelsMatch = true;
    for( int i = 0; i < combo->count(); ++i ) {
        const int kbps = combo->itemData( i ).toInt();
        offered.push_back( kbps );
        if( combo->itemText( i ) != QString( "%1 kbps" ).arg( kbps ) ) labelsMatch = false;
    }
    const std::vector<int> valid( std::begin( kValidKbps ), std::end( kValidKbps ) );
    QStringList offeredText;
    for( int k : offered ) offeredText << QString::number( k );
    check( offered == valid,
           tag + ": e. it offers exactly 128/160/192/224/256/320 kbps (offers "
               + offeredText.join( "/" ) + ")" );
    check( labelsMatch, tag + ": e. ...each labelled with its own bitrate" );
    check( combo->currentData().toInt() == 192 && p.quality == 192,
           tag + ": e. it opens on 192 kbps, and that is what the render gets" );

    // f. Whatever is chosen is what the render gets.
    bool allReach = true;
    for( int i = 0; i < combo->count(); ++i ) {
        combo->setCurrentIndex( i );
        const int q = dlg.getRenderParams().quality;
        if( q != combo->itemData( i ).toInt() ) {
            std::printf( "     item %d (%s) gave quality %d\n", i,
                         combo->itemText( i ).toUtf8().constData(), q );
            allReach = false;
        }
    }
    check( allReach, tag + ": f. every offered bitrate reaches RenderParams::quality" );
    const int idx = combo->findData( c.kbps );
    check( idx >= 0, tag + QString( ": f. %1 kbps is offered" ).arg( c.kbps ) );
    combo->setCurrentIndex( idx );
    check( dlg.getRenderParams().quality == c.kbps,
           tag + QString( ": f. choosing %1 kbps renders at %1 kbps" ).arg( c.kbps ) );

    if( c.renderSizes ) {
        QTemporaryDir tmp;
        check( tmp.isValid(), tag + ": g. a temp directory for the renders" );
        if( !tmp.isValid() ) return;
        for( int kbps : { 160, 128, 192, 320 } )
            checkRenderedSize( dlg, combo, project, kbps, tmp.path(), tag );
    }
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
        checkMp3Chosen( dlg, c, project.get(), tag );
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

    // While MP3 is not chosen its bitrate is not shown.
    QComboBox *combo = dlg.findChild<QComboBox *>( QStringLiteral( "mp3Bitrate" ) );
    check( combo && combo->isHidden(), tag + ": the MP3 bitrate is hidden while WAV is chosen" );
}

}  // namespace

// This test's main(): run as `smaragd --unit-test render_dialog_mp3_test` (QBX-471),
// registered by smaragd_unit_test() in main/CMakeLists.txt.
int smaragdUnitTest_render_dialog_mp3_test( int argc, char **argv )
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
