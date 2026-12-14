#include "app/shell/smidiinputheldkeys.h"

#include <QTimer>

#include "app/shell/sapplication.h"
#include "app/shell/smidiinputhub.h"

#include "tw/core/twlog.h"

SMidiInputHeldKeys::SMidiInputHeldKeys( QObject *parent )
    : QObject( parent )
{
    // 10 ms, the NassauDigital editor tap's cadence: a lit key is feedback for
    // a finger on a key, so it only has to be quicker than the eye.
    timer_ = new QTimer( this );
    timer_->setInterval( 10 );
    connect( timer_, &QTimer::timeout, this, [this]() { poll(); } );
}

SMidiInputHeldKeys::~SMidiInputHeldKeys()
{
    release_();
}

void SMidiInputHeldKeys::release_()
{
    if( fanout_ && sink_ ) fanout_->release( sink_ );
    fanout_ = nullptr;
    sink_   = nullptr;
    if( timer_ ) timer_->stop();
}

void SMidiInputHeldKeys::setSource( const QString &port, int channel )
{
    if( channel < 0 || channel > 15 ) channel = -1;
    // An unchanged source keeps its sink, and with it whatever its ring holds.
    if( port == port_ && channel == channel_ && ( sink_ || port.isEmpty() ) ) return;

    release_();
    const bool hadHeld = !held_.isEmpty();
    held_.clear();
    port_    = port;
    channel_ = channel;

    if( !port_.isEmpty() ) {
        SMidiInputHub *hub = SApplication::app().midiInputHub();
        audio::MidiInFanout *fan = hub ? hub->fanoutFor( port_ ) : nullptr;
        if( fan ) {
            // The TRACK'S channel is the fan-out's own mask, filtered on the
            // device thread: another channel's traffic never reaches this ring.
            const std::uint16_t mask = channel_ < 0
                                     ? (std::uint16_t) 0xFFFF
                                     : (std::uint16_t) ( 1u << channel_ );
            sink_ = fan->acquire( mask, "event editor held keys" );
            if( sink_ ) {
                fanout_ = fan;
                timer_->start();
            } else {
                TW_LOGW( "shell", "[MIDI] no free MIDI input sink on port '%s' for the "
                                  "event editor's lit keys",
                         port_.toStdString().c_str() );
            }
        }
    }
    if( hadHeld ) emit changed();
}

int SMidiInputHeldKeys::poll()
{
    if( !sink_ ) return 0;
    int n = 0;
    bool moved = false;
    audio::MidiInMessage m;
    while( sink_->pop( m ) ) {
        ++n;
        if( m.size < 3 ) continue;
        const int st  = m.status();
        const int d1  = m.bytes[1] & 0x7F;
        const int d2  = m.bytes[2] & 0x7F;
        if( st == 0x90 && d2 > 0 ) {
            if( !held_.contains( d1 ) ) { held_.insert( d1 ); moved = true; }
        } else if( st == 0x80 || ( st == 0x90 && d2 == 0 ) ) {
            if( held_.remove( d1 ) ) moved = true;
        } else if( st == 0xB0 && ( d1 == 120 || d1 == 123 ) ) {
            if( !held_.isEmpty() ) { held_.clear(); moved = true; }
        }
    }
    if( moved ) emit changed();
    return n;
}

QSet<int> SMidiInputHeldKeys::held() const
{
    QSet<int> out = held_;
    out.unite( local_ );
    return out;
}

void SMidiInputHeldKeys::holdLocal( int key, bool down )
{
    if( key < 0 || key > 127 ) return;
    const bool moved = down ? ( !local_.contains( key ) && ( local_.insert( key ), true ) )
                            : local_.remove( key );
    if( moved ) emit changed();
}
