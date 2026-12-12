
#ifndef _SOBJECT_H
#define _SOBJECT_H

#include <qobject.h>
#include "tw/graph/tw303aenv.h"
#include <qtextstream.h>
#include <QDomElement>
#include <QList>
#include <QPair>
#include <QSet>
#include <atomic>
#include <mutex>
#include <memory>
#include <optional>
#include "app/model/sautomationlane.h"
#include "app/model/ssendtap.h"
#include "tw/events/tweventclipset.h"
#include "tw/events/twfade.h"
#include "tw/pages/capture_page_pool.h"
#include "tw/schedule/revalidatable.h"

class QWidget;

class SClipWindow;
class twComponent;
class twRandomSource;
class SProject;
class SLink;
class SObjectRenderer;
class CaptureRevalidator;


/**
 * A lightweight, storage-agnostic view over a container's ordered SLink
 * children. Consumers iterate with a range-for
 * (`for( SLink *lk : obj->childLinks() )`) or index with at()/size(), and stay
 * decoupled from how the order is actually stored (an explicit list today, the
 * QObject child list historically). Order is owned by the container; QObject
 * parentage is only about lifetime.
 */
class SChildLinks {
public:
    using const_iterator = QList<SLink*>::const_iterator;
    explicit SChildLinks( const QList<SLink*> &list ) : list_( list ) {}
    const_iterator begin() const { return list_.cbegin(); }
    const_iterator end() const { return list_.cend(); }
    int size() const { return list_.size(); }
    bool isEmpty() const { return list_.isEmpty(); }
    SLink *at( int i ) const { return list_.at( i ); }
private:
    const QList<SLink*> &list_;
};


/**
 * What an object's material IS, independent of what windows or plays it
 * (proposal 37 D8b). Audio is sample data (and anything rendered from it);
 * Event is note/controller data. It decides which window type wraps a content
 * object (SClipWindow::wrapContent), and a take stack refuses to mix the two.
 *
 * Deliberately NOT a track kind: a track holds whatever clips it is given
 * (design D3), so nothing above the clip needs to branch on this.
 */
enum class SContentKind {
    Audio = 0,
    Event = 1
};


/**
 * Whether an object is a lane the PROJECT owns rather than the user
 * (proposal 45 D1).
 *
 * `None` is every ordinary track and is the default for every object. The
 * others are lanes that exist because the arrangement needs them to: the
 * post-sum master, a send destination, and the conductor lanes (tempo, time
 * signature, markers) that hang off the master.
 *
 * On SObject, and NOT a `dynamic_cast`, for the reason contentKind(),
 * resolveEventClip(), isMissing() and isLaneFragment() are: `app/model` has to
 * ask the question. The placement service (splacements) and the path resolver
 * (sobjectpath.h) both sit BELOW app/objects/track and cannot see a track
 * policy header, and they are exactly the two that must know.
 *
 * It must never be spelled as a conjunction of existing predicates. "A lane
 * that is not among its root's childLinks()" happens to describe the master
 * today and nothing else -- an ACCIDENT of there being one such lane so far,
 * and relying on an accidental agreement between two predicates is precisely
 * what proposal 41 M0 split isPathContainer()/isLane() up to stop doing.
 */
enum class SSystemRole {
    None = 0,
    Master = 1,
    Send = 2,
    Conductor = 3
};

/**
 * The ONE spelling of a system role in a project file, both directions.
 *
 * Beside the enum rather than on STrack because `app/model` writes it
 * (SObject::serializeSelfAttributes' neighbours live here) and app/persistence
 * reads it, and neither may include a track header. An unknown spelling reads
 * as `None` -- a forward-compatible file naming a role this build does not
 * have describes an ordinary track, which is the safe answer: it can be seen,
 * moved and deleted rather than being an untouchable lane nothing understands.
 */
inline const char *systemRoleToString( SSystemRole r )
{
    switch( r ) {
        case SSystemRole::Master:    return "master";
        case SSystemRole::Send:      return "send";
        case SSystemRole::Conductor: return "conductor";
        case SSystemRole::None:      break;
    }
    return "none";
}

inline SSystemRole systemRoleFromString( const QString &s, bool *ok = nullptr )
{
    if( ok ) *ok = true;
    if( s == QLatin1String( "master" ) )    return SSystemRole::Master;
    if( s == QLatin1String( "send" ) )      return SSystemRole::Send;
    if( s == QLatin1String( "conductor" ) ) return SSystemRole::Conductor;
    if( s == QLatin1String( "none" ) || s.isEmpty() ) return SSystemRole::None;
    if( ok ) *ok = false;
    return SSystemRole::None;
}


/**
 * This is QBX generic data container.
 * All data containers are children of the project object.
 * They linked together by SLink objects.
 *
 * All things marked as properties are user editable.
 */
class SObject
    : public QObject,
      public IRevalidatable   // engine-side revalidator contract (proposal 14)
{
    Q_OBJECT
    Q_PROPERTY( bool Solo READ isSolo WRITE setSolo )
    Q_PROPERTY( bool Muted READ isMuted WRITE setMuted )
    Q_PROPERTY( bool ArmedForRecording READ isArmedForRecording WRITE setArmedForRecording )
    Q_PROPERTY( double Volume READ getVolume WRITE setVolume )
    Q_PROPERTY( double Pan READ getPan WRITE setPan )
    Q_PROPERTY( double Delay READ getDelay WRITE setDelay )
    Q_PROPERTY( QString SName READ getSName WRITE setSName )
        
//Q_PROPERTY( type name READ getFunction [WRITE setFunction]
//            [STORED bool] [DESIGNABLE bool] [RESET resetFunction])


public:
    SObject( SProject* );
    virtual ~SObject();

    // WARNING: Returns reference. Will crash if parent is null.
    // CRITICAL: Destructors MUST use getProjectSafe() instead.
    // This method asserts if called during destruction (parent becoming invalid).
    SProject &getProject() const {
        Q_ASSERT_X(parent() != nullptr, "SObject::getProject",
                   "Parent project is null - destructor should use getProjectSafe()");
        return *(SProject *)parent();
    }

    // Safe accessor: returns pointer (may be null) for use during destruction.
    // Destructors MUST use this instead of getProject() to handle the case
    // where the SObject is being destroyed while its parent is invalid.
    SProject *getProjectSafe() const;

    virtual int serialize( QTextStream & );
    virtual int readPreChildrenAttributes( QDomElement &element );
    virtual int readPostChildrenAttributes( QDomElement &element );

    /**
     * Return the DSP root component from the SObject.
     * Its outputs may be connected in various ways, as the SObject
     * may be included at different parts of the entire arrangement.
     */
    virtual std::shared_ptr<twComponent> getRootComponent() = 0;

    /**
     * If this object is backed by random-access sample data, return that source
     * (proposal 07). Consumers use it to mint independent readers and to read
     * statelessly (e.g. preview rendering) without disturbing any play cursor.
     * The default returns NULL: most objects are not random-access sources.
     */
    virtual twRandomSource *getRandomSource() { return NULL; }

    /**
     * Return a widget suitable for full-screen editing this SObject.
     */
    virtual QWidget *getDetailEditWidget( QWidget *parent=NULL ) = 0;
    /**
     * Don't know what, but provided...
     */
    virtual QWidget *getInlineEditWidget( QWidget *parent=NULL ) = 0;
    
    virtual SObjectRenderer *getInlineRenderer() = 0;        

    /**
     * Seek the underlying twComponents to a given point, so that subsequent
     * playback will start there.
     * This method is provided inside the objects to facilate different underlying
     * interfaces.
     */
    virtual int seekTo( offset_t );

    /**
     * Map a clip-relative timeline position into this object's root component's
     * own position domain. Tracks compute clip-relative positions; a windowed
     * clip (SCut) plays a reader over the SOURCE material, so its slip offset
     * (grain-stretched as needed) must be folded in before the component is
     * seeked or page-frozen. Default is the identity: most objects' root
     * components are already clip-relative. Consumed via twView (see STrack).
     */
    virtual offset_t mapTimelineToComponentPos( offset_t off ) { return off; }

    /**
     * Proposal 19 Inv-1: resolve, from ONE structural snapshot, both the root
     * component to freeze/seek AND the timeline→component position mapping. For
     * a windowed clip (SCut/STakeStack) the component identity (built reader vs
     * shared content source) and the slip mapping both depend on the lazily
     * built reader; resolving them in separate getRootComponent() /
     * mapTimelineToComponentPos() calls can straddle a concurrent reader build
     * and disagree (the takes_group_broadcast race class). Overriders compute
     * both under one lock. The default is safe for objects whose mapping is the
     * identity and whose component is stable. Consumed via twView (see STrack).
     */
    virtual twResolvedClip resolveClip( offset_t off )
    { return twResolvedClip{ getRootComponent(), mapTimelineToComponentPos( off ) }; }

    /**
     * Proposal 60 M7 (QBX-412), D8: whether this object, placed as a CLIP,
     * plays a reader (a sample, a grain source, or the CAPTURE of a
     * container, which stores aligned pages) and is therefore a latency
     * SOURCE to the clip sum it sits in: path 0, whatever getRootComponent()
     * answers before the reader is built. The track hands it to
     * twTrackMix::insertClip. Default false: a folder's child track is real
     * graph latency, aligned by the clip sum. SCut and STakeStack say true.
     */
    virtual bool isLatencySource() const { return false; }

    /**
     * The EVENT twin of resolveClip (proposal 37 §4.2): the frame-domain event
     * sequence this clip contributes, plus the clip-relative position map the
     * track's twEventClipSet enumerates it through. The default returns an
     * empty record, which the clip set reads as "nothing to collect".
     *
     * It lives on SObject, not on a MIDI type, so `app/objects/track` can route
     * an event clip into its clip set without depending on `app/objects/midi`
     * (design §3.5: the track consults MIDI-ness only through contentKind()).
     * Resolved ONCE per collect, at the window start, exactly as twView::resolve
     * is for audio.
     */
    virtual twEventClipResolved resolveEventClip( offset_t clipPos )
    { (void) clipPos; return twEventClipResolved{}; }

    /**
     * The RESIDUAL event feed a clip contributes when PLACED (proposal 41
     * D4/M3), as distinct from resolveEventClip() above: a plain event clip
     * IS its own content, but a container that has no track identity (a lane
     * fragment) consumes nothing, so its whole event feed is residual and
     * must bubble into whatever track the placement sits on.
     *
     * The base default JOINS contentKind() and resolveEventClip() — for
     * ordinary Event-kind content this is already the right answer, so only a
     * content kind that is NOT itself Event but still carries events (a
     * fragment, via its SCut window) needs to override. It lives here, not on
     * a fragment-specific type, for the same reason contentKind() and
     * resolveEventClip() do: the track routes without knowing the subclass
     * (design 37 §3.5, extended by 41 D4).
     *
     * `clipPos` is unused by every override to date (SMidiCut's
     * resolveEventClip ignores it too) — the returned `map` carries the
     * slip/loop translation, not the argument.
     */
    virtual twEventClipResolved resolveEventFeed( offset_t clipPos )
    {
        return contentKind() == SContentKind::Event ? resolveEventClip( clipPos )
                                                      : twEventClipResolved{};
    }

    /**
     * True for a container whose own audio sum is EMPTY right now — a pure-
     * event lane fragment, or one with no children at all (proposal 41 D7/M4).
     * `SCut::buildCapture_` treats any no-random-source content as container-
     * backed and renders it into a snapshot on the UI thread; over a fragment
     * with no audio children that render is guaranteed silence, bought at
     * tens of milliseconds. Default false — everything before proposal 41
     * either has a random source or is a real audio-summing container.
     */
    virtual bool isPureEventContent() const { return false; }

    /**
     * One step of a WINDOW, for a position walk (proposal 09 §15).
     *
     * A window (a cut, a take stack) does not place its content by a start
     * time the way a container places a child link: it applies its own slip,
     * loop fold and stretch. So a walk that converts a position in THIS
     * object's timeline into a position in the material underneath it has to
     * ask the window, and this is where it asks.
     *
     * `clipRel` is a position in this object's own domain (already relative to
     * this object's start); on success `content` is the object the material
     * actually lives in and `pos` is the position IN THAT OBJECT. False means
     * "not a window" — the caller then walks childLinks() by start time, which
     * is what an ordinary container wants.
     *
     * It lives on SObject for the reason contentKind() and resolveEventClip()
     * do: the walk is in the MODEL and may not depend on `app/objects/cut`.
     * Read-only and non-blocking BY CONTRACT — a repaint calls it, so it must
     * never build a capture, acquire a reader or block on the object mutex
     * (main/timeline/CONTRACT.md inv. 1). SCut's override therefore takes the
     * try-lock snapshot, never getSnapshotBlocking().
     *
     * THE TRAVERSAL FIELDS (proposal 58 R0) are what a recorder needs to
     * land a pass and a cursor never needed. Their defaults describe an
     * identity step, so a window that does not fill them answers honestly:
     *
     * - `unitRate`: `pos` advances exactly 1:1 with `clipRel` (no stretch, no
     *   warp). False means the step maps through a time map, and a frame of
     *   the caller is not a frame of the content.
     * - `loops`/`regionA`/`regionB`: the span of `content` THIS traversal
     *   covers — the loop span when `loops`, else the window's span.
     *   `regionB < regionA` = unknown.
     */
    struct SWindowStep {
        SObject *content = nullptr;
        offset_t pos     = 0;
        bool     unitRate = true;
        bool     loops    = false;
        offset_t regionA  = 0;
        offset_t regionB  = -1;
    };
    virtual bool windowStep( offset_t clipRel, SWindowStep &out ) const
    { (void) clipRel; (void) out; return false; }

    /**
     * True for containers the index-path search may descend into (proposal
     * 41 D3: PATH DESCENT, not lane-ness). Path RESOLUTION follows explicit
     * indices and needs no flag; this only scopes the reverse search
     * (pathOf) exactly as the historical dynamic_cast<STrack*> did, and it
     * is also the general "may this be windowed as an asset / does this
     * childLink hold a nested container rather than a leaf clip" test used
     * throughout objects/track, objects/cut and objects/mixer.
     *
     * Until proposal 41 M1 every override of this was ALSO a lane (STrack,
     * SStdMixer), so callers that actually wanted "is this a lane" (solo,
     * mute, edit groups, arm, the active-lane map) read this flag too, and
     * the two meanings agreed by accident. M1 introduces the first
     * container that is NOT a lane (SLaneFragment: a path container with no
     * track identity — no fader, no inserts, no instrument, no solo, no
     * arm), so the accident stops holding. Lane STATE lives on isLane()
     * below; this flag stays purely about tree descent / "is this a
     * container, not a leaf". A lane answers both true; a fragment answers
     * this one true and isLane() false.
     */
    virtual bool isPathContainer() const { return false; }

    /**
     * True for objects that carry LANE state: solo, mute, edit-group
     * membership, arm-for-recording, and the active-lane / playhead-map
     * entries that key off a lane rather than off any path container
     * (proposal 41 D3). Every lane is a path container (it must be
     * descended into to resolve its own children's paths), but not every
     * path container is a lane — a fragment (proposal 41 M1) holds clip
     * links and answers isPathContainer() true, yet has no track identity
     * at all, so it must never be consulted for solo/mute/edit-group/arm:
     * doing so would let a fragment-internal flag darken lanes across the
     * whole project the fragment happens to be placed into.
     *
     * Defaults false. STrack and SStdMixer override it true, exactly as
     * they override isPathContainer() true — the two happened to answer
     * identically before proposal 41 and are now two separate questions
     * asked for two separate reasons.
     */
    virtual bool isLane() const { return false; }

    /**
     * True for a PACKED LANE FRAGMENT -- the container `pack-clips` mints and
     * `unpack-clips` takes apart (proposal 41 M1/M2).
     *
     * On the base class for exactly the reason contentKind(),
     * resolveEventClip() and isLiveRecording() are: the ARRANGER has to ask
     * the question (its context menu offers Unpack only over a fragment
     * placement) and `app/timeline` deliberately has no edge to
     * `app/objects/fragment` -- the tag chip already reads a fragment's name
     * through the type-agnostic SClipWindow interface for the same reason.
     *
     * NOT spelled `isPathContainer() && !isLane()`, which is true of a
     * fragment today and reads like a test for one. That conjunction is an
     * ACCIDENT of there being exactly one non-lane container so far, and
     * relying on an accidental agreement between two predicates is precisely
     * what proposal 41 M0 split them up to stop doing.
     */
    virtual bool isLaneFragment() const { return false; }

    /**
     * This object's SYSTEM ROLE (proposal 45 D1). `None` for everything the
     * user made; see SSystemRole above for why this lives here and why it may
     * not be derived from any other predicate.
     *
     * Immutable for the life of the object: a lane does not become the master.
     */
    virtual SSystemRole systemRole() const { return SSystemRole::None; }

    /** Convenience: is this a lane the project owns? */
    bool isSystemLane() const { return systemRole() != SSystemRole::None; }

    /**
     * VIEW state: whether the arranger draws a lane for this object
     * (proposal 45 D8). System lanes are constructed hidden; everything else
     * is visible.
     *
     * **Hidden is a VIEW property and NEVER an audio one.** A hidden master
     * lane is fully in the signal path. That needs saying out loud, because
     * isLiveOwnedLane(), ssolo::isLaneAudible() and STrack::isCollapsed() are
     * three existing flags that look like they might mean "not heard" and do
     * not.
     *
     * Serialized only when true, the `collapsed` discipline -- with one
     * deliberate departure recorded in proposal 45 D8: `collapse-track` is a
     * direct model write, while hiding IS undoable, because hiding a lane that
     * carries inserts and automation is closer to an arrangement edit than to
     * a fold.
     */
    bool isHidden() const { return hidden_; }
    void setHidden( bool h ) { hidden_ = h; }

    /**
     * May a CLIP be placed on this object (proposal 45 D6)?
     *
     * False for every system lane: a master track must not directly carry
     * sample or event material, though it may carry child lanes. Consulted at
     * ONE narrow seam, `splacements::placementLaneAt()` -- deliberately NOT at
     * `splacements::laneAt()`, which has 71 call sites across 45 files and is
     * the general lane resolver for `set-track-volume`, `arm-track` and the
     * automation verbs. A refusal there would break the master fader proposal
     * 45 exists to ship.
     */
    virtual bool acceptsClips() const { return true; }

    /**
     * SYSTEM-LANE ADDRESSING (proposal 45 D9), the two directions.
     *
     * A system lane is deliberately NOT among its root's childLinks() (see
     * SStdMixer::masterLane() for why that is forced), so an index path cannot
     * reach it. It is addressed instead by a NEGATIVE index step -- the
     * sentinels in app/model/sobjectpath.h -- and these two virtuals are how
     * the generic path code resolves one without knowing what a mixer is.
     *
     * `systemLaneAt` answers a negative step; `systemLaneSentinelOf` is its
     * inverse, returning 0 when `lane` is not a system lane of ours. The
     * inverse is not optional: `strackpath::pathOf()` walks childLinks() and
     * would otherwise return {} for the master lane -- which is ALSO the
     * address of the root itself, and every track head derives its commit
     * address that way. A fader that moves and commits to the wrong object is
     * worse than one that refuses.
     */
    virtual SObject *systemLaneAt( int sentinel ) const
    { (void) sentinel; return nullptr; }
    virtual int systemLaneSentinelOf( const SObject *lane ) const
    { (void) lane; return 0; }

    /**
     * The index k of the SEND lane called `name`, or -1 (proposal 45 M7).
     *
     * On the base class rather than on SStdMixer for the reason contentKind()
     * and resolveEventClip() are: app/model's own path resolver has to ask the
     * question without knowing what a mixer is, and it may not include one.
     * The index is the addressing -- sentinel `-2 - k` names it -- so this is
     * how the surface spelling `$send:<name>` becomes a path step.
     */
    virtual int systemLaneIndexNamed( const QString &name ) const
    { (void) name; return -1; }

    /**
     * The kind of material this object carries (proposal 37 D8b). Audio by
     * default — every object that existed before event clips is audio, and a
     * container's kind is the kind of what it renders, which is audio too.
     * An event content object (SMidiSequence) and the window over it override.
     */
    virtual SContentKind contentKind() const { return SContentKind::Audio; }

    /**
     * True when this object is a PLACEHOLDER for an external file that could
     * not be loaded (see SPlainWave::setMissingWave). It has a duration, a
     * component and a path; what it does not have is audio.
     *
     * ON THE BASE CLASS for exactly the reason contentKind(),
     * resolveEventClip() and isLiveRecording() are: the CUT slice has to ask
     * this about its content without knowing which object slice that content
     * belongs to, and objects/cut has no edge to objects/wave.
     *
     * Load-bearing, not cosmetic. SCut treats "no random source" as
     * CONTAINER-BACKED and answers that by RENDERING the content into a
     * fixed-size capture — over a placeholder that is a full-length render of
     * silence, on the UI thread, once per clip. Measured on a project with
     * three unreachable samples: ~17 s of load, all of it producing zeros.
     */
    virtual bool isMissing() const { return false; }

    /**
     * Volume (dB) snapshot safe to take while audio runs / UI sliders move:
     * the read holds volumeMutex_ (the paint path races setVolume). Lets
     * renderers stay type-agnostic — the mutex was always SObject's, the
     * historical STrack cast in the waveform drawer was needless.
     */
    double volumeDbSnapshot() const;

    /**
     * The container's currently active/selected lane object (UI highlight),
     * or null. SStdMixer overrides with its selected track; generic so lane
     * renderers need no mixer type.
     */
    virtual SObject *activeLane() const { return nullptr; }

    /**
     * A column of ALTERNATIVE windows (a take stack) exposes its lanes here:
     * the window at `index`, or the ACTIVE one when index < 0. Null for
     * everything else, which is every object that is not a stack.
     *
     * It exists so a verb can address a take without naming STakeStack: a
     * slice at the rank of objects/cut (objects/midi) has no edge to it, and
     * the take rule is generic anyway - a stack is homogeneous by contentKind,
     * so whoever asks already knows what it will get back.
     */
    virtual SClipWindow *windowTakeAt( int index ) const
    { (void) index; return nullptr; }

    /**
     * The REST of that seam (proposal 21 L4), for the same reason and with the
     * same defaults: an object that is not a take column answers 0 / -1 /
     * null / nothing, and `add-midi-take` can build a column of EVENT takes
     * without `objects/midi` growing an edge to `objects/cut` (where
     * `STakeStack` lives). The stack is window-typed since proposal 37 D8b, so
     * everything below is already generic there - these are one-line
     * forwarders, not new behaviour.
     *
     * `insertWindowTake` returns the new take's link, or null when the column
     * REFUSED it (homogeneity: a stack of audio takes will not accept an event
     * window). Main thread only, like every other model mutation.
     *
     * ITS LAST TWO ARGUMENTS ARE THE TAKE'S EXTENT (plan 53 §4.1 / P3), and
     * they carry the defaults the concrete column already uses: `0` and `-1`
     * mean "at the start, the window's own duration", so every call written
     * before this widening keeps meaning exactly what it meant. They are the
     * ONLY route by which a caller that may not name the column type can give
     * a take an extent — `setTakeExtent` is not on this seam, and an event
     * take's extent has to be set AS IT IS INSERTED (`add-midi-take
     * atTicks=`/`extentTicks=`, D6 (a)), not patched afterwards.
     *
     * COLUMN FRAMES, like everything else on this seam. D6 (a) asks for the
     * event take's extent to live in TICKS, and it does — but not here: the
     * take's link is born `timebase=beats` for event content
     * (`SLink::defaultTimebaseFor`), so `set-tempo`'s `rederiveBeatsLinks`
     * moves the extent start with the bar and `SMidiCut`'s duration follows
     * `lengthTicks_`. The conversion happens once, in the verb, through THE
     * tempo map (POSITION_DOMAINS rule 7); the storage is already musical.
     */
    virtual int windowTakeCount() const { return 0; }
    virtual int activeWindowTakeIndex() const { return -1; }
    /**
     * Does this take column carry a COMP MAP (proposal 43 N2)?
     *
     * The kind-agnostic companion of the three above, and here for the same
     * reason they are: a caller that may not name `STakeStack` still has to
     * tell a plain column from a comped one. `objects/recplan`'s `snapshot()`
     * is that caller (QBX-188) — it classifies a lane for a recording plan and
     * sits at the rank of `objects/cut` rather than above it, so the concrete
     * column type is out of its reach. `SCut` forwards this to its content,
     * exactly as it forwards the take accessors, so the WRAPPED shape answers
     * for the column it windows.
     */
    virtual bool hasCompMap() const { return false; }
    /**
     * Take `index`'s EXTENT START, in the column's own frames.
     *
     * The extent LENGTH needs no accessor of its own — it is
     * `windowTakeAt(index)->duration()`, which this seam already reaches — but
     * the start lives on the take's LINK, and a caller that may not name the
     * column type cannot get at a link it does not own. `remove-midi-take` is
     * that caller: as `add-midi-take`'s inverse it has to hand the take's
     * extent back, and `add-take`/`remove-take` learned the same lesson on the
     * audio side ("they also carry a REMOVED take's extent back on undo;
     * without them the inverse of a `remove-take` on a partial take restored a
     * FULL-extent one").
     */
    virtual offset_t windowTakeExtentStart( int index ) const
    { (void) index; return 0; }

    /**
     * RE-DERIVE WHATEVER THIS OBJECT POSITIONS MUSICALLY, after a tempo edit.
     * Returns true when something moved.
     *
     * `SLink::rederiveStartTime()` is this for a placement, and the two are
     * called from the same loop (`set-tempo`'s `rederiveBeatsLinks`): a link
     * stores its position in ticks and re-derives its frames, and so, from
     * plan 53 P3, does an EVENT take column's comp map.
     *
     * It is on `SObject` for the reason `windowTakeAt` and `resolveEventClip`
     * are: `set-tempo` lives in `objects/midi` and may not name `STakeStack`
     * (`objects/cut`), and the question is generic anyway — "do you hold
     * anything whose frame position follows the bar?". The base answers no,
     * which is the right answer for everything that is not an event column.
     */
    virtual bool rederiveMusicalPositions() { return false; }
    virtual SLink *insertWindowTake( SClipWindow &window, int atIndex,
                                     offset_t extentStart = 0,
                                     length_t extentLen = -1 )
    { (void) window; (void) atIndex; (void) extentStart; (void) extentLen;
      return nullptr; }
    virtual void removeWindowTake( int index ) { (void) index; }
    virtual void setActiveWindowTake( int index ) { (void) index; }

    // --- automation lanes (proposal 37 P5, design §3.3) --------------------
    //
    // OWNER-HELD, NEVER AN SLink CHILD. They live on SObject rather than on the
    // four owner types (STrack / SPluginSlot / SCut / SMidiCut) for the same
    // reason resolveEventClip() does: a verb, the serializer and the testkit
    // must reach a lane without knowing which slice its owner belongs to, and
    // `main/actions` may not depend on `objects/*` at all. WHICH targets are
    // legal on WHICH owner is validated by the verbs, not by the storage.
    //
    // The lanes vector is only ever touched on the MAIN thread (every verb, the
    // loader and the serializer run there); what crosses to a freeze thread is
    // the immutable twAutomationCurve SNAPSHOT, handed to the consuming
    // component under ITS mutex (THREADING rule 2).

    /// The lane for `target` (ParamRef spelling), or null.
    SAutomationLane *automationLane( const QString &target ) const;
    /// The lane for `target`, creating it if absent. Null only when the target
    /// does not parse.
    SAutomationLane *ensureAutomationLane( const QString &target );
    /// Drop the lane. Returns true when one was there.
    bool removeAutomationLane( const QString &target );
    /// Every lane, in insertion order.
    QList<SAutomationLane *> automationLanes() const;
    bool hasAutomationLanes() const { return !automationLanes_.empty(); }

    // --- send taps (proposal 47 M0, design D2) ---------------------------
    //
    // Main-thread only, exactly like automationLanes_ above and for the same
    // reason. WHICH objects may legally carry a tap is the verbs' business,
    // not this class's — an audio tap on a MIDI lane is refused where it can
    // be announced (D6), never by the type of this member.
    const QList<SSendTap> &sendTaps() const { return sendTaps_; }
    bool hasSendTaps() const { return !sendTaps_.isEmpty(); }
    /// The tap addressing `dest`, or nullptr. Names are matched EXACTLY: a
    /// send lane's name is its address and `addSendLane` already refuses a
    /// collision, so a case-folding match here would invent an ambiguity the
    /// model does not have.
    const SSendTap *sendTap( const QString &dest ) const;
    /// Add, or REPLACE the tap that already addresses `tap.dest`. Replace
    /// rather than append: two taps from one source to one destination would
    /// sum the source into that bus twice, which is not a thing a user can
    /// mean. Returns false for an empty destination.
    bool setSendTap( const SSendTap &tap );
    bool removeSendTap( const QString &dest );

    /// The snapshot a consumer should use for `target`: null when the lane is
    /// absent, empty or Off — and "null" is the SCALAR path, which is what keeps
    /// a project with no lanes byte-identical (P5 AC6).
    std::shared_ptr<const twAutomationCurve>
        automationCurve( const QString &target ) const;

    /// The clip FADE this object carries — a BASE-CLASS SEAM, for the same
    /// reason `contentKind()` and `resolveEventClip()` are ones: the per-clip
    /// mix funnel (`STrack::refreshClipGainCurves`) must read it without
    /// knowing which window slice is in front of it, and `objects/track` may
    /// not depend on `objects/cut`. It used to `dynamic_cast<SCut*>` there,
    /// one line below an `automationCurve()` call doing the identical job
    /// generically — which is exactly the edge the layering gate rejects.
    ///
    /// A fade is AUDIO-specific, so the default is "no fade" and only `SCut`
    /// overrides it. That keeps it off `SClipWindow`, whose contract lists
    /// pitch, warp anchors and the grain params as deliberately absent for
    /// the same reason.
    virtual const twClipFade &clipFade() const;

    /// TRUE when this object applies its WINDOWS' OWN gain internally, so the
    /// per-clip mix funnel must NOT apply one on top (QBX-185).
    ///
    /// A BASE-CLASS SEAM for the same reason `clipFade()` is one: the funnel
    /// is `STrack::refreshClipGainCurves` (and `SLaneFragment`'s mirror of
    /// it), `objects/track` may not depend on `objects/cut`, and the question
    /// is about a take column.
    ///
    /// A take column that renders its comp map applies each take's own
    /// volume, pan, fade and gain envelope PER REGION, in `twCompColumn` —
    /// because the funnel cannot: it composes one entry per PLACEMENT, read
    /// from `SClipWindow::parametersOf`, i.e. from the ACTIVE take, while the
    /// column renders each region from whichever take the map selects. So for
    /// such a column the funnel pushes NEUTRAL values, or the active take's
    /// trim would be applied twice — once over its own regions by the column
    /// and once over the whole clip by the entry.
    ///
    /// It is FALSE for the degenerate column (no map, every take full), which
    /// never builds a `twCompColumn` at all and whose active take's trim must
    /// keep reaching the mix exactly as it always has. That is what keeps
    /// every project written before this change rendering byte for byte.
    ///
    /// It is also FALSE for a WRAPPED column's wrapper: `parametersOf` returns
    /// the wrapper's own window there, so the entry carries the WRAPPER's trim
    /// and the column carries each take's — two different values that compose
    /// as they should, which is what `set-clip-volume` on a wrapped column
    /// has always meant (it edits the wrapper).
    virtual bool appliesOwnWindowGain() const { return false; }

    /// A project property that a render reads changed (today: the playback
    /// auto-fade, from `sautofade::reapplyAll`). An object that PUBLISHES a
    /// model-derived snapshot for the render threads republishes it here, on
    /// the main thread, before the change's invalidation (QBX-420:
    /// `STakeStack`'s comp column). Default: nothing cached, nothing to do.
    virtual void projectRenderPropertiesChanged() {}

    /// Called AFTER a lane mutation, with the affected range in THIS object's
    /// own time domain. Owners override to push the new snapshot into their
    /// engine components and to stale exactly that range
    /// (invalidateRenderPathRange). The default does the invalidation only —
    /// correct for an owner with nothing to push.
    virtual void onAutomationChanged( SAutomationLane &lane,
                                      offset_t start, offset_t end );

    /// Copy `src`'s lanes onto this object, replacing whatever is here. Used by
    /// the window CLONE path (duplicate-clip, add-take): a clip envelope lives
    /// on the window and therefore travels with every copy of it (design §3.3).
    void copyAutomationFrom( const SObject &src );

    /// Push every lane's current snapshot into the engine. Called after a load
    /// (the lanes are read before the components exist) and after any rebuild
    /// of the owner's chain. Default: nothing to push.
    virtual void applyAutomationToEngine() {}

    /**
     * Ordered view of this container's SLink children. Prefer this and the
     * childAt()/childCount() accessors over QObject::children() everywhere order
     * matters, so call sites stay decoupled from the storage.
     */
    SChildLinks childLinks() const { return SChildLinks( childOrder_ ); }

    /**
     * SLinks this object OWNS but which are NOT its ordered SLink children —
     * the references a container holds outside the document tree. Empty for
     * almost everything; STrack's reference to its SPluginChain is the one
     * case today, and it is deliberate (objects/track/CONTRACT.md 7: a chain
     * in childLinks() would be read as a clip).
     *
     * They are edges of the reference graph all the same, so anything that
     * reasons about WHO REFERENCES WHOM has to ask here as well as at
     * childLinks(). SProject::~SProject's survivor ordering is why this
     * exists: blind to this edge it deleted a referent before its referrer,
     * and the referrer's ~SLink then ran removeRef() on freed memory — the
     * "destroyed with N live reference(s)" teardown segfault.
     *
     * Main thread only, like every other lifetime operation (THREADING rule 1).
     */
    virtual QList<SLink *> ownedRefLinks() const { return QList<SLink *>(); }
    int childCount() const { return childOrder_.size(); }
    SLink *childAt( int index ) const;
    int indexOfChild( const SLink *child ) const;
    int indexOfChildObject( const SObject &child ) const;

    /**
     * Reorder this container's SLink children so the child currently at
     * fromIndex ends up at toIndex (the others shift to fill). No-op if either
     * index is out of range or they are equal. Order is just the explicit list,
     * so this is a plain list move — QObject parentage and refcounts are
     * untouched and no childObject signals fire.
     */
    void moveChildToIndex( int fromIndex, int toIndex );

    /**
     * Return the number of references to this object (from SLinks)
     */
    int getNReferences() const;
    
    /**
     * Returns true, if this object has no links to other objects.
     */
    virtual bool isEmpty() const;

    virtual bool hasDuration() const;
    virtual length_t getDuration() const;

    /**
     * Blocking variant of getDuration() for EDIT-path reads (proposal 19
     * Phase 2b, extended). SCut::getDuration() resolves through a try-lock
     * snapshot: when a background revalidation worker happens to hold the cut's
     * mutex, it returns the stale lastGoodSnapshot_ — on a freshly created cut
     * that is a DEFAULT snapshot with cutDuration 0. An edit-path consumer that
     * acts on that value bakes it in (e.g. STrack inserting a clip as
     * duration=0 = UNBOUNDED, which then bleeds source material past the clip
     * end — the takes_recording_placement doubling). Edit-path readers must use
     * this blocking read; only the RT audio path keeps the try-lock fallback.
     * Default: getDuration() (most objects read plain fields, no fallback).
     */
    virtual length_t getDurationBlocking() const { return getDuration(); }
    
    virtual bool hasPreview() const;
    virtual int getPreview( preview_t *dest,
                    offset_t start, length_t length,
                    offset_t nProbes );

    /**
     * Is this a LIVE RECORDING — a content (or a window over one) whose
     * material is still arriving from a capture device (proposal 21 L3b,
     * design D7)?
     *
     * On the base class for exactly the reason contentKind() and
     * resolveEventClip() are: the TRACK has to route by it (a growing clip has
     * no component and never enters the bus mixers) and `objects/track` may
     * not know the concrete type. `SCut` forwards its content's answer, so the
     * predicate holds for the recording CUT as well as for the content.
     */
    virtual bool isLiveRecording() const { return false; }

    /**
     * Phase 5e: Unified page cache API
     *
     * All SObjects use the same capture/revalidation system for preview,
     * playback, metadata, and export. This provides async, non-blocking
     * access to cached rendered output.
     *
     * Synchronization:
     * - currentPage_ pointer: atomic_load/store (lock-free reads)
     * - Page contents: protected by page->pageMutex
     * - Single mutex() per object: protects window parameters, not pages
     */

    // Invalidate specific capture aspects (Preview/Playback/Metadata/Export
    // bits from tw/schedule/capture_aspects.h). Base: no-op — objects without
    // a capture have nothing to invalidate. SCut overrides to drop stale
    // pages and schedule async revalidation. Virtual so dependency
    // notification needs no knowledge of concrete types (proposal 14, Phase 5).
    virtual void invalidateAspects( uint32_t aspects ) { (void) aspects; }

    // Non-blocking access to capture page (may be stale or invalid).
    // Returns immediately with current page if valid, or nullptr if not ready.
    // Never blocks on revalidation; schedules it if needed.
    // Returns stale data if available (acceptable for UI preview).
    std::shared_ptr<CapturePageData> getCapture(uint32_t aspectsMask);

    // Get current page without locking. Safe because shared_ptr copy is atomic
    // (uses std::atomic_load internally).
    std::shared_ptr<CapturePageData> currentPage() const {
        return std::atomic_load(&currentPage_);
    }

    // Check if revalidation is needed for specific aspects.
    // _nolock: caller must hold mutex() before calling.
    // Internal version used by revalidator when processing jobs.
    bool needsRevalidation_nolock(uint32_t aspectsMask) const;

    /**
     * Abstract interface for revalidation (Phase 5e).
     *
     * Each SObject type implements these to compute capture data.
     * Called by CaptureRevalidator worker threads with page lock held.
     *
     * Implementation notes:
     * - Called outside audio thread; can block
     * - Revalidator guarantees page is exclusive (not visible to readers)
     * - Aspects indicate which fields caller wants computed
     * - Set page.validAspects |= computedAspects before returning
     *
     * Note: recomputePreview() removed (Phase 5 — now uses freezePreviewPage)
     */
    virtual void recomputeMetadata(CapturePageData& page) {}
    virtual void recomputeExport(CapturePageData& page) {}

    // IRevalidatable (the engine-side revalidator contract): thin delegations
    // to the members above, preserving the historical dispatch exactly — the
    // *_nolock page methods bind statically to SObject's own implementations
    // (as the revalidator's SObject* calls always did), while the recompute
    // hooks and getRootComponent() stay virtual per object type.
    std::mutex &revalMutex() const override { return mutex(); }
    // The revalidator pin is NOT the Qt refcount: pins are taken/released on
    // WORKER threads (scheduleRevalidation re-queues and every job-exit path
    // unpins on the worker), while addRef()/removeRef() are main-thread-only
    // (non-atomic count, Qt signals, deleteLater). Routing pins through the
    // refcount raced the ++/-- and could corrupt nRefs_ — a premature
    // deleteLater() then destroyed an object that live SLinks still pointed
    // at (the vtable-garbage paint crash). Pins are a separate atomic; while
    // any pin is held a refcount-driven deletion is deferred (see event()),
    // and the last unpin re-arms it. The last pin is handed to the object's
    // thread with a queued functor, never released with a deleteLater() on
    // the worker (QBX-306: that makes Qt adopt the worker).
    void revalAddRef() override;
    void revalRemoveRef() override;

    // Deliver what a loop-less caller (the shell's teardown, the
    // drain-pending-deletes verb) must deliver to collect dead objects: ALL
    // posted events of this thread, then its DeferredDelete events, repeated
    // until a round delivers nothing or `maxRounds` is reached (then it
    // warns). The first flush runs removeRef()'s and revalRemoveRef()'s
    // queued checks, which delete the model's dead objects; the second
    // collects any deleteLater() (widgets). Returns the number of rounds that
    // delivered something. Main thread only. Model CONTRACT invariant 8a.
    static int drainPendingDeletes( int maxRounds = 16 );
    bool revalNeeded_nolock(uint32_t aspects) const override
        { return needsRevalidation_nolock(aspects); }
    std::shared_ptr<CapturePageData> revalGetNextPage_nolock() const override
        { return getNextPage_nolock(); }
    void revalSetNextPage_nolock(std::shared_ptr<CapturePageData> page) override
        { setNextPage_nolock(page); }
    void revalSwapPages_nolock() override { swapPages_nolock(); }
    std::shared_ptr<twComponent> revalRootComponent() override { return getRootComponent(); }
    void revalRecomputeMetadata(CapturePageData &page) override
        { recomputeMetadata(page); }
    void revalRecomputeExport(CapturePageData &page) override
        { recomputeExport(page); }
    // Worker thread → queued UI repaint when a revalidation lands (Phase 5e.6).
    void revalCompleted(uint32_t aspects) override;

    // Edit group (proposal 17 phase 4): tracks sharing a nonzero id form one
    // ARBITRARY group set (not tied to the hierarchy); clip edits on one
    // member broadcast to the corresponding clips of the others (see
    // seditgroups.h and the `broadcast` attribute on the clip verbs).
    int getEditGroup() const
        { return editGroup_; }

    // THE CLIP COLOUR INDEX (see app/model/sclipcolors.h). -1 = AUTO, which
    // resolves to the lane's position in the flattened lane order; >= 0 is a
    // colour the user chose and is taken modulo the palette size.
    //
    // It sits on SObject rather than on STrack for the reason contentKind()
    // and resolveEventClip() do: the serializer, a future picker action and
    // the pixel gates must reach it without knowing which SObject slice owns
    // the lane. Only a LANE has one today (nothing else is asked), and it is
    // written to the file ONLY when it is not -1, so every project saved
    // before the palette existed -- and every committed golden -- serializes
    // byte-unchanged.
    /**
     * IS THIS LANE HIDDEN FROM THE ARRANGER? (proposal 45 AC4.2.)
     *
     * The DEFAULT IS PER ROLE, not a constant: an ordinary track is shown, a
     * SYSTEM lane is hidden. That is what makes "hidden by default" true of a
     * master lane without a minting step that would then have to serialize --
     * and it is what keeps every project file written since M1 byte-unchanged,
     * because the attribute is written ONLY when it differs from the role's own
     * default (the `editGroup` / `midiRouting` / `colorIndex` rule).
     *
     * It is MODEL state and not a view preference, because AC4.2 requires the
     * toggle to be ONE UNDO STEP: an undo step is an action, and an action
     * mutates the model. The consequence is deliberate and worth knowing:
     * showing the master lane travels with the project rather than with the
     * machine, exactly as the metronome switch does.
     *
     * A SEND LANE IS SHOWN BY DEFAULT (QBX-104), and it is the one system
     * role that is. The master and the conductor exist in EVERY project
     * whether anybody asked for them, so hiding them keeps a row nobody
     * requested out of the track list. A send lane exists only because
     * somebody ran add-send-lane, it is AUDIBLE since proposal 47, and nothing
     * in the UI can un-hide a lane: hidden by default made it a lane you could
     * hear and could not see or select in the arranger OR the mixer pane. An
     * older file that set nothing therefore loads with its send lanes shown;
     * one that wrote laneHidden='false' reads back as the default and drops
     * the attribute on its next save.
     */
    bool laneHiddenByDefault() const
        { return systemRole() != SSystemRole::None
                 && systemRole() != SSystemRole::Send; }
    bool laneHidden() const
        { return laneHidden_.value_or( laneHiddenByDefault() ); }
    void setLaneHidden( bool hidden )
        { laneHidden_ = hidden; }
    /// True when this lane's visibility has been set explicitly, i.e. differs
    /// from the role default and must therefore be serialized.
    bool laneHiddenIsExplicit() const
        { return laneHidden_.has_value() && *laneHidden_ != laneHiddenByDefault(); }
    /// Forget an explicit setting; the role default applies again.
    void clearLaneHidden()
        { laneHidden_.reset(); }

    int colorIndex() const
        { return colorIndex_; }
    void setColorIndex( int i )
        { colorIndex_ = ( i < 0 ) ? -1 : i; }

    // User properties.
    bool isSolo() const
        { return solo_; }
    bool isMuted() const
        { return muted_; }
    bool isArmedForRecording() const
        { return armed_; }
    // Recording channel selection (bitmask: 0 = all channels, 1<<n = channel n).
    // The DEFAULT is bit 0 — the interface's first input only. It used to be 0
    // ("all"), which on a 16-input interface wrote a 16-channel file with the
    // signal in channel 0 and a dither floor in 1..15; since proposal 36 B3 a
    // reader keeps its file's width, so a 2-channel track then took channel 1
    // of that file and played a dead right speaker (see
    // plan/todo/RECORDING_CHANNEL_COUNT.md). "All Channels" stays reachable
    // from the ARM button's right-click menu for a live multitrack capture.
    uint32_t getRecordingChannels() const
        { return recordingChannels_; }
    // Written to the project file only when it differs from this, so projects
    // saved before the selection was serialized stay byte-unchanged.
    static constexpr uint32_t DEFAULT_RECORDING_CHANNELS = 1u;
    double getVolume() const
        { return volume_; }
    double getPan() const
        { return pan_; }
    double getDelay() const
        { return delay_; }
    QString getSName() const
        { return sName_; }
    // Every SObject is born with this name (see the ctor), so it is a display
    // PLACEHOLDER that happens to live in storage — not something the user
    // chose. serializeSelfAttributes() therefore skips it, or every object in
    // every project file would carry a meaningless sName attribute.
    static constexpr const char *DEFAULT_SNAME = "(untitled)";

public slots:
    void setSolo( bool );
    void setMuted( bool );
    void setArmedForRecording( bool );
    void setEditGroup( int );
    void setRecordingChannels( uint32_t channels );
    void setVolume( double );
    void setPan( double );
    void setDelay( double );
    void setSName( const QString & );    

signals:
    // For the properties
    void soloChanged( bool );
    void mutedChanged( bool );
    void armedForRecordingChanged( bool );
    void editGroupChanged( int );
    void recordingChannelsChanged( uint32_t );
    void volumeChanged( double );
    void panChanged( double );
    void delayChanged( double );
    void sNameChanged( const QString & );


    /**
     * Ths link's duration changed.
     */
    void durationChanged( length_t newDuration );

    /**
     * This object's EVENT content changed from `fromClipPos` (clip-relative
     * frames) onward — a note edit, a window edit, a tempo re-map. The owning
     * container touches its event clip set and invalidates [from, INF) (design
     * §3.2: the consumer is class-1, so a change is never bounded on the right).
     *
     * Declared here rather than on SMidiCut so `app/objects/track` can connect
     * to it without an edge to `app/objects/midi`.
     */
    void eventsChanged( offset_t fromClipPos );

    /**
     * Child object was added.
     */
    void childObjectAdded( SLink &child );
    
    /**
     * Child object was removed.
     * At calling time, the link is not yet deleted.
     */ 
    void childObjectRemoved( SLink &child );

    /**
     * This signal is emitted, if the object becoms unreferenced.
     */
    void gotUnreferenced();

    /**
     * This signal is emitted, if the object receives its first reference.
     */
    void gotReferenced();

    void nRefsChanged();

public slots:
    /**
     * Set a different duration.
     */
    virtual void setDuration( length_t );

    /**
     * Add a reference.
     */
    void addRef();

    /**
     * Remove a reference.
     */
    void removeRef();

    /**
     * Forget the current preview.
     */
    virtual void invalidatePreview();

    /**
     * Notify dependents (objects that reference this one) that specific aspects
     * have changed. Only affected dependents are invalidated (lazy invalidation).
     * Called by audio state changes (mute, solo, volume) that don't affect arrangement.
     * Example: setMuted() → notifyDependentsChanged(Playback | Metadata)
     */
    void notifyDependentsChanged(uint32_t affectedAspects);

    /**
     * THE CONTENT UNDER A DEPENDENT WAS RE-BOUND (QBX-368): this object now
     * renders from a different source than every dependent built over -- a
     * MISSING placeholder that "Find missing" re-linked live to the file it
     * found (SExternFile::relinkMissingTo). Calls contentRebound() on the
     * object HOLDING each dependent link (an SCut holds its content link).
     */
    void notifyDependentsRebound();

    /**
     * Called by notifyDependentsRebound() of a content this object holds a
     * link to. Default: nothing. SCut drops the capture and the reader it
     * built over the placeholder's silence and rebuilds over the new source.
     */
    virtual void contentRebound() {}

    /**
     * Register a dependent link (object that references this one via SLink).
     * Called when an asset is placed or a cut references this object.
     * Uses SLink (the native reference primitive) to track who depends on this object.
     */
    void addDependentLink(SLink *dependentLink);

    /**
     * Unregister a dependent link. Called when a placement or cut is removed.
     */
    void removeDependentLink(SLink *dependentLink);

    // --- Scoped render-cache invalidation (proposal 15) -------------------
    // An edit must stale the frozen pages of the edited object's engine chain
    // and every container on the path(s) to the root — and nothing else, so
    // sibling tracks' caches (and reused material behind other paths) survive.

    /**
     * Bump the content epoch of THIS object's engine components (track mixers,
     * plugin chains, rewire — whatever this object owns). Default: no-op;
     * overridden by lane containers (STrack, SStdMixer).
     */
    virtual void bumpRenderChainEpoch() {}

    /**
     * Walk this subtree; if it contains `target` (or IS the target), bump this
     * object's render chain. Visits every path, so material linked under
     * multiple parents invalidates all of its containers. Returns whether the
     * subtree contains the target.
     */
    bool invalidateRenderChainsContaining(SObject *target,
                                          QList<SObject *> *bumped = nullptr);

    /**
     * Entry point after an edit on this object: bump the render chains on
     * every path from the project root down to this object. Call AFTER the
     * engine-side mutation (clip list, wiring) so a freeze racing the edit is
     * re-rendered rather than a pre-edit freeze being stamped current.
     */
    void invalidateRenderPath();

    /**
     * The object whose render chain carries this one's audio when this object
     * is NOT reachable from any arrangement root through `childLinks()`, or
     * nullptr (the default, and the answer for every ordinary object).
     *
     * PROPOSAL 45 D11. `invalidateRenderPath()` walks DOWN from the project
     * root through `childLinks()`; a system lane is deliberately not among
     * them (D2), so the walk does not find it and only its OWN caches get
     * bumped -- the mixer's rewire, which is what actually plays, keeps
     * serving the page it already had. The fader moves and the render does not
     * change, with no error and no log line.
     *
     * This is the same pitfall `objects/track` inv. 13 records for an
     * `SPluginSlot`, whose fix was to have the TRACK do the walk, and the same
     * one proposal 41 found for a fragment-nested clip -- where, both times,
     * only a RENDERED-AUDIO assertion caught it. Measured here too: with the
     * master lane wired but this hook missing, a master insert and a -6 dB
     * master fader both left the render byte-unchanged, while the very same
     * fader set BEFORE the first freeze was audible to five digits.
     */
    virtual SObject *renderPathOwner() const { return nullptr; }

    /**
     * THE D11 DELEGATION's two entry points: `owned`, a lane whose render path
     * this object owns (renderPathOwner() answered us), was edited. The
     * default is the ordinary walk from here, which is right for any owner
     * that is not told more. QBX-333: SStdMixer overrides them, because its
     * master lane sits ABOVE its bus sum (tracks -> sum -> master chain ->
     * rewire, proposal 45 D3) and the ordinary walk stales the sum too -- the
     * one component a Closure re-roots the frozen lane to, so a master insert
     * edit made right after the plan flip turned a warm re-root cold.
     */
    virtual void invalidateRenderPathForOwned( SObject *owned )
    { (void) owned; invalidateRenderPath(); }
    virtual void invalidateRenderPathRangeForOwned( SObject *owned,
                                                    offset_t start, offset_t end )
    { (void) owned; invalidateRenderPathRange( start, end ); }

    /**
     * How many SLinks (plus any explicit pin, e.g. SProject::registerAsset's
     * addRef()) currently reference this object — main-thread read of the
     * same counter addRef()/removeRef() maintain (proposal 41 M2). A
     * registered asset's body sits at 1 with no placement; a lane-fragment
     * unpack refuses unless it reads exactly 2 (the registry pin plus the
     * ONE placement being unpacked), so unpacking can never empty a fragment
     * out from under a SECOND placement still sharing it (D2's invariant).
     */
    int refCount() const { return nRefs_; }

    // --- Range-scoped variant (proposal 18 Phase 5) -------------------------
    // Plain methods, not slots (moc must not see the struct declaration).
public:
    // A dirty interval [start, end) in SOME object's own timeline domain.
    struct SDirtyRange {
        offset_t start;
        offset_t end;
    };

    /**
     * Range-scoped bump of THIS object's engine components: only pages
     * intersecting [start, end) (this object's timeline domain) go stale.
     * Default falls back to the whole-chain bump; lane containers override
     * with twComponent::invalidatePagesInRange.
     */
    virtual void bumpRenderChainEpochRange( offset_t start, offset_t end ) {
        (void) start; (void) end;
        bumpRenderChainEpoch();
    }

    /**
     * Translate dirty ranges from a child's timeline domain into THIS
     * object's domain. Default: the containment ShiftMap (+ the link's
     * startTime, saturating). SCut overrides with the full window mapping
     * (stretch, slip, loop tiling preimages); STakeStack drops ranges from
     * inactive takes. May return FEWER ranges than given (an edit outside
     * the audible window dirties nothing here or above).
     */
    virtual QList<SDirtyRange> mapChildRangesToSelf(
        SLink *childLink, const QList<SDirtyRange> &childRanges );

    /**
     * Range-carrying version of invalidateRenderChainsContaining: the walk
     * finds `target`, then maps [targetStart, targetEnd) upward through
     * each containment hop, bumping every container ONLY over the mapped
     * ranges. `rangesInSelf` returns the dirty ranges in THIS object's
     * domain (may be empty even when the subtree contains the target — the
     * edit can be windowed away).
     */
    bool invalidateRenderChainsContainingRange(
        SObject *target, offset_t targetStart, offset_t targetEnd,
        QList<SDirtyRange> &rangesInSelf,
        QList<QPair<SObject *, QList<SDirtyRange> > > *bumped = nullptr );

    /**
     * PROPOSAL 55 D7: INVALIDATION FOLLOWS THE ROUTING GRAPH.
     *
     * The containment walk above bumps the chains that CONTAIN an edit. A lane
     * whose output is read by a lane NOT above it -- a send lane fed by a tap on
     * its chain or gain stage (47 D2), later a return track (55 D3) or a keyed
     * insert (55 D5) -- is not on that path, so before M0 an edit on a send's
     * SOURCE left the send lane serving pages frozen before the edit, silently
     * (send_source_edit_heard.qxa measured it byte-identical).
     *
     * After the walk under a root has found the edit, the ROOT is handed the
     * objects the walk bumped -- each with the dirty ranges in its OWN domain
     * when `whole` is false, or ranges ignored and whole chains meant when it is
     * true -- and hands the same ranges to their routing dependents,
     * transitively. The default does nothing: only a root that owns routing (the
     * mixer) has dependents to reach. The objects are the walk's, in its
     * depth-first order; the caller adds the edited object itself when the walk
     * could not find it (a system lane, D11).
     */
    virtual void invalidateRoutingDependents(
        const QList<QPair<SObject *, QList<SDirtyRange> > > &bumped, bool whole )
    {
        (void) bumped; (void) whole;
    }

    /**
     * PROPOSAL 55 M2: something a ROUTING EDGE depends on changed shape -- an
     * aux source's slot was inserted, removed or reordered, or a return
     * track's width changed -- and the routing pass has to run again. Called
     * on the ROOT that holds the lane (splacements::rootHolding); the default
     * does nothing, the mixer re-runs its one wiring pass. It exists because a
     * lane cannot name the mixer (objects/track sits below objects/mixer), the
     * same reason invalidateRoutingDependents() is a virtual here.
     */
    virtual void routingInputsChanged() {}

    /**
     * Is this lane a RETURN TRACK -- a user track whose input is one aux
     * output bus of a plugin slot (proposal 55 D1)? On SObject for the reason
     * systemRole() is: the placement refusal in app/model has to word its
     * message for it and may not name STrack.
     */
    virtual bool isReturnLane() const { return false; }

    /**
     * Entry point after an edit affecting [start, end) of THIS object's
     * timeline: stale exactly the affected page ranges on every path from
     * the project root down to this object. Same ordering contract as
     * invalidateRenderPath (call AFTER the engine mutation).
     */
    void invalidateRenderPathRange( offset_t start, offset_t end );

    // Helper methods for revalidator integration (Phase 5e).
    // _nolock suffix indicates caller MUST hold mutex() before calling.
    // These are friends-only methods, non-locking to avoid recursive lock deadlock.
    friend class CaptureRevalidator;

    // Atomic swap pages. _nolock: caller must hold mutex()
    // Uses std::atomic_store for thread-safe write (pairs with atomic_load in currentPage()).
    void swapPages_nolock() {
        std::atomic_store(&currentPage_, nextPage_);
        nextPage_ = nullptr;
    }

    // Get next capture page. _nolock: caller must hold mutex()
    std::shared_ptr<CapturePageData> getNextPage_nolock() const {
        return nextPage_;
    }

    // Set next capture page. _nolock: caller must hold mutex()
    void setNextPage_nolock(std::shared_ptr<CapturePageData> page) {
        nextPage_ = page;
    }

protected:
    /**
     * Thread safety: all derived classes use this mutex to protect their state.
     * Single mutex per object; see async_revalidation_phase4.md for rationale.
     * Usage: std::lock_guard<std::mutex> lock(mutex());
     */
    std::mutex& mutex() const {
        return stateMutex_;
    }

    offset_t getChildrenExtent( offset_t &firstStart, offset_t &lastEnd,
                                int &nUndefStart, int &nUndefDuration ) const;
    offset_t getFirstChildStartTime() const;
    length_t getAllChildsDuration() const;

    int getStraightPreview( preview_t *, offset_t, length_t, offset_t );
    virtual void childEvent( QChildEvent * ) override;
    // Swallows a DeferredDelete (a deleteLater() from outside the model's own
    // lifetime path) while the object is still referenced or reval-pinned:
    // honouring it would leave live SLinks dangling. removeRef() itself never
    // posts one (QBX-306); see deleteIfDead().
    virtual bool event( QEvent * ) override;

    // QBX-306: the model's deletion path. postCheckedDelete() (main thread)
    // queues deleteIfDead(), which deletes the object only if nRefs_ == 0,
    // revalPins_ == 0 and deletePending_ still hold when it is delivered.
    void postCheckedDelete();
    void deleteIfDead();

    virtual int serializeSelfAttributes( QTextStream &o );

    // Emit `<automation>…</automation>` (nothing at all when there are no
    // lanes, so every project written before P5 is byte-unchanged). Called
    // from SObject::serialize() and from every serialize() override that
    // writes its own children (SPluginSlot's `<state>`).
    int serializeAutomation( QTextStream &o );

    /**
     * Inline non-`SLink` children beyond `<automation>`, written in
     * `serialize()` right after it and read back by the owner's own
     * `readPostChildrenAttributes`.
     *
     * It exists for the same reason `<automation>` is inline rather than an
     * `SLink` child (proposal 37 P5): the loader orders and resolves on
     * `<SLink>` children only, so an inline child of a known element is
     * invisible to it and an OLDER build ignores it. An owner that has none
     * writes nothing, which is what keeps every existing file and golden
     * byte-unchanged.
     */
    virtual int serializeInlineChildren( QTextStream &o ) { (void) o; return 0; }
    // Read the inline `<automation>` child. Tolerant: an unparsable target is
    // skipped with a warning, never a load failure.
    int readAutomation( const QDomElement &element );

    // Emit `<sends>…</sends>`, and NOTHING AT ALL when there are no taps —
    // which is what keeps every project written before proposal 47 and both
    // committed goldens byte-unchanged (T8, the negative control for the
    // whole proposal). Called from SObject::serialize() and from every
    // serialize() override that writes its own children (STrack's).
    int serializeSends( QTextStream &o );
    // Read the inline `<sends>` child. Tolerant in the same way
    // readAutomation() is: a tap with an empty destination is skipped with a
    // warning, never a load failure.
    int readSends( const QDomElement &element );

    int getChildIndex( SObject & ) const;

protected:
    // Thread safety: mutex for all derived class state (single mutex per object).
    // Mutable so const methods can lock. Protected by mutex() accessor.
    // All derived classes should protect their state with this mutex.
    mutable std::mutex stateMutex_;

    // Main-thread only (see the automation block above).
    std::vector<std::unique_ptr<SAutomationLane> > automationLanes_;

    // Main-thread only (see sendTaps() above). A QList of values rather than
    // of owning pointers: a tap is four fields with no identity of its own,
    // no signals and no independent existence — the argument proposal 37 P5
    // makes for a lane NOT being an SObject, one step further.
    QList<SSendTap> sendTaps_;

    // Phase 5e: Page cache infrastructure (unified across all SObjects).
    // Two-page buffer model (Unix page cache pattern):
    // - currentPage_: visible to readers (via atomic_load)
    // - nextPage_: being built by revalidator (exclusive, not yet visible)
    // When revalidator finishes, it atomic_swaps them.
    //
    // Access synchronization:
    // - Pointer itself: atomic_load/store (no mutex needed)
    // - Page contents: protected by page->pageMutex
    // - Window parameters (startOffset, duration, etc.): protected by stateMutex_
    std::shared_ptr<CapturePageData> currentPage_;
    std::shared_ptr<CapturePageData> nextPage_;

    // Revalidator: borrowed from SProject (not owned).
    // Spawned background threads that build pages asynchronously.
    CaptureRevalidator* revalidator_ = nullptr;

    // Bitmask tracking which aspects are valid in currentPage_.
    // Updated by revalidator when pages are swapped and marked complete.
    uint32_t validAspects_ = 0;

    // Proposal 27 (M0): straight-preview sidecar hooks. An object backed by
    // content-hashable material (SPlainWave) overrides these to persist and
    // restore the straight preview across sessions. The geometry is passed
    // explicitly so this base class stays free of any sidecar dependency.
    // Both run on the UI thread, inside straightCalcPreviewData(), i.e. with
    // exactly the thread affinity previewData_ already has. Defaults: no
    // sidecar (fetch misses, store no-ops) — behavior identical to before.
    virtual bool fetchPreviewSidecar( preview_t *dest, offset_t nProbes,
                                      offset_t skip, offset_t forLength );
    virtual void storePreviewSidecar( const preview_t *data, offset_t nProbes,
                                      offset_t skip, offset_t forLength );

private:

    void gotChild( SLink & );
    void lostChild( SLink & );
    int straightCalcPreviewData();
    // Source of truth for child order (membership mirrors QObject::children(),
    // maintained in childEvent(); order is independent and set by
    // moveChildToIndex()).
    QList<SLink*> childOrder_;

    // Lazy invalidation + dependency tracking (proposal 06).
    // Set of SLink objects that reference this object (the native way to track references).
    // When this object's state changes, dependent links are notified.
    // Example: track output is captured by a cut link; edit track mute → cut's
    // Playback aspect invalidated, not entire scene.
    mutable std::mutex dependentsMutex_;
    QSet<SLink*> dependentLinks_;
    int nRefs_;
    // Revalidator keep-alive pins (worker-thread safe — see revalAddRef()).
    // deletePending_: the refcount reached zero and no addRef() has
    // rescinded it since; deleteIfDead() requires it (QBX-306).
    std::atomic<int> revalPins_{0};
    std::atomic<bool> deletePending_{false};
    offset_t previewForLength_;
    offset_t nPreviewProbes_;
    preview_t *previewData_;
    offset_t previewSkip_;

    bool solo_;
    bool muted_;
    bool armed_;
    int editGroup_ = 0;   // 0 = ungrouped (proposal 17 phase 4)
    int colorIndex_ = -1; // -1 = auto, by lane order (sclipcolors.h)
    // Unset = "the role's default" (see laneHidden()). An optional rather than
    // a bool so that "never touched" and "explicitly set to the default value"
    // stay distinguishable, which is what the non-default-only serialization
    // needs to stay byte-stable.
    std::optional<bool> laneHidden_;
    // VIEW state only -- see isHidden(). Never consulted by anything audio.
    bool hidden_ = false;   // proposal 45 D8
    double volume_;
    // Recording channel selection: bitmask of channels (bit 0 = ch 0, etc).
    // 0 means "all channels"; the default is the first input alone — see
    // getRecordingChannels(). Set via setRecordingChannels().
    uint32_t recordingChannels_ = DEFAULT_RECORDING_CHANNELS;

    // Thread-safe state: audio thread may read volume while UI thread modifies it.
    // Made public so preview rendering can snapshot the volume safely.
public:
    mutable std::mutex volumeMutex_;
private:
    double pan_;
    double delay_;
    QString sName_;
};

#endif
