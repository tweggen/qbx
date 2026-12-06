#include "app/testkit/soutputdevicetestactions.h"

#include <QApplication>
#include <QDebug>
#include <QDomElement>
#include <QWidget>

#include "app/actions/sactionregistry.h"
#include "app/shell/sapplication.h"
#include "app/shell/smainwindow.h"
#include "tw/devices/capture_backend.h"
#include "tw/playback/twspeaker.h"

namespace {

SMainWindow *mainWindow()
{
    for( QWidget *w : QApplication::topLevelWidgets() )
        if( SMainWindow *win = qobject_cast<SMainWindow *>( w ) ) return win;
    return nullptr;
}

audio::CaptureBackend *captureBackend()
{
    std::shared_ptr<twSpeaker> speaker = SApplication::app().getSpeaker();
    audio::AudioBackend *backend = speaker ? speaker->getBackend() : nullptr;
    return dynamic_cast<audio::CaptureBackend *>( backend );
}

} // namespace

SApplyResult SProbeAudioOutputAction::apply( SProject * )
{
    SMainWindow *win = mainWindow();
    if( !win ) {
        qWarning() << "probe-audio-output: no main window";
        return { false, nullptr };
    }
    win->checkAudioOutputAtStartup();
    qDebug() << "probe-audio-output: probed";
    return { true, nullptr };
}

QStringList SAssertOutputDeviceAction::knownAttributes() const
{
    return { QStringLiteral( "requestedRate" ), QStringLiteral( "opens" ),
             QStringLiteral( "minOpens" ), QStringLiteral( "device" ),
             QStringLiteral( "running" ) };
}

SApplyResult SAssertOutputDeviceAction::apply( SProject * )
{
    audio::CaptureBackend *cap = captureBackend();
    if( !cap ) {
        qWarning() << "assert-output-device: needs the CAPTURE audio backend"
                      " (SMARAGD_AUDIO_BACKEND=capture)";
        return { false, nullptr };
    }
    const qint64 requested = (qint64) cap->lastRequestedRate();
    const qint64 opens     = (qint64) cap->openCount();
    const QString device   = QString::fromStdString( cap->lastDeviceName() );
    const int running      = cap->isRunning() ? 1 : 0;
    // APPENDED fields (QBX-387): the substring readers of the old three keep
    // matching.
    const QString got = QStringLiteral( "requestedRate=%1 opens=%2 rate=%3 device=%4 running=%5" )
                            .arg( requested ).arg( opens )
                            .arg( cap->getConfig().sampleRate )
                            .arg( device ).arg( running );
    bool ok = true;
    if( requestedRate_ >= 0 && requested != requestedRate_ ) ok = false;
    if( opens_ >= 0 && opens != opens_ ) ok = false;
    if( minOpens_ >= 0 && opens < minOpens_ ) ok = false;
    if( !device_.isEmpty() && device != device_ ) ok = false;
    if( running_ >= 0 && running != running_ ) ok = false;
    if( !ok ) {
        qWarning().noquote() << "assert-output-device FAILED:" << got
                             << "expected requestedRate=" << requestedRate_
                             << "opens=" << opens_ << "minOpens=" << minOpens_
                             << "device=" << device_ << "running=" << running_;
        return { false, nullptr };
    }
    qDebug().noquote() << "assert-output-device: OK -" << got;
    return { true, nullptr };
}

void SAssertOutputDeviceAction::writeXml( QDomElement &elem ) const
{
    if( requestedRate_ >= 0 ) elem.setAttribute( "requestedRate", requestedRate_ );
    if( opens_ >= 0 )         elem.setAttribute( "opens", opens_ );
    if( minOpens_ >= 0 )      elem.setAttribute( "minOpens", minOpens_ );
    if( !device_.isEmpty() )  elem.setAttribute( "device", device_ );
    if( running_ >= 0 )       elem.setAttribute( "running", running_ );
}

bool SAssertOutputDeviceAction::readXml( const QDomElement &elem, int )
{
    requestedRate_ = elem.attribute( "requestedRate", "-1" ).toLongLong();
    opens_         = elem.attribute( "opens", "-1" ).toLongLong();
    minOpens_      = elem.attribute( "minOpens", "-1" ).toLongLong();
    device_        = elem.attribute( "device", "" );
    running_       = elem.attribute( "running", "-1" ).toInt();
    return true;
}

// ---------------------------------------------------------- set-output-device

SApplyResult SSetOutputDeviceAction::apply( SProject * )
{
    std::shared_ptr<twSpeaker> speaker = SApplication::app().getSpeaker();
    if( !speaker || id_.isEmpty() ) {
        qWarning() << "set-output-device: needs an id and a speaker";
        return { false, nullptr };
    }
    bool listed = ( id_ == QStringLiteral( "default" ) );
    for( const audio::AudioDeviceInfo &d : speaker->outputDevices() )
        if( QString::fromStdString( d.id ) == id_ ) listed = true;
    if( !listed ) {
        qWarning().noquote() << "set-output-device: REFUSED -" << id_
                             << "is not a device the speaker lists";
        return { false, nullptr };
    }
    SApplication::app().applyOutputDevice( id_ );
    qDebug().noquote() << "set-output-device:" << id_ << "(open now:"
                       << QString::fromStdString( speaker->openOutputDevice() ) << ")";
    return { true, nullptr };
}

void SSetOutputDeviceAction::writeXml( QDomElement &elem ) const
{
    elem.setAttribute( "id", id_ );
}

bool SSetOutputDeviceAction::readXml( const QDomElement &elem, int )
{
    id_ = elem.attribute( "id", "" );
    return true;
}

static const bool s_reg_probeaudiooutput = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "probe-audio-output" ),
        []{ return new SProbeAudioOutputAction; } ), true );

static const bool s_reg_assertoutputdevice = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "assert-output-device" ),
        []{ return new SAssertOutputDeviceAction; } ), true );

static const bool s_reg_setoutputdevice = (
    SActionRegistry::instance().registerType(
        QStringLiteral( "set-output-device" ),
        []{ return new SSetOutputDeviceAction; } ), true );
