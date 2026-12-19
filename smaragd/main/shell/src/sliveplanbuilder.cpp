#include "app/shell/sliveplanbuilder.h"

#include <algorithm>
#include <map>

#include "app/model/slink.h"
#include "app/model/sobject.h"
#include "app/model/ssolorules.h"
#include "app/objects/mixer/sstdmixer.h"
#include "app/objects/track/spluginchain.h"
#include "app/objects/track/spluginslot.h"
#include "app/objects/track/strack.h"
#include "tw/core/twlog.h"
#include "tw/mix/twgainstage.h"
#include "tw/mix/twmixer.h"
#include "tw/mix/twrewire.h"

bool SLiveClosure::contains( const STrack *t ) const
{
    return std::find( ordered.begin(), ordered.end(), t ) != ordered.end();
}

bool SLiveClosure::hearsAudioInputOf( const STrack *t ) const
{
    // An audition hold's member (QBX-434) never opens its microphone: the
    // hold plays the instrument and nothing else.
    return sliveplan::isAudioInput( t ) && !isHeldOnly( t )
        && std::find( sources.begin(), sources.end(), t ) != sources.end();
}

bool SLiveClosure::needsInput() const
{
    for( const STrack *t : sources )
        if( !isHeldOnly( t ) ) return true;
    return false;
}

bool SLiveClosure::isHeldOnly( const STrack *t ) const
{
    return std::find( heldOnly.begin(), heldOnly.end(), t ) != heldOnly.end();
}

bool SLiveClosure::isAuditionConsumer( const STrack *t ) const
{
    for( const Audition &a : auditions )
        if( a.consumer == t ) return true;
    return false;
}

bool SLiveClosure::monitorsInput( const STrack *t ) const
{
    if( !t ) return false;
    if( hearsAudioInputOf( t ) ) return true;
    for( const SLiveMidiFeed &f : midiFeeds )
        if( f.armed == t ) return true;
    return false;
}

bool SLiveClosure::isOutsideMaster( const STrack *t ) const
{
    return std::find( outsideMaster.begin(), outsideMaster.end(), t )
           != outsideMaster.end();
}

namespace sliveplan {

twlive::twMasterChainState masterChainStateOf( const SStdMixer *mixer )
{
    twlive::twMasterChainState out;
    if( !mixer ) return out;
    const STrack *lane = mixer->masterLane();
    if( !lane ) return out;

    if( const SPluginChain *chain = lane->getPluginChain() )
        out.insertCount = chain->childCount();
    out.gainDb = lane->getVolume();
    out.muted  = lane->isMuted();
    out.pan    = lane->getPan();   // proposal 49 D6 / T6
    out.panAutomated =
        lane->automationLane( QStringLiteral( "self:Pan" ) ) != nullptr;
    // A lane on the master's OWN volume or mute. `param:` lanes are covered by
    // insertCount (an automated plugin implies a plugin), and a `cut:` lane
    // cannot exist here because a system lane holds no clips (D6).
    out.automated = lane->automationLane( QStringLiteral( "self:Volume" ) ) != nullptr
                 || lane->automationLane( QStringLiteral( "self:Muted" ) )  != nullptr;
    return out;
}


bool isAudioInput( const STrack *t )
{
    return t && t->hasAudioTrackInput();
}

bool isMidiInput( const STrack *t )
{
    return t && t->hasMidiTrackInput();
}

bool metronomeWanted( bool metronomeOn, bool playing, bool recording,
                      bool countIn, bool clickWhileRecording )
{
    // THE COUNT-IN IS NOT CONDITIONAL ON THE METRONOME SWITCH. A count-in with
    // no click is a silent wait, which is not a feature anybody asked for; the
    // click is what a count-in IS. Cubase / Logic / REAPER all behave this way.
    if( countIn ) return true;
    if( !metronomeOn ) return false;
    // WHILE RECORDING, `clickWhileRecording` is the sole authority - not
    // `playing || recording`, because recording implies the transport is
    // running and an `||` would make the "Click while recording" checkbox
    // able to silence the take but never able to silence a plain click that
    // just happens to sound "while recording" too. Ordinary playback (not
    // recording) is unaffected either way.
    if( recording ) return clickWhileRecording;
    return playing;
}


namespace {

// One walk of the lane tree that records depth and parent for every track.
// Nothing here touches the engine: it is model reads on the main thread, the
// same discipline ssolorules.h states.
struct TreeInfo {
    std::map<STrack *, STrack *> parent;   // null parent == direct child of the mixer
    std::map<STrack *, int>      depth;
    std::vector<STrack *>        all;
};

void walk( SObject *node, STrack *parentTrack, int depth, TreeInfo &info )
{
    for( SLink *lk : node->childLinks() ) {
        if( !lk ) continue;
        SObject *child = &lk->getSObject();
        if( !child->isLane() ) continue;
        STrack *t = dynamic_cast<STrack *>( child );
        if( t ) {
            info.parent[t] = parentTrack;
            info.depth[t]  = depth;
            info.all.push_back( t );
        }
        walk( child, t ? t : parentTrack, depth + 1, info );
    }
}

// WHICH SLOT 0 WILL SOUND THIS TRACK'S LIVE NOTES (design D4).
//
// The same rule STrack::eventFeed() applies, read upward: a track that holds an
// instrument CONSUMES the events; otherwise they go to the parent iff this
// track bubbles them up (`midiRouting`), and the question repeats there. A
// track that neither sounds nor bubbles is the end of the line and the answer
// is "nothing" - which is a legitimate answer and is why the caller must not
// treat every armed MIDI track as a live source.
STrack *midiConsumerIn( const TreeInfo &info, STrack *t )
{
    for( STrack *cur = t; cur; ) {
        if( cur->instrumentSlot() ) return cur;
        if( !cur->bubblesEventsUp() ) return nullptr;
        auto it = info.parent.find( cur );
        cur = ( it == info.parent.end() ) ? nullptr : it->second;
    }
    return nullptr;
}

// The reason an ARMED track with an input is not in the live set (QBX-292).
// There is no "armed by loading the project" reason any more (QBX-382): a
// loaded instrument arm is live, and a loaded audio arm is cleared at load,
// so neither is ever an armed track left out for a reason a re-arm would cure.
//
// A DEFAULT track (QBX-141) is reported by the mode it RESOLVES to, with the
// reason it has that mode right after the mode's name -- so the user is told
// both what the track is doing and that it is the Options default doing it,
// and a case asserting the explicit wording's prefix reads both alike.
QString skipReasonFor( const STrack *t, bool playing,
                       STrack::MonitorMode userDefault )
{
    const QString from = ( t->getMonitorMode() == STrack::MonitorMode::Default )
        ? QStringLiteral( " (the default monitoring in Options)" ) : QString();
    const STrack::MonitorMode m = t->resolvedMonitorMode( userDefault );
    if( m == STrack::MonitorMode::Off )
        return QStringLiteral( "its monitor is Off" ) + from;
    // Only an AUDIO input reaches this under Auto: a MIDI input under Auto
    // monitors in every state (QBX-431, inv. 100), so it is never left out
    // for its mode.
    if( playing && m == STrack::MonitorMode::Auto )
        return QStringLiteral( "its monitor is Auto" ) + from
             + QStringLiteral( ", which plays the track's own material while "
                               "the transport plays (an audio input monitors "
                               "when stopped or recording)" );
    return QStringLiteral( "its monitor does not monitor now" );
}

}  // namespace

STrack *midiConsumerFor( SObject *rootMixer, STrack *t )
{
    if( !rootMixer || !t ) return nullptr;
    TreeInfo info;
    walk( rootMixer, nullptr, 0, info );
    return midiConsumerIn( info, t );
}

std::vector<STrack *> midiOutRouteFor( SObject *rootMixer, STrack *t )
{
    std::vector<STrack *> out;
    if( !rootMixer || !t ) return out;
    TreeInfo info;
    walk( rootMixer, nullptr, 0, info );
    for( STrack *cur = t; cur; ) {
        if( cur->hasMidiOut() ) out.push_back( cur );
        if( !cur->bubblesEventsUp() ) break;
        auto it = info.parent.find( cur );
        cur = ( it == info.parent.end() ) ? nullptr : it->second;
    }
    return out;
}

bool holdsTrack( SObject *rootMixer, const STrack *t )
{
    if( !rootMixer || !t ) return false;
    TreeInfo info;
    walk( rootMixer, nullptr, 0, info );
    return std::find( info.all.begin(), info.all.end(), t ) != info.all.end();
}

SLiveClosure computeClosure( SObject *rootMixer, bool playing, bool recording,
                             MonitorArming arming,
                             STrack::MonitorMode userDefault,
                             const std::vector<const STrack *> &auditionHolds )
{
    SLiveClosure out;
    if( !rootMixer ) return out;

    TreeInfo info;
    walk( rootMixer, nullptr, 0, info );

    // 1. The SOURCES: (armed AND monitorEffective), plus monitorMode == on
    //    when the policy is Any (QBX-260), intersected with "has an input
    //    this phase can render".
    //
    // AN AUDIO INPUT MAKES ITS OWN TRACK A SOURCE. A MIDI INPUT MAKES ITS
    // CONSUMER ONE (design D4, section 3 case (iii)): the notes are heard on
    // whatever slot 0 will sound them, which is the track itself when it holds
    // an instrument and the folder above it when the child bubbles its events
    // up. The armed CHILD then stays in the frozen sum - it is a MIDI source,
    // not an audio one, and its own clips must keep playing.
    for( STrack *t : info.all ) {
        const bool audio = sliveplan::isAudioInput( t );
        const bool midi  = sliveplan::isMidiInput( t );
        if( !audio && !midi ) {
            if( t->isArmedForRecording() )
                out.skipped.push_back( { t, QStringLiteral( "it has no input selected" ) } );
            continue;
        }
        const bool armed = t->isArmedForRecording();
        // QBX-260. THE SECOND TERM IS THE ONE THE POLICY GOVERNS, and it is
        // the only one: `monitorEffective` answers true for mode On already,
        // so an ARMED lane behaves identically under both policies and what
        // `ArmedOnly` drops is exactly the UNARMED monitor-on case -- the one
        // route by which touching a monitor mode opened an input and took a
        // lane live-owned with no arm anywhere in the gesture.
        // QBX-141: both terms ask the RESOLVED mode, so a Default track
        // whose option says On is On here too, under either policy.
        const bool want  = ( armed && t->monitorEffective( playing, recording,
                                                           userDefault ) )
                           || ( arming == MonitorArming::Any
                                && t->resolvedMonitorMode( userDefault )
                                       == STrack::MonitorMode::On );
        if( !want ) {
            // WHY an armed track is left out (QBX-292). Unarmed tracks are not
            // expected to be live, so they carry no reason.
            if( t->isArmedForRecording() )
                out.skipped.push_back( { t, skipReasonFor( t, playing,
                                                           userDefault ) } );
            continue;
        }
        if( audio ) {
            out.sources.push_back( t );
            continue;
        }
        STrack *consumer = midiConsumerIn( info, t );
        if( !consumer ) {
            // Nothing would sound these notes. Excluding the track from the
            // frozen sum would silence its clips for no gain (design D3), so
            // it is simply not a live source.
            out.skipped.push_back( { t, QStringLiteral(
                "no instrument would play its notes: slot 0 holds no "
                "instrument and no folder above takes its events" ) } );
            continue;
        }
        SLiveMidiFeed feed;
        feed.armed    = t;
        feed.consumer = consumer;
        feed.port     = t->trackInputMidiPort();
        feed.channel  = t->trackInputMidiChannel();
        out.midiFeeds.push_back( feed );
        if( std::find( out.sources.begin(), out.sources.end(), consumer )
            == out.sources.end() )
            out.sources.push_back( consumer );
    }
    // 1b. THE KEYBOARD AUDITION'S HOLDS (QBX-434, shell inv. 101). A held
    //     track's notes are heard on its CONSUMER, found exactly as a live
    //     MIDI feed's is; a consumer that is not a source already becomes one
    //     for the hold. Compared by pointer against this root's own walk, so a
    //     held track this root does not hold is never dereferenced here.
    const std::vector<STrack *> alignedSources = out.sources;
    for( STrack *t : info.all ) {
        if( std::find( auditionHolds.begin(), auditionHolds.end(), t )
            == auditionHolds.end() )
            continue;
        STrack *consumer = midiConsumerIn( info, t );
        if( !consumer ) continue;
        out.auditions.push_back( { t, consumer } );
        if( std::find( out.sources.begin(), out.sources.end(), consumer )
            == out.sources.end() )
            out.sources.push_back( consumer );
    }

    if( out.sources.empty() ) return out;

    // 2. THE CLOSURE: each source plus every folder above it, up to (but not
    //    including) the root mixer, which is not a track.
    std::vector<STrack *> members;
    for( STrack *s : out.sources ) {
        for( STrack *cur = s; cur; cur = info.parent[cur] ) {
            if( std::find( members.begin(), members.end(), cur ) == members.end() )
                members.push_back( cur );
        }
    }

    // 3. THE ORDER. Deepest first, so a parent's liveChildren indices are all
    //    strictly less than its own (twLivePlan::finalize() checks it).
    std::stable_sort( members.begin(), members.end(),
                      [&info]( STrack *a, STrack *b ) {
                          return info.depth[a] > info.depth[b];
                      } );
    out.ordered = members;

    for( STrack *t : out.ordered )
        if( info.parent[t] == nullptr ) out.topLevel.push_back( t );

    // 4. WHAT ONLY A HOLD PUT HERE (QBX-434): every member that is not on the
    //    way up from a source of its own. The plan treats those as
    //    constrained, so the hold moves neither D nor anybody's alignment.
    if( !out.auditions.empty() ) {
        std::vector<STrack *> aligned;
        for( STrack *s : alignedSources )
            for( STrack *cur = s; cur; cur = info.parent[cur] )
                if( std::find( aligned.begin(), aligned.end(), cur ) == aligned.end() )
                    aligned.push_back( cur );
        for( STrack *t : out.ordered )
            if( std::find( aligned.begin(), aligned.end(), t ) == aligned.end() )
                out.heldOnly.push_back( t );
    }

    return out;
}

void mergeArrangement( SLiveClosure &into, SStdMixer *mixer, const QString &name,
                       const SLiveClosure &part )
{
    into.skipped.insert( into.skipped.end(), part.skipped.begin(), part.skipped.end() );
    if( !mixer || part.ordered.empty() ) return;
    into.ordered.insert( into.ordered.end(), part.ordered.begin(), part.ordered.end() );
    into.sources.insert( into.sources.end(), part.sources.begin(), part.sources.end() );
    into.midiFeeds.insert( into.midiFeeds.end(), part.midiFeeds.begin(), part.midiFeeds.end() );
    into.auditions.insert( into.auditions.end(), part.auditions.begin(), part.auditions.end() );
    into.heldOnly.insert( into.heldOnly.end(), part.heldOnly.begin(), part.heldOnly.end() );
    into.outsideMaster.insert( into.outsideMaster.end(),
                               part.ordered.begin(), part.ordered.end() );
    SLiveClosure::Arrangement a;
    a.mixer    = mixer;
    a.name     = name;
    a.topLevel = part.topLevel;
    into.arrangements.push_back( a );
}

}  // namespace sliveplan

namespace {

// The plugin slots of a track, in slot order, as processors. A null processor
// is left in place: twLiveTrackPlan::inserts skips nulls, which is how a chain
// keeps its shape while a plugin is missing.
void collectInserts( STrack *t, twLiveTrackPlan &out )
{
    SPluginChain *chain = t->getPluginChain();
    if( !chain ) return;
    const int n = chain->getSlotCount();
    for( int i = 0; i < n; ++i ) {
        SPluginSlot *slot = chain->getSlotAt( i );
        if( !slot ) continue;
        out.inserts.push_back( slot->getProcessor() );
    }
}

// QBX-286: an arrangement-held node has no position in the transport's domain,
// so its fader is taken at its value and its automation curves are dropped -
// the same reason its inserts get no sequenced feed (twLiveTrackPlan::sequenced).
void holdGainStatic( twGainStage::Envelope &e )
{
    e.vol.reset();
    e.mute.reset();
    e.panCu.reset();
}

// Proposal 60 M10: the delay-line identities of the plan's SYNTHETIC nodes,
// which own no STrack. Odd, so no track's address (aligned) can equal one.
constexpr std::uint64_t kKeyMetronome      = 0x4d4554524f4e4f4dull | 1u;
constexpr std::uint64_t kKeyLiveSum        = 0x4c49564553554d31ull | 1u;
constexpr std::uint64_t kKeyMaster         = 0x4d41535445525f31ull | 1u;
constexpr std::uint64_t kKeyLiveOutput     = 0x4c4956454f555431ull | 1u;
constexpr std::uint64_t kKeyArrangementTag = 0x1ull;

}  // namespace

std::uint64_t SLivePlanBuilder::fluxTagOf( const std::vector<const STrack *> &set )
{
    if( set.empty() ) return 0;
    std::uint64_t tag = 0;
    for( const STrack *t : set ) {
        std::uint64_t k = (std::uint64_t)(std::uintptr_t) t;
        k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33;
        tag += k | 1u;
    }
    return tag ? tag : 1;
}

std::shared_ptr<twLivePlan>
SLivePlanBuilder::build( const SLiveClosure &closure, const Params &params,
                         const SourceFn &sourceFor )
{
    if( closure.empty() || !params.mixer ) return nullptr;
    // A metronome-only lane is legal (proposal 21 L5): press Play with the
    // click on and nothing armed, and the plan is one synthetic track.
    if( closure.ordered.empty() && !params.metronome ) return nullptr;

    auto plan = std::make_shared<twLivePlan>();
    plan->blockFrames    = params.blockFrames;
    plan->sampleRate     = params.sampleRate;
    plan->leadFrames     = params.leadFrames;
    plan->flipEpoch      = params.flipEpoch;
    plan->flipEpochPrime = params.flipEpochPrime;

    // THE TRANSPORT (design D2). Playing: the sequenced feed is ON and the
    // automation follows the block. Stopped: the feed is MASKED and every lane
    // is held at the locator -- no reference DAW plays sequenced notes while
    // the transport is stopped, and an automated parameter must read the value
    // under the stopped playhead rather than sweep along a virtual counter.
    plan->transport.playing          = params.playing;
    plan->transport.feedEnabled      = params.playing;
    plan->transport.holdAutomationAt = params.playing ? (offset_t) -1 : params.locator;
    // The stopped lane's virtual counter, UNCHANGED by a count-in (proposal 21
    // L5): the count-in runs the ordinary stopped lane FORWARD from the
    // locator, and it is the CLICK GRID that is anchored at the record
    // position. Running the counter backwards from `locator - N bars` was the
    // first design and is wrong for a reason worth recording: at a locator
    // inside the first N bars it produces NEGATIVE positions, and a ring entry
    // stamped below zero is discarded by twlive::gateEpoch as an unwritten
    // slot -- so a count-in at bar 1, the commonest case there is, would have
    // been silent.
    plan->stoppedAnchor              = params.locator;

    // THE MASTER-SHAPE PRECONDITION (design D3), checked on every build rather
    // than assumed. LinearSplit means the RT adds the ring to the frozen root
    // page; Closure means the master joins the pump's closure and the RT pops
    // the ring only.
    const std::shared_ptr<twMixer>  masterMix  = params.mixer->masterMixComponent();
    const std::shared_ptr<twRewire> masterRoot = params.mixer->masterRewireComponent();
    const twlive::twMasterShape shape =
        twlive::checkMasterShape( masterMix.get(), masterRoot.get(), params.width,
                                  sliveplan::masterChainStateOf( params.mixer ) );
    plan->masterLinear = shape.linear();
    // QBX-286: with no MASTER member nothing leaves the master's frozen sum, so
    // the split is exact whatever the master's shape and the RT keeps adding
    // the ring to the root page - which already carries the master's chain.
    if( closure.topLevel.empty() && !closure.arrangements.empty() )
        plan->masterLinear = true;

    std::map<const STrack *, int> indexOf;
    SObject   *root    = params.mixer;
    const bool anySolo = ssolo::anySoloInForce( root );

    for( STrack *t : closure.ordered ) {
        twLiveTrackPlan tp;
        tp.name     = t->getSName().toStdString();
        // Proposal 60 M10: the identity a delay line's history is carried by.
        tp.key      = (std::uint64_t)(std::uintptr_t) t;
        tp.channels = (idx_t) t->getChannels();
        if( tp.channels < 1 ) tp.channels = 1;
        collectInserts( t, tp );
        if( t->gainStageComponent() )
            tp.gain = t->gainStageComponent()->envelope();
        if( auto r = std::dynamic_pointer_cast<twRewire>( t->getRootComponent() ) )
            tp.channelMap = r->channelMap();
        // QBX-434: a member only an audition hold put here is CONSTRAINED.
        tp.unaligned = closure.isHeldOnly( t );
        const bool outside = closure.isOutsideMaster( t );
        if( outside ) {
            tp.sequenced = false;
            holdGainStatic( tp.gain );
        }

        // ONLY an AUDIO source gets an input. An instrument track driven live
        // from MIDI is design section 3 case (ii): slot 0 is a generator and
        // the slot's audio input is silence, so asking for one here would open
        // the machine's microphone for a track that never wanted it.
        if( closure.hearsAudioInputOf( t ) )
            tp.input = sourceFor ? sourceFor( t ) : nullptr;

        // The children. A child track in the closure is a LIVE child (already
        // in the vector, because the order is deepest-first); an audible child
        // that is NOT is a FROZEN input, read by position out of its own root
        // pages. The readahead re-roots a demand at each of those (SLiveMonitor).
        for( SLink *lk : t->childLinks() ) {
            if( !lk ) continue;
            STrack *child = dynamic_cast<STrack *>( &lk->getSObject() );
            if( !child ) continue;
            auto it = indexOf.find( child );
            if( it != indexOf.end() ) {
                tp.liveChildren.push_back( it->second );
            } else if( !outside && ssolo::isLaneAudible( root, child, anySolo ) ) {
                // An arrangement's unarmed children are NOT summed here: they
                // sound from its capture, and their pages are in the
                // arrangement's domain, not the transport's (QBX-286).
                tp.frozenInputs.push_back( child->getRootComponent() );
            }
        }

        indexOf[t] = (int) plan->tracks.size();
        plan->tracks.push_back( std::move( tp ) );
    }

    // THE TOP OF THE CLOSURE. One top-level member under a linear master is
    // the whole plan: the RT adds its ring straight onto the root page. More
    // than one -- or a master that is NOT a unity sum with an identity map --
    // needs a node that sums them, and that node is shaped exactly like a
    // folder: no input, no inserts, unity gain, its members as liveChildren.
    // Under Closure it additionally reads every UNARMED top-level track's
    // frozen root, which IS "the pump renders the master" (design D3).
    // THE CLICK (proposal 21 L5, design D1). One synthetic track, appended
    // AFTER every closure member so the topological order finalize() checks
    // still holds, with no input device, no inserts, unity gain and an identity
    // map. It owns no STrack, is in no `indexOf`, and nothing above ever asks
    // whether it is armed - which is exactly why it perturbs nothing.
    int metroIndex = -1;
    if( params.metronome ) {
        twLiveTrackPlan m;
        m.name     = "metronome";
        m.channels = params.width < 1 ? 1 : params.width;
        m.input    = params.metronome;
        // Proposal 60 M10: a function of position, so it is aligned by WHERE
        // it is pulled (pos - D at the output), never by a delay line.
        m.positional = true;
        m.key        = kKeyMetronome;
        metroIndex = (int) plan->tracks.size();
        plan->tracks.push_back( std::move( m ) );
    }

    int masterOut = -1;
    if( closure.topLevel.empty() ) {
        // NO MASTER MEMBER: the master half is the click, if there is one.
        // Since QBX-286 that is not only the metronome-only lane: a closure
        // whose members are all held by ARRANGEMENT roots has an empty
        // (master-only) topLevel too, and its output is the nodes below.
        masterOut = metroIndex;
    } else {
        const bool needSum = closure.topLevel.size() > 1 || !plan->masterLinear
                             || metroIndex >= 0;
        if( !needSum ) {
            masterOut = indexOf[closure.topLevel.front()];
        } else {
            twLiveTrackPlan master;
            master.name     = plan->masterLinear ? "live sum" : "master";
            master.channels = params.width < 1 ? 1 : params.width;
            master.key      = plan->masterLinear ? kKeyLiveSum : kKeyMaster;
            for( STrack *t : closure.topLevel ) master.liveChildren.push_back( indexOf[t] );
            if( metroIndex >= 0 ) master.liveChildren.push_back( metroIndex );
            if( !plan->masterLinear ) {
                for( SLink *lk : params.mixer->childLinks() ) {
                    if( !lk ) continue;
                    STrack *t = dynamic_cast<STrack *>( &lk->getSObject() );
                    if( !t || closure.contains( t ) ) continue;
                    if( ssolo::isLaneAudible( root, t, anySolo ) )
                        master.frozenInputs.push_back( t->getRootComponent() );
                }
                if( masterRoot ) master.channelMap = masterRoot->channelMap();

                // AC3.2 -- THE MASTER NODE CARRIES THE MASTER LANE'S OWN CHAIN.
                // Absent until M3, and its absence is the whole reason Closure
                // could not be wired: the node summed the closure and the frozen
                // siblings and then applied NOTHING, so the pump's output was the
                // arrangement WITHOUT the master processing the frozen root page
                // had already had. The two halves would not have matched even with
                // the doubling fixed.
                //
                // Read through the same helpers an ordinary track uses, so a
                // master insert behaves exactly as a track insert does -- including
                // the null-processor rule that keeps a chain's shape while a plugin
                // is missing.
                if( STrack *lane = params.mixer->masterLane() ) {
                    collectInserts( lane, master );
                    if( lane->gainStageComponent() )
                        master.gain = lane->gainStageComponent()->envelope();
                }

                TW_LOGW( "shell",
                         "[LIVE] master is not a linear identity (%s): the pump "
                         "renders it and the RT pops the ring only",
                         shape.reason );
            }
            masterOut = (int) plan->tracks.size();
            plan->tracks.push_back( std::move( master ) );
        }
    }

    // THE ARRANGEMENTS (QBX-286), straight out: one node per arrangement root,
    // shaped like the master node -- its members as liveChildren, its OWN
    // master lane's inserts, fader and channel map -- and summed AFTER the
    // master's half, so the master's chain is never applied to them.
    std::vector<int> outs;
    if( masterOut >= 0 ) outs.push_back( masterOut );
    for( const SLiveClosure::Arrangement &a : closure.arrangements ) {
        if( !a.mixer || a.topLevel.empty() ) continue;
        twLiveTrackPlan node;
        node.name      = "arrangement " + a.name.toStdString();
        node.channels  = params.width < 1 ? 1 : params.width;
        node.key       = (std::uint64_t)(std::uintptr_t) a.mixer ^ kKeyArrangementTag;
        node.sequenced = false;
        for( STrack *t : a.topLevel ) node.liveChildren.push_back( indexOf[t] );
        if( STrack *lane = a.mixer->masterLane() ) {
            collectInserts( lane, node );
            if( lane->gainStageComponent() )
                node.gain = lane->gainStageComponent()->envelope();
            holdGainStatic( node.gain );
        }
        if( const std::shared_ptr<twRewire> r = a.mixer->masterRewireComponent() )
            node.channelMap = r->channelMap();
        outs.push_back( (int) plan->tracks.size() );
        plan->tracks.push_back( std::move( node ) );
    }
    if( outs.empty() ) return nullptr;
    if( outs.size() == 1 ) {
        plan->outputTrack = outs.front();
    } else {
        twLiveTrackPlan sum;
        sum.name         = "live output";
        sum.channels     = params.width < 1 ? 1 : params.width;
        sum.key          = kKeyLiveOutput;
        sum.liveChildren = outs;
        plan->outputTrack = (int) plan->tracks.size();
        plan->tracks.push_back( std::move( sum ) );
    }

    // QBX-438: THE FLUX - the flipping top-level members, only where their
    // path to the output is a unity sum (a linear master: the "live sum" and
    // "live output" nodes). finalize() drops the output itself.
    if( plan->masterLinear && !params.flux.empty() ) {
        std::vector<const STrack *> in;
        for( const STrack *t : params.flux ) {
            if( std::find( closure.topLevel.begin(), closure.topLevel.end(), t )
                == closure.topLevel.end() ) continue;
            auto it = indexOf.find( t );
            if( it == indexOf.end() ) continue;
            plan->fluxTracks.push_back( it->second );
            in.push_back( t );
        }
        plan->fluxTag = fluxTagOf( in );
    }

    // QBX-454: THE TAIL TRACKS - departing TOP-LEVEL members only (they share
    // the output's sum, which is where the pump plays the tail's buffer).
    // finalize() derives the mask and drops a set that does not share it.
    for( const STrack *t : params.tail ) {
        if( std::find( closure.topLevel.begin(), closure.topLevel.end(), t )
            == closure.topLevel.end() ) continue;
        auto it = indexOf.find( t );
        if( it == indexOf.end() ) continue;
        plan->tailTracks.push_back( it->second );
    }

    // PROPOSAL 60 M10: the live lane's latency (D3, D14), from the values the
    // graph published -- each insert's cached latency, each frozen root's
    // path -- and then the delay lines it needs, sized against the plan the
    // pump holds so a tap that moves can be crossfaded.
    // QBX-434: a plan that exists ONLY for audition holds keeps D at what it
    // is with no plan at all, 0 - a key press never moves the backing.
    bool anyAligned = params.metronome != nullptr;
    for( const STrack *t : closure.sources )
        if( !closure.isHeldOnly( t ) ) anyAligned = true;
    plan->computeLatency( params.constrain, !anyAligned );
    plan->fadeFrames = params.fadeFrames;
    if( !plan->finalize( params.previous ) ) return nullptr;
    return plan;
}
