#include "app/shell/skeyaudition.h"

#include <algorithm>

#include <QStringList>
#include <QTimer>

#include "app/model/slink.h"
#include "app/model/sproject.h"
#include "app/model/ssolorules.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strack.h"
#include "app/shell/sapplication.h"
#include "app/shell/slivemonitor.h"
#include "app/shell/sliveplanbuilder.h"
#include "app/shell/smidioutpump.h"
#include "tw/core/twlog.h"
#include "tw/graph/tw303aenv.h"

SKeyAudition::SKeyAudition( SApplication *app )
    : QObject( app ), app_( app )
{
}

SKeyAudition::~SKeyAudition()
{
    // The live monitor is destroyed AFTER this (SApplication's teardown), and
    // a hold left in its set would name a track it may outlive: let go of it
    // without a rebuild - the teardown takes the lane down anyway.
    for( Hold &h : holds_ ) {
        if( h.tail ) h.tail->stop();
        if( app_ && app_->liveMonitor() ) app_->liveMonitor()->dropAuditionHold( h.editedId );
    }
    holds_.clear();
}

// --- the target ------------------------------------------------------------

QString SKeyAudition::press( const void *owner, int pointer, STrack *edited,
                             int key, int channel )
{
    if( key < 0 || key > 127 ) return QStringLiteral( "no such key" );
    channel = std::max( 0, std::min( 15, channel ) );
    // A pointer that already holds a key lets go of it first: one key per
    // pointer, so a mouse glissando is note-off, then note-on.
    release( owner, pointer );

    Down d;
    d.owner    = owner;
    d.pointer  = pointer;
    d.key      = key;
    d.channel  = channel;
    d.edited   = edited;
    d.editedId = edited;

    lastTrack_    = edited ? edited->getSName() : QString();
    lastConsumer_.clear();
    lastConsumerPtr_ = nullptr;
    lastChannel_  = channel;
    lastOut_.clear();
    lastHint_.clear();

    SLiveMonitor *mon  = app_ ? app_->liveMonitor() : nullptr;
    SStdMixer    *root = ( mon && edited ) ? mon->mixerHolding( edited ) : nullptr;
    if( !edited || !root ) {
        lastHint_ = QStringLiteral( "Nothing sounds: the edited clip is not on a track" );
        down_.push_back( d );
        emit hint( lastHint_ );
        return lastHint_;
    }

    // PLAYBACK ROUTING (piano-roll-audition-channel-is-draw-channel): the
    // instrument the clip's notes play on, and every MIDI out on their route.
    STrack *consumer = sliveplan::midiConsumerFor( root, edited );
    const std::vector<STrack *> outs = sliveplan::midiOutRouteFor( root, edited );
    const bool anySolo = ssolo::anySoloInForce( root );

    QStringList outNames;
    for( STrack *o : outs ) {
        // A muted or solo-excluded track sends nothing, as in playback
        // (SMidiOutPump::collectTracks).
        if( !ssolo::isLaneAudible( root, o, anySolo ) ) continue;
        Out out;
        out.port    = o->getMidiOutPort();
        out.channel = ( o->getMidiOutChannel() >= 0 ) ? o->getMidiOutChannel() : channel;
        sendOut_( out.port, 0x90 | out.channel, key, kVelocity );
        outNames << QStringLiteral( "%1:%2" ).arg( out.port ).arg( out.channel );
        d.outs.push_back( out );
    }
    lastOut_ = outNames.join( ',' );

    QString why;
    if( consumer ) {
        lastConsumer_    = consumer->getSName();
        lastConsumerPtr_ = consumer;
        lastTailMs_      = tailMsFor_( consumer );
        // ALREADY LIVE: straight into its live input, no hold. Otherwise the
        // track is held in the live lane first (the arm path's hand-over, with
        // no arm), and the note follows into the source that hold attached.
        if( !mon->hasLiveEvents( consumer ) ) startHold_( edited, consumer );
        else if( Hold *h = holdFor_( edited ) ) { if( h->tail ) h->tail->stop(); }
        const std::uint8_t on[3] = { (std::uint8_t)( 0x90 | channel ),
                                     (std::uint8_t) key, (std::uint8_t) kVelocity };
        if( mon->auditionSend( consumer, on, 3 ) ) {
            d.consumer = consumer;
            ++sent_;
        } else {
            const QString refused = mon->lastRefusal();
            why = refused.isEmpty()
                ? QStringLiteral( "Nothing sounds: the instrument on '%1' is not running" )
                      .arg( consumer->getSName() )
                : QStringLiteral( "Nothing sounds: the live lane is refused (%1)" ).arg( refused );
        }
    } else if( d.outs.empty() ) {
        why = QStringLiteral( "Nothing sounds: '%1' has no instrument and no MIDI "
                              "output, and no folder above it takes its notes" )
                  .arg( edited->getSName() );
    }
    if( !d.consumer && d.outs.empty() && why.isEmpty() )
        why = QStringLiteral( "Nothing sounds: '%1' is muted" ).arg( edited->getSName() );

    TW_LOGI( "shell", "[AUDITION] press key=%d ch=%d track='%s' consumer='%s' "
                      "out=%s%s%s",
             key, channel, lastTrack_.toStdString().c_str(),
             lastConsumer_.toStdString().c_str(),
             lastOut_.isEmpty() ? "-" : lastOut_.toStdString().c_str(),
             why.isEmpty() ? "" : " hint=",
             why.toStdString().c_str() );
    down_.push_back( d );
    if( !why.isEmpty() && d.outs.empty() ) {
        lastHint_ = why;
        emit hint( why );
        return why;
    }
    return QString();
}

bool SKeyAudition::release( const void *owner, int pointer )
{
    auto it = std::find_if( down_.begin(), down_.end(), [&]( const Down &d ) {
        return d.owner == owner && d.pointer == pointer;
    } );
    if( it == down_.end() ) return false;
    const Down d = *it;
    down_.erase( it );
    releaseDown_( d );
    maybeEndHold_( d.editedId );
    return true;
}

int SKeyAudition::releaseAll( const void *owner, const char *why )
{
    std::vector<Down> going;
    for( auto it = down_.begin(); it != down_.end(); ) {
        if( owner && it->owner != owner ) { ++it; continue; }
        going.push_back( *it );
        it = down_.erase( it );
    }
    for( const Down &d : going ) {
        releaseDown_( d );
        maybeEndHold_( d.editedId );
    }
    if( !going.empty() )
        TW_LOGI( "shell", "[AUDITION] %d key(s) released: %s", (int) going.size(),
                 why ? why : "?" );
    return (int) going.size();
}

int SKeyAudition::keyOf( const void *owner, int pointer ) const
{
    for( const Down &d : down_ )
        if( d.owner == owner && d.pointer == pointer ) return d.key;
    return -1;
}

void SKeyAudition::releaseDown_( const Down &d )
{
    // The MIDI outs it was sent to, by value: they need no track.
    for( const Out &o : d.outs ) sendOut_( o.port, 0x80 | o.channel, d.key, 0 );
    // The instrument it went to, while that track is still alive. A consumer
    // that went away took its live entry with it, and the entry's release
    // flushed every held note (SLiveMonitor::releaseLiveEntry).
    if( d.consumer ) {
        if( SLiveMonitor *mon = app_ ? app_->liveMonitor() : nullptr ) {
            const std::uint8_t off[3] = { (std::uint8_t)( 0x80 | d.channel ),
                                          (std::uint8_t) d.key, 0 };
            if( mon->auditionSend( d.consumer.data(), off, 3 ) ) ++sent_;
        }
    }
}

void SKeyAudition::sendOut_( const QString &port, int status, int d1, int d2 )
{
    if( port.isEmpty() || !app_ || !app_->midiOutPump() ) return;
    const std::uint8_t b[3] = { (std::uint8_t) status, (std::uint8_t) d1,
                                (std::uint8_t) d2 };
    app_->midiOutPump()->sendNow( port, b, 3 );
}

// --- the hold ----------------------------------------------------------------

SKeyAudition::Hold *SKeyAudition::holdFor_( const STrack *editedId )
{
    for( Hold &h : holds_ )
        if( h.editedId == editedId ) return &h;
    return nullptr;
}

int SKeyAudition::tailMsFor_( STrack *consumer ) const
{
    // THE INSTRUMENT'S OWN TAIL, when it reports one longer than the grace:
    // the hand-back to the frozen graph resets the instance, so a hold that
    // ended inside a release would cut it.
    int ms = kMinTailMs;
    SPluginSlot *slot = consumer ? consumer->instrumentSlot() : nullptr;
    if( slot ) {
        const int rate = ( app_ && app_->get303aEnvironment() )
                             ? app_->get303aEnvironment()->getSRate() : 48000;
        const std::uint32_t tf = slot->tailFrames();
        if( rate > 0 && tf > 0 )
            ms = std::max( ms, (int) ( (qint64) tf * 1000 / rate ) );
    }
    return std::min( ms, kMaxTailMs );
}

void SKeyAudition::startHold_( STrack *edited, STrack *consumer )
{
    if( Hold *h = holdFor_( edited ) ) {
        // A press inside the tail keeps the hold it would have ended.
        if( h->tail ) h->tail->stop();
        h->tailMs = tailMsFor_( consumer );
        return;
    }
    Hold h;
    h.editedId = edited;
    h.edited   = edited;
    h.tailMs   = tailMsFor_( consumer );
    h.tail     = new QTimer( this );
    h.tail->setSingleShot( true );
    const STrack *id = edited;
    connect( h.tail, &QTimer::timeout, this, [this, id]() { endHold_( id ); } );
    holds_.push_back( h );
    TW_LOGI( "shell", "[AUDITION] hold '%s' (tail %d ms)",
             edited->getSName().toStdString().c_str(), h.tailMs );
    if( SLiveMonitor *mon = app_->liveMonitor() ) mon->setAuditionHold( edited, true );
}

void SKeyAudition::maybeEndHold_( const STrack *editedId )
{
    Hold *h = holdFor_( editedId );
    if( !h ) return;
    for( const Down &d : down_ )
        if( d.editedId == editedId ) return;   // a key on it is still down
    // THE LAST KEY UP: the hold outlives it by the instrument's tail.
    if( h->tail ) h->tail->start( h->tailMs );
}

void SKeyAudition::endHold_( const STrack *editedId )
{
    for( const Down &d : down_ )
        if( d.editedId == editedId ) return;
    auto it = std::find_if( holds_.begin(), holds_.end(), [&]( const Hold &h ) {
        return h.editedId == editedId;
    } );
    if( it == holds_.end() ) return;
    Hold h = *it;
    holds_.erase( it );
    if( h.tail ) { h.tail->stop(); h.tail->deleteLater(); }
    TW_LOGI( "shell", "[AUDITION] hold ends" );
    // A track that died is not handed back here: its removal already re-derived
    // the live set without it (validate_ dropped it first).
    if( SLiveMonitor *mon = app_ ? app_->liveMonitor() : nullptr ) {
        if( h.edited ) mon->setAuditionHold( h.edited.data(), false );
        else           mon->dropAuditionHold( editedId );
    }
}

// --- the boundaries ----------------------------------------------------------

void SKeyAudition::projectChanged( SProject *project )
{
    if( project_ == project ) return;
    forget_( "project changed" );
    if( project_ ) disconnect( project_, nullptr, this, nullptr );
    project_ = project;
    if( !project ) return;
    // THE MODEL MOVED: a track removed (or moved out of every root) takes its
    // keys and its hold with it. After every applied action, its undo and redo.
    connect( project, &SProject::arrangementChanged, this, [this]() { validate_(); } );
    // A LOAD INTO THIS PROJECT replaces every track in place: the document
    // boundary (QBX-234). The live set itself is re-derived by the load's own
    // queued rebuild, which takes the old tracks down.
    connect( project, &SProject::arrangementsCleared, this,
             [this]() { forget_( "project load" ); } );
}

void SKeyAudition::validate_()
{
    SLiveMonitor *mon = app_ ? app_->liveMonitor() : nullptr;
    auto gone = [mon]( const QPointer<STrack> &t ) {
        return !t || !mon || !mon->mixerHolding( t.data() );
    };
    std::vector<Down> going;
    for( auto it = down_.begin(); it != down_.end(); ) {
        if( it->editedId && gone( it->edited ) ) {
            going.push_back( *it );
            it = down_.erase( it );
        } else {
            ++it;
        }
    }
    for( const Down &d : going ) {
        releaseDown_( d );
        emit keyReleased( d.owner, d.key );
    }
    std::vector<const STrack *> ending;
    for( const Hold &h : holds_ )
        if( gone( h.edited ) ) ending.push_back( h.editedId );
    for( const STrack *id : ending ) endHold_( id );
    if( !going.empty() || !ending.empty() )
        TW_LOGI( "shell", "[AUDITION] the edited track left the project: "
                          "%d key(s) and %d hold(s) released",
                 (int) going.size(), (int) ending.size() );
}

void SKeyAudition::forget_( const char *why )
{
    // The MIDI outs still hear their note-offs (they need no track); the live
    // lane's own teardown flushes the instruments.
    std::vector<Down> going;
    going.swap( down_ );
    for( const Down &d : going ) {
        for( const Out &o : d.outs ) sendOut_( o.port, 0x80 | o.channel, d.key, 0 );
        emit keyReleased( d.owner, d.key );
    }
    SLiveMonitor *mon = app_ ? app_->liveMonitor() : nullptr;
    for( Hold &h : holds_ ) {
        if( h.tail ) { h.tail->stop(); h.tail->deleteLater(); }
        if( mon ) mon->dropAuditionHold( h.editedId );
    }
    const bool any = !going.empty() || !holds_.empty();
    holds_.clear();
    if( any )
        TW_LOGI( "shell", "[AUDITION] %s: every audition key and hold dropped", why );
}

// --- the seam ----------------------------------------------------------------

QString SKeyAudition::describe() const
{
    QStringList keys;
    std::vector<int> ks;
    for( const Down &d : down_ ) ks.push_back( d.key );
    std::sort( ks.begin(), ks.end() );
    for( int k : ks ) keys << QString::number( k );
    SLiveMonitor *mon = app_ ? app_->liveMonitor() : nullptr;
    const QStringList holds = mon ? mon->auditionHoldNames() : QStringList();
    const bool live = mon && lastConsumerPtr_ && mon->isLive( lastConsumerPtr_.data() );
    auto dash = []( const QString &s ) { return s.isEmpty() ? QStringLiteral( "-" ) : s; };
    return QStringLiteral( "held=%1|keys=%2|track=%3|consumer=%4|channel=%5|"
                           "velocity=%6|hold=%7|live=%8|out=%9|" )
               .arg( down_.empty() ? 0 : 1 )
               .arg( dash( keys.join( ';' ) ) )
               .arg( dash( lastTrack_ ) )
               .arg( dash( lastConsumer_ ) )
               .arg( lastChannel_ )
               .arg( kVelocity )
               .arg( dash( holds.join( ',' ) ) )
               .arg( live ? 1 : 0 )
               .arg( dash( lastOut_ ) )
         + QStringLiteral( "hint=%1|tailMs=%2|sent=%3|" )
               .arg( dash( lastHint_ ) )
               .arg( lastTailMs_ )
               .arg( (qulonglong) sent_ );
}
