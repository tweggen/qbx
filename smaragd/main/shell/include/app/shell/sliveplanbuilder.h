#ifndef _SLIVEPLANBUILDER_H_
#define _SLIVEPLANBUILDER_H_

#include <functional>
#include <memory>
#include <vector>

#include <QString>

#include "app/objects/track/strack.h"   // STrack::MonitorMode (a nested enum)
#include "tw/core/twtypes.h"
#include "tw/playback/twliveplan.h"

class SObject;
class SStdMixer;

/**
 * THE LIVE CLOSURE and THE PLAN BUILDER (proposal 21 L1b, design D1/D3/D9).
 *
 * The closure is "every component downstream of a live-owned track up to the
 * OUTPUT": the armed track itself, then every folder above it, up to the
 * master. It is computed by WALKING the model on the main thread — the same
 * argument `sinstruments::collectInstrumentTracks` and `SMidiOutPump::
 * collectTracks` make: a registration list has to be poked from everywhere a
 * track can be reparented, and solo/arm/monitor are global questions anyway.
 *
 * THE ORDER IS PART OF THE CONTRACT. `twLivePlan::finalize()` proves that
 * every `liveChildren` index is strictly less than its parent's, because the
 * pump renders the vector front to back and a parent sums buffers its children
 * have already written. Emitting by DECREASING DEPTH gives that for free.
 */
/**
 * ONE armed MIDI track and the processor its notes actually reach (proposal 21
 * L2, design D4 / section 3 case (iii)).
 *
 * `armed` is the track carrying `trackInput=midi:… | keyboard`; `consumer` is
 * the track whose SLOT 0 is the instrument that will sound it — itself when it
 * has one, otherwise the nearest ancestor it bubbles its events up to. The
 * distinction is the whole of the folder-drum-machine case: the child is a MIDI
 * SOURCE, the folder is the live INSTRUMENT, and it is the FOLDER that leaves
 * the frozen sum.
 */
struct SLiveMidiFeed {
    STrack *armed    = nullptr;
    STrack *consumer = nullptr;
    QString port;              // portable NAME; "keyboard" is one
    int     channel  = -1;     // 0-based; -1 == any

    bool operator==( const SLiveMidiFeed &o ) const
    {
        return armed == o.armed && consumer == o.consumer && port == o.port
               && channel == o.channel;
    }
    bool operator!=( const SLiveMidiFeed &o ) const { return !( *this == o ); }
};

/// An ARMED track that is NOT a live source, and why (QBX-292). Before this
/// every such skip was silent, and a user whose armed instrument played
/// nothing had no way to tell which of five conditions it was.
struct SLiveSkip {
    STrack *track = nullptr;
    QString reason;
};

struct SLiveClosure {
    /**
     * THE METRONOME (proposal 21 L5, design D1). It is not a track and owns no
     * track, so it is a FLAG rather than a member: a live lane exists iff
     * `armed u monitor u metronome`, and the click joins the plan at the
     * OUTPUT as a synthetic source with no processors and unity gain.
     *
     * Keeping it out of `ordered` is what leaves the whole arm/disarm protocol
     * untouched - nothing is retired, nothing is live-owned, no plug is nulled
     * - so a metronome-only lane cannot change one byte of what the frozen
     * graph produces. That is the property `metronome_render_identity` gates.
     */
    bool metronome = false;

    /// Every member, children before parents.
    std::vector<STrack *> ordered;
    /// The subset that has a live INPUT (the armed / monitoring tracks).
    std::vector<STrack *> sources;
    /// The MIDI half of `sources` (proposal 21 L2). A feed's `consumer` is in
    /// `sources`; its `armed` track may not be a member at all.
    std::vector<SLiveMidiFeed> midiFeeds;
    /// The armed tracks this plan leaves out, each with its reason (QBX-292).
    /// Diagnostics only: NOT part of any set comparison, so a reason changing
    /// never republishes a plan.
    std::vector<SLiveSkip> skipped;
    /// The members that are direct children of the root mixer — the TOPMOST
    /// ones by construction, which is why the mixer's exclusion rule is simply
    /// "in the closure ⇒ null the plug".
    std::vector<STrack *> topLevel;

    /**
     * THE ARRANGEMENT HALF (QBX-286). An armed track inside an arrangement is
     * heard STRAIGHT OUT (the author's answer of 2026-11-09): through its own
     * chain, the arrangement's folders and the ARRANGEMENT's master lane, and
     * then onto the device output after the master's chain - wherever, and
     * whether, the arrangement is placed.
     *
     * Its members are in `ordered`/`sources`/`midiFeeds` like any other, so
     * every ownership, retire and exclusion loop covers them unchanged; this
     * says which root holds them. `topLevel` above stays MASTER-only, because
     * it is what the master's exclusion and its epoch gate are about.
     */
    struct Arrangement {
        SStdMixer            *mixer = nullptr;
        QString               name;
        std::vector<STrack *> topLevel;   // its direct children in the closure
    };
    std::vector<Arrangement> arrangements;
    /// Every member held by an arrangement root rather than the master.
    std::vector<STrack *> outsideMaster;
    bool isOutsideMaster( const STrack *t ) const;

    /// No lane at all. The metronome counts: it is the one member of the live
    /// set that is not a track.
    bool empty() const { return ordered.empty() && !metronome; }
    /// Is there anything the INPUT DEVICE is needed for? A metronome-only lane
    /// needs no microphone, and opening one would be a surprise.
    /// An audition hold's member (QBX-434) is no reason to open one: the
    /// piano roll's keyboard audition plays an instrument, never a microphone.
    bool needsInput() const;
    bool contains( const STrack *t ) const;

    /**
     * THE KEYBOARD AUDITION'S HOLDS (QBX-434, shell inv. 101). Each held
     * EDITED track (the one whose clip the piano roll edits) and the track
     * whose slot 0 sounds its notes - its consumer, by the same rule a live
     * MIDI feed's is found. A consumer that is not otherwise a source joins
     * `sources` for the hold, and every member that only a hold put in the
     * closure is in `heldOnly`: the plan treats those as CONSTRAINED
     * (twLiveTrackPlan::unaligned), so a key press never moves D.
     */
    struct Audition {
        STrack *edited   = nullptr;
        STrack *consumer = nullptr;
        bool operator==( const Audition &o ) const
        { return edited == o.edited && consumer == o.consumer; }
    };
    std::vector<Audition> auditions;
    std::vector<STrack *> heldOnly;
    bool isHeldOnly( const STrack *t ) const;
    bool isAuditionConsumer( const STrack *t ) const;

    /**
     * IS `t`'S OWN AUDIO INPUT ATTACHED BY THIS PLAN? An `audio:` track that
     * is one of the `sources`. The plan builder asks exactly this before it
     * gives a plan track its input (SLivePlanBuilder::build), so a track
     * answered `true` here is one whose microphone the pump sums.
     */
    bool hearsAudioInputOf( const STrack *t ) const;
    /**
     * IS `t`'S INPUT BEING MONITORED BY THIS PLAN (QBX-143)? Its audio input
     * is attached (above), or it is the ARMED end of a MIDI feed, whose notes
     * reach its consumer's instrument. Not membership: a folder above a
     * source is a member without an input of its own, and a MIDI child that
     * bubbles into a folder instrument is monitored without being one.
     *
     * The track head's monitor speaker is lit by this, through
     * SLiveMonitor::isInputMonitored -- the closure computeClosure() built,
     * never the rule worked out a second time.
     */
    bool monitorsInput( const STrack *t ) const;
};

namespace sliveplan {

/**
 * Read the master lane's chain state off a mixer, for `checkMasterShape`
 * (proposal 45 M2 / D4a).
 *
 * ONE spelling, shared by the plan builder and SLiveMonitor. Both ask the same
 * question on every plan build and every refresh; two copies would be two
 * chances for the refusal and the plan to disagree about whether monitoring is
 * legal — and the disagreement would be silent, because the plan is what the
 * RT reads and the refusal is what the user sees.
 */
twlive::twMasterChainState masterChainStateOf( const SStdMixer *mixer );

/**
 * Does a lane's monitor mode take effect on its own, or only once the lane is
 * ARMED (QBX-260)? The per-user `SOpt::MonitorArming` option, as an enum, so
 * nothing below the shell parses the stored string.
 */
enum class MonitorArming {
    ArmedOnly,   ///< `{armed && monitorEffective}` alone. The default.
    Any,         ///< ...plus `{monitorMode == on}`. The pre-QBX-260 rule.
};

/**
 * The live set: `{armed && monitorEffective}`, plus `{monitorMode == on}`
 * when `arming` is `Any`, closed upward to the master (design D9, narrowed by
 * QBX-260).
 *
 * An arm that came out of a PROJECT FILE is no different from one made in
 * this session (QBX-382, replacing design D9's inert loaded arm): the load
 * itself disarms every AUDIO-input track (a post-load pass in objects/track,
 * so a loaded project still never opens the microphone), and what is left
 * armed -- an instrument track -- is live at once.
 *
 * `userDefault` is the per-user default monitoring (QBX-141,
 * `SLiveMonitor::defaultMonitorMode()`), which a track whose mode is Default
 * follows: every mode test below asks the RESOLVED mode, so a Default track
 * is in or out of the set exactly as the explicit mode it resolves to would
 * be, and a change of the option is a change of the set (shell inv. 99).
 *
 * `arming` is the per-user `SOpt::MonitorArming` policy. Under the default
 * `ArmedOnly` a monitor mode is inert until the lane is armed: the second
 * term is dropped entirely, which is the only route by which a lane used to
 * become live -- opening an input, taking its plugins live-owned, publishing
 * a plan -- without the user ever arming it. `monitorEffective` already
 * answers true for mode On, so the armed half still covers "armed, monitor
 * on"; nothing about an ARMED lane changes.
 *
 * Since L2 both halves are live. An `audio:` track is a source in its own
 * right; a `midi:`/`keyboard` track contributes its CONSUMER (design D4) —
 * itself when it holds the instrument, its folder when it bubbles its events
 * up to one. A MIDI track whose notes would reach no instrument at all is
 * still not a source: excluding it would trade the arrangement for silence.
 */
SLiveClosure computeClosure( SObject *rootMixer, bool playing, bool recording,
                             MonitorArming arming,
                             STrack::MonitorMode userDefault,
                             const std::vector<const STrack *> &auditionHolds = {} );

/**
 * Add an ARRANGEMENT's closure to the master's (QBX-286). `part` is
 * computeClosure() run on the arrangement's own mixer, so its consumers, its
 * folders and its skips are that root's; its members are appended after
 * `into`'s, which keeps every root's deepest-first order intact. An
 * arrangement with no member contributes only its skips.
 */
void mergeArrangement( SLiveClosure &into, SStdMixer *mixer, const QString &name,
                       const SLiveClosure &part );

/**
 * Should the click be in the plan right now (proposal 21 L5, extended by the
 * "Click while recording" menu item)?
 *
 * `metronomeOn` is the project's own `SProjectProps::Metronome`; the click is
 * audible while the transport is PLAYING or RECORDING, which is what every
 * reference DAW does - a metronome ticking at a stopped playhead is a bug
 * report, not a feature. `countIn` overrides both: the count-in IS the stopped
 * transport's live lane, ticking down to the record start (design D2).
 *
 * `clickWhileRecording` is `SOpt::ClickWhileRecording` (per-user, default on):
 * while `recording` is true it is the SOLE authority on whether the ordinary
 * beat click sounds, independent of `playing` (recording implies the
 * transport is running). Unchecking it silences the click for the take
 * without touching the metronome switch itself, so plain playback keeps
 * clicking exactly as before.
 */
bool metronomeWanted( bool metronomeOn, bool playing, bool recording,
                      bool countIn, bool clickWhileRecording );

/// Does this track's `trackInput` name an audio device (the L1b half)?
bool isAudioInput( const STrack *t );
/// Does it name a MIDI port or the computer keyboard (the L2 half)?
bool isMidiInput( const STrack *t );
/**
 * The track whose SLOT 0 will sound `t`'s live notes: `t` itself when it has an
 * instrument, else the nearest ancestor it bubbles its events up to that has
 * one. Null when nothing would sound them — and a track with no consumer is
 * deliberately NOT a live source, because excluding it from the frozen sum
 * would trade the arrangement for silence (design D3's "silence is the worse
 * answer").
 */
STrack *midiConsumerFor( SObject *rootMixer, STrack *t );

/**
 * Every track on `t`'s event route that sends to a MIDI OUT port (QBX-434):
 * `t` itself, then each parent its events bubble up to, while they bubble -
 * STrack::bubblesEventsUp(), the rule STrack::eventFeed() applies. The piano
 * roll's audition sends a key to each, as playback sends the clip.
 */
std::vector<STrack *> midiOutRouteFor( SObject *rootMixer, STrack *t );

/// Is `t` a lane somewhere below `rootMixer` (QBX-434)?
bool holdsTrack( SObject *rootMixer, const STrack *t );

}  // namespace sliveplan

/**
 * Turns a closure into an immutable `twLivePlan`. Main thread only; the plan
 * is published to the pump with a single `setPlan()`.
 */
class SLivePlanBuilder
{
public:
    /// Where a source track's audio comes from. Returns null for a track the
    /// caller has no open device for — the plan then renders it as silence
    /// through its own inserts, which is honest and keeps the shape stable.
    using SourceFn = std::function<std::shared_ptr<twLiveInputSource>( STrack * )>;

    struct Params {
        SStdMixer *mixer        = nullptr;
        length_t   blockFrames  = 1024;
        int        sampleRate   = 48000;
        idx_t      width        = 2;
        bool       playing      = false;
        bool       recording    = false;
        offset_t   locator      = 0;
        std::uint64_t flipEpoch      = 0;
        std::uint64_t flipEpochPrime = 0;
        length_t   leadFrames    = -1;   // < 0 = the pump's default (2 blocks)
        /**
         * THE CLICK, as a live source (proposal 21 L5, design D1/D2). Non-null
         * adds ONE synthetic plan track at the output: no inserts, unity gain,
         * identity map, `input` = this. It is never a member of the closure
         * and never live-owns anything, so it cannot perturb the frozen graph.
         *
         * A render never sees it: `SLiveMonitor::suspendForRender()` drops
         * every lane, so there is no branch here for "is this a render".
         */
        std::shared_ptr<twLiveInputSource> metronome;
        /**
         * PROPOSAL 60 M10 (D3, D14, D15): SOpt::ConstrainDelayCompensation.
         * Off: the plan's backing delay D is its latest live path, so the
         * backing is heard with the monitored input. On: D = 0; the live paths
         * stay aligned with each other (the plan's delay lines are kept).
         */
        bool          constrain  = false;
        /** The crossfade, in project frames, the pump applies when a plan it
         *  adopts moves a delay line's tap or a frozen read offset (D12). */
        std::uint32_t fadeFrames = 120;
        /** The plan this one replaces (the pump's), for the delay lines'
         *  sizing (twLivePlan::finalize). Null on a first plan. */
        const twLivePlan *previous = nullptr;
        /**
         * QBX-438: the TOP-LEVEL members this plan's flip moves (an arm's
         * arriving ones, a disarm tail's departing ones). Under a linear
         * master whose output sums more than these, their share of the output
         * is written as the ring entry's flux layer (twLivePlan::fluxTracks),
         * so the epoch gate keeps the members that stay. Empty: no flux, the
         * gate applies to the whole entry.
         */
        std::vector<const STrack *> flux;
        /**
         * QBX-454 (design S, playback inv. 22): the DEPARTING top-level
         * members of a hand-back while playing, which the pump's tail worker
         * renders (twLivePlan::tailTracks). The pump renders none of them nor
         * anything below them; it plays the tail's buffer in their place. The
         * caller attaches the twLiveTail to the built plan. Empty: no tail.
         */
        std::vector<const STrack *> tail;
    };

    /// QBX-438: the tag that NAMES a flux set (order-free; 0 only for an
    /// empty set). The disarm cut compares it with a queued entry's, so the
    /// cut gates that entry's flux alone only when the flux is the departing
    /// members'.
    static std::uint64_t fluxTagOf( const std::vector<const STrack *> &set );

    static std::shared_ptr<twLivePlan> build( const SLiveClosure &closure,
                                              const Params &params,
                                              const SourceFn &sourceFor );
};

#endif // _SLIVEPLANBUILDER_H_
