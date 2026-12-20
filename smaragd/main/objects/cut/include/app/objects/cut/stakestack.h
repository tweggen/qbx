#ifndef _STAKESTACK_H_
#define _STAKESTACK_H_

#include "app/model/sobject.h"
#include "tw/events/twcompmap.h"
#include "tw/mix/twcompcolumn.h"
#include "app/model/sobjectrenderer.h"
#include "tw/core/twfraction.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>

class twEventSeq;

class SProject;
class SLink;
class SClipWindow;
class SProjectLoader;
class STakeStack;
class QDomElement;

/**
 * Inline renderer for a take stack.
 *
 * COMPACT MODE DRAWS THE COMP RESULT (plan 53 §4.4, A0b): run by run, the take
 * that SOUNDS there, in its own domain; a run whose take has no material is
 * HATCHED, in the same brush the "no take" column uses, because the statement
 * is the same one. A DEGENERATE column — no comp map, every take full-extent —
 * takes the original path untouched and draws the ACTIVE take exactly like a
 * plain cut ("my link but his object" — the cut renderer reads its window from
 * its own window object, the passed link only supplies the timeline start), so
 * every project that has never been comped looks exactly as it did.
 *
 * Before A0b the compact mode drew the active take across the WHOLE column
 * whatever the map said, which is plan 53's X10: the picture showed material
 * the column does not play and hid material it does.
 *
 * THE TAKE-LANE TERMINALS (drawTake / collectTakeEnvelope) draw ONE take over
 * ITS EXTENT ONLY. A small "active/count" badge marks multi-take clips.
 *
 * Positions come from the FORWARD map only (SRenderContext::getTimeOf), never
 * from inverting it — see compRuns in the .cpp for why that is not an
 * implementation detail.
 */
class STakeStackRendererInline : public SObjectRenderer
{
    Q_OBJECT
public:
    explicit STakeStackRendererInline( STakeStack & );
    void draw( SLink &, SRenderContext & ) override;
    // Delegates to the ACTIVE take's renderer, identically to draw() (proposal
    // 39 M1): a stack is one clip whose identity is whichever take is audible,
    // so the envelope a caller reads is the envelope on screen.
    bool collectEnvelope( SLink &, const SEnvelopeWindow &, preview_t * ) override;
    // The TAKE-LANE terminals: the same delegation, to the take the caller
    // NAMES rather than to the audible one. takeIndex < 0 keeps meaning "the
    // audible one", so both are exactly draw()/collectEnvelope() then.
    void drawTake( SLink &, SRenderContext &, int takeIndex ) override;
    bool collectTakeEnvelope( SLink &, const SEnvelopeWindow &, preview_t *,
                              int takeIndex ) override;
private:
    STakeStack &stack() const;
    SObject *takeFor( int takeIndex ) const;
};

/**
 * STakeStack — a COLUMN of parallel takes (proposal 17).
 *
 * Placed on a track like any clip (SLink carries the timeline start), it
 * holds one child SLink per take, each wrapping an SClipWindow over that
 * take's media (an SCut for audio; proposal 37 D8b made the stack window-
 * typed rather than SCut-typed, so an event take needs no change here).
 * Exactly one take is audible at a time (activeTake_, -1 = none);
 * the stack delegates getRootComponent()/mapTimelineToComponentPos()/
 * preview to the active take, so to twTrackMix a stack is ONE clip
 * whose component identity changes on take selection (twView resolves it
 * lazily). Switching takes emits durationChanged, which drives the
 * standard STrack sync (updateClip + invalidateRenderPath) — no engine
 * changes needed.
 *
 * Invariants:
 *  1′. EVERY TAKE HAS AN EXTENT [tStart, tEnd) ⊆ [0, duration_) (plan 53
 *     §4.1). A take covers only the span its material actually occupies, and
 *     THERE IS NO SILENT TAKE BODY ANYWHERE: a position no take covers plays
 *     silence, and there is no fall-back to another take (§3.1 step 5).
 *     Per-take startOffset (slip), pitch and grain params are free, as before.
 *     Length edits go through setDurationAll()/applyWindowAll(), the ONE place
 *     "length ops affect all lanes" lives — and under 1′ those CLAMP extents
 *     rather than overwrite them (see setDurationAll).
 *
 *     The extent is STORED WHERE IT ALREADY WAS WRITTEN: tStart is the take
 *     SLink's startTime (unconditionally serialized since always; 0 for every
 *     file written before FORMAT_VERSION 3) and tEnd - tStart is the take
 *     window's own duration. No new per-take field, and no new element.
 *
 *     THE FULL-EXTENT COLUMN IS THE DEGENERATE CASE and is bit-for-bit the
 *     old one: every take at tStart = 0 with the column's duration is exactly
 *     invariant 1, which is why no golden and no existing column gate moves.
 *  2. activeTake_ ∈ [-1, nTakes()).
 *  3′. A stack never has zero takes, and a single-take stack is collapsed
 *     back to a plain cut by the take actions (see stakehelpers in
 *     saddtakeaction.cpp / sremovetakeaction.cpp) ONLY when that one take is
 *     FULL-EXTENT (plan 53 §4.2). A one-take column with a partial take is
 *     legal: it is the union placeholder Q5 produces on an un-armed member,
 *     and it is what a column becomes when the user removes all but one
 *     partial take. Its length is duration_, so it is representable.
 *
 * THE COLUMN HAS A LENGTH OF ITS OWN: duration_ (plan 53 §4.1). Before 1′ it
 * did not — getDuration() answered the ACTIVE take's duration, else take 0's
 * — and that is exactly what 1′ makes untenable: a column whose active take
 * covers only its first half would report half its length and grow and shrink
 * as the user clicked between takes.
 */
class STakeStack : public SObject
{
    Q_OBJECT
public:
    explicit STakeStack( SProject *project );
    virtual ~STakeStack();

    static SLink *instantiateFromDomElement( SProjectLoader &projectLoader,
                                             QDomElement &element,
                                             SObject *parent );

    // --- takes ----------------------------------------------------------
    int nTakes() const { return childCount(); }
    int activeTakeIndex() const { return activeTake_; }

    // --- the COMP MAP (proposal 43 N1) -----------------------------------
    //
    // WHICH TAKE SOUNDS WHERE, in the column's own frame domain. An EMPTY map
    // -- the state every column has until something writes one, and the state
    // every project written before proposal 43 loads in -- means "activeTake_
    // everywhere", so no map means no behaviour change anywhere.
    //
    // N1 puts the map in the MODEL only: nothing reads it yet, so nothing
    // sounds different. `twCompColumn` (N2) is what makes it audible, and it
    // will read it BY POSITION at freeze time -- never precomputed and stashed,
    // which is the mistake this codebase has made three times (the level
    // meters, MIDI-out, the metronome).
    const twCompMap &compMap() const { return compMap_; }
    void setCompMap( const twCompMap &map );

    /**
     * The take sounding at a column position: the map's answer, or
     * `activeTake_` where the map does not say, and -1 where the take so
     * chosen HAS NO MATERIAL THERE. THE one place the degenerate case is
     * spelled, so no consumer has to remember it.
     *
     * THE -1 IS §3.1 STEP 5 AND IS NOT A FALL-BACK (plan 53, review 2 M2).
     * A position whose selected take is outside its extent plays SILENCE;
     * it does not quietly sound some other take that happens to cover it.
     * For a full-extent column every take covers every position, so this
     * reduces to exactly the old answer.
     */
    int takeIndexAt( int64_t columnPos ) const
    {
        const int t = compMap_.takeAt( columnPos );
        const int chosen = ( t >= 0 && t < childCount() ) ? t : activeTake_;
        if( chosen < 0 || chosen >= childCount() ) return -1;
        return takeCoversPos( chosen, (offset_t) columnPos ) ? chosen : -1;
    }
    /** The take at index as a WINDOW (null when out of range). */
    SClipWindow *takeAt( int index ) const;

    int serializeInlineChildren( QTextStream &o ) override;
    SClipWindow *activeTake() const { return takeAt( activeTake_ ); }
    /** SObject: index < 0 means the ACTIVE take (the generic take seam). */
    SClipWindow *windowTakeAt( int index ) const override
    { return takeAt( index < 0 ? activeTake_ : index ); }
    /**
     * The rest of the generic take-column seam (proposal 21 L4). One-line
     * forwarders: the stack has been window-typed since proposal 37 D8b, so
     * there is nothing audio-specific left to translate. They exist so
     * `add-midi-take` can build a column of EVENT takes from `objects/midi`,
     * which has no edge to this slice.
     */
    int windowTakeCount() const override { return nTakes(); }
    int activeWindowTakeIndex() const override { return activeTake_; }
    bool hasCompMap() const override { return !compMap_.empty(); }
    offset_t windowTakeExtentStart( int index ) const override
    { return takeExtentStart( index ); }
    bool rederiveMusicalPositions() override;
    SLink *insertWindowTake( SClipWindow &window, int atIndex,
                             offset_t extentStart = 0,
                             length_t extentLen = -1 ) override
    { return insertTake( window, atIndex, extentStart, extentLen ); }
    void removeWindowTake( int index ) override { removeTake( index ); }
    void setActiveWindowTake( int index ) override { setActiveTake( index ); }
    /** The take at index as the model OBJECT it also is (delegation target). */
    SObject *takeObjectAt( int index ) const;
    SObject *activeTakeObject() const { return takeObjectAt( activeTake_ ); }

    /**
     * Add a take at atIndex (-1 = append), covering the column span
     * [tStart, tStart + tLen). Maintains the activeTake_ index. Does NOT
     * activate the new take — callers decide (the actions do).
     *
     * THE DEFAULTS ARE "THE WHOLE COLUMN", which is what makes every caller
     * written before plan 53 §4.1 correct unchanged: tStart = 0, and
     * tLen < 0 means "the window's own duration", which is the duration those
     * callers had already sized the window to. The column's duration_ grows
     * to cover the new take, so the FIRST take of a fresh column still
     * establishes its length exactly as take 0 used to answer for it.
     *
     * HOMOGENEITY (proposal 37 D8b): a stack is a column of ALTERNATIVES for
     * one region, so every take must carry the same kind of material. A take
     * whose contentKind() differs from the takes already here is REFUSED and
     * null is returned — the caller (add-take) turns that into a rejected
     * action rather than a column that plays audio or notes depending on which
     * lane is armed.
     *
     * Returns the new take link, or null if refused.
     */
    SLink *insertTake( SClipWindow &window, int atIndex = -1,
                       offset_t tStart = 0, length_t tLen = -1 );

    // --- TAKE EXTENTS (invariant 1′, plan 53 §4.1) ------------------------
    //
    // Read straight off the take's link and window — there is no cached copy
    // to go stale, and the one derived fact (is ANY take partial) is cached
    // because the resolution rule asks it on every resolve.

    /** The take's extent start in COLUMN frames (its link's startTime). */
    offset_t takeExtentStart( int index ) const;
    /** The take's extent length in column frames (its window's duration). */
    length_t takeExtentLength( int index ) const;
    /** One past the take's last covered column frame. */
    offset_t takeExtentEnd( int index ) const
    { return takeExtentStart( index ) + (offset_t) takeExtentLength( index ); }
    /** Does this take cover the WHOLE column? */
    bool takeIsFullExtent( int index ) const;
    /** Does this take have material at `columnPos`? */
    bool takeCoversPos( int index, offset_t columnPos ) const
    { return columnPos >= takeExtentStart( index )
          && columnPos <  takeExtentEnd( index ); }

    /**
     * ONE PAST THE LAST COLUMN FRAME over which `takeIndexAt()` keeps its
     * answer — the next COMP EDGE after `columnPos`, or -1 when the answer
     * holds to the end of the column.
     *
     * The edges are the map's segment boundaries AND the chosen take's two
     * extent edges, which is the model-side twin of
     * `twCompColumn::runAt_nolock`'s run clipping (plan 53 §4.1): without the
     * extent edges a run could straddle the end of its own take's material
     * and be drawn half from the take and half from nothing.
     *
     * IT DELIBERATELY IGNORES CROSSFADES. A crossfade is a BLEND of two takes
     * over a span, which a per-column envelope cannot express and a waveform
     * cannot show; `twCompColumn` splits runs at a crossfade's two ends
     * because it has to mix them, and the cut marks that would draw a
     * boundary are QBX-157's (§4.4). A painter that split here as well would
     * claim a visible edge the picture does not have.
     *
     * The painters walk WITH it rather than with their own loop, so what is
     * drawn and what sounds cannot disagree about where a take begins.
     */
    offset_t nextCompEdgeAfter( offset_t columnPos ) const;

    /**
     * THE CROSSFADE THE AUDIO APPLIES AT A COMP BOUNDARY (QBX-196), as a span
     * in column frames, `[start, start + len)`; `len == 0` is a hard cut.
     *
     * A SEPARATE QUESTION, asked at a boundary `nextCompEdgeAfter` already
     * found — that walk keeps ignoring crossfades. `columnPos` must be a
     * segment's own `at`: an EXTENT edge, or a position that is no boundary,
     * answers a hard cut there, which is what the render does (an extent edge
     * is never crossfaded).
     *
     * NOT `twCompSegment::xfade`, and that is the whole point. The answer is
     * `twCompColumn::xfadeSpanOf` — the function `twCompColumn::runAt_nolock`
     * calls for `planPage` and `freezePage` — asked with the SAME state
     * `publishCompColumn` pushes into the column (the map, the active take, the
     * extents through `compExtentOf_`, the auto-fade through
     * `compAutoXfade_`). So it folds in the project auto-fade where a
     * boundary declares none, and both clamps, and it reads the CURRENT model
     * rather than the state the column was last resolved with. No lock, and
     * no column is built for it.
     */
    twCompColumn::XfadeSpan compXfadeAt( offset_t columnPos ) const;

    /**
     * Move a take's extent. The ONE writer, so the partial-take cache and the
     * column's own length cannot drift from the links they are derived from.
     * `len < 0` keeps the take's current length.
     */
    void setTakeExtent( int index, offset_t tStart, length_t len = -1 );

    /**
     * DOES ANY TAKE COVER LESS THAN THE COLUMN? Cached: the resolution rule
     * below asks on every resolve, and the answer changes only through
     * insertTake / removeTake / setTakeExtent / the write-through / a take's
     * own durationChanged.
     */
    bool hasPartialTake() const { return hasPartial_; }

    /**
     * THE RESOLUTION RULE — ONE PLACE HONOURS EXTENTS (plan 53 §4.1).
     *
     * A column with ANY partial take resolves through `twCompColumn` even when
     * its map is EMPTY. The original path hands the column position straight
     * to the active take, which is correct only while that take is
     * full-extent; `twCompColumn` is the one object that knows how to shift a
     * take's position by its tStart and contribute nothing outside its extent.
     *
     * So the comp column exists when there is a map OR a partial take, and
     * the degenerate column — no map, every take full — still takes the
     * ORIGINAL path, byte for byte (proposal 43 N2's reason, unchanged: an
     * extra page copy is bit-exact, but routing a stretched take's DSP state
     * through a second component's chaining is not).
     */
    bool resolvesThroughComp() const;   // the MODEL's answer: main thread (QBX-421)

    /**
     * EACH TAKE'S OWN GAIN IS APPLIED HERE, PER REGION (QBX-185) — so the
     * per-clip mix funnel must not apply one on top. See
     * `SObject::appliesOwnWindowGain`.
     *
     * Exactly `resolvesThroughComp()`, and necessarily the same predicate: it
     * is the condition under which a `twCompColumn` exists, and the column is
     * the thing that applies them. A degenerate column answers FALSE and its
     * active take's trim keeps reaching the mix through the clip entry, which
     * is what keeps it rendering byte for byte.
     */
    bool appliesOwnWindowGain() const override
    { return resolvesThroughComp(); }

    /**
     * PUBLISH THE COMP COLUMN (QBX-420): rebuild the `twCompColumn` from the
     * CURRENT model -- the takes, their extents, each take's own gain, the
     * project auto-fade, the map and the active take -- and publish it, with
     * whether this column routes through it, for the threads that render.
     * The same publish carries the rest of what the render reads (QBX-421):
     * the degenerate path's active take, the synthesised event sequence of
     * an event column, and the silent component.
     *
     * MAIN THREAD ONLY, and checked: off it the call is REFUSED, counted
     * (`twRtThreadGuard::mainThreadRefusals`, which every --test-case run
     * requires to be zero at exit) and, in a debug build, asserted. A worker
     * never rebuilds; it reads the column as last published.
     *
     * Called from every mutation of this column's own state, from
     * `bumpRenderChainEpoch` (an edit inside a take), from
     * `projectRenderPropertiesChanged` (the auto-fade), and from every
     * main-thread ask. A load needs nothing more: `readPostChildrenAttributes`
     * runs after the takes are read and is a mutation site like any other. Cheap enough for all of them: it
     * is what every ask used to do.
     */
    void publishCompColumn();
    /** An edit inside this column: republish before the track stales pages. */
    void bumpRenderChainEpoch() override;
    /** The project's auto-fade changed: republish (`sautofade::reapplyAll`). */
    void projectRenderPropertiesChanged() override;

    /**
     * The column's length as its TAKES imply it: max_i( tStart_i + len_i ).
     * What a file with no `duration=` attribute loads as, and the value that
     * makes `duration=` informative-or-absent on save.
     */
    length_t derivedDuration() const;

    /**
     * Set the column's own length WITHOUT touching a single take (plan 53
     * §4.1). The loader and `split-clip`'s per-half rebuild are the callers:
     * both already know every take's extent and must not have them clamped
     * underneath. Every OTHER length edit goes through setDurationAll /
     * applyWindowAll, which clamp.
     */
    void setColumnDuration( length_t duration );

    /**
     * Remove the take at index (the cut is released via its link refcount).
     * The removed take being active leaves activeTake_ = -1; indices above
     * shift down. Emits durationChanged so the track resyncs.
     */
    void removeTake( int index );

    /** Set the audible take (-1 = none). Emits activeTakeChanged and
     *  durationChanged (the track-sync signal: updateClip resets the clip's
     *  state chain, invalidateRenderPath re-freezes only this path). */
    void setActiveTake( int index );

    // --- window write-through (invariant 1′) -----------------------------
    //
    // A COLUMN EDGE MOVE CLAMPS EXTENTS, it does not overwrite them (plan 53
    // §4.1). A right-edge trim shortens every take that reaches past the new
    // end; a right-edge extend grows only the takes whose extent ENDED at the
    // old end — they were clamped BY the column, while a take that ended
    // earlier was not and must stay where the user put it.
    //
    // FOR A FULL-EXTENT COLUMN THIS IS EXACTLY THE OLD BEHAVIOUR: every take
    // reaches the old end, so a trim shortens all of them and an extend grows
    // all of them. The clamp is a generalisation that reduces to "set every
    // take's duration", which is why no existing column gate moves.
    //
    // A trim that would make a take EMPTY is NOT refused here: refusal needs a
    // verb that can reject, so it belongs to `resize-clip` (plan 53 A0b). The
    // model clamps to a minimum of one frame and says so in the log.

    /** Set the column's duration, clamping every take's extent into it. */
    void setDurationAll( length_t duration );

    // --- a COLUMN EDGE MOVE (QBX-466) -------------------------------------
    //
    // TRIMMING OR EXTENDING AN EDGE CHANGES EVERY LANE'S WINDOW IDENTICALLY,
    // AND NO LANE'S MATERIAL MOVES ON THE TIMELINE. The column's window moves
    // from [0, duration_) to [shift, shift + newDur) in its OWN (old) frames;
    // every take keeps its material exactly where it was:
    //   - a take that STARTED at the old start follows the left edge (its
    //     extent grows into, or gives up, the material before it, and its
    //     anchor moves by `edgeAnchorDelta`, which is what the edge moved by
    //     in the source domain);
    //   - a take that started LATER keeps its own start (its early edge is a
    //     comp decision, the mirror of the right-edge rule), unless the trim
    //     passes it, when it is clipped to the new start;
    //   - the right edge is `setDurationAll`'s clamp, unchanged;
    //   - the COMP MAP moves with the material: every boundary keeps its
    //     timeline position, the segment that sounded at the old start also
    //     sounds over an extension, and segments a trim passes collapse into
    //     the one sounding at the new start.
    // An extension reveals each take's OWN source from before its old start
    // (and silence where its recording holds nothing), the convention
    // extended-take-lane-shows-prior-material.
    //
    // ONE FUNCTION FOR THE LIVE DRAG AND THE COMMIT: the arranger's edge drag
    // writes this every mouse move from the geometry it captured at the press,
    // and `resize-clip` writes it at the release, so the preview IS what plays.
    // Before QBX-466 the live drag moved the active take alone, so every
    // other lane slid along under the pointer.
    struct TakeGeometry {
        offset_t tStart  = 0;
        length_t len     = 0;
        Fraction anchor  = Fraction( 0 );
        length_t loop    = 0;
        Fraction stretch = Fraction( 1 );
    };
    struct ColumnGeometry {
        length_t                  duration = 0;
        twCompMap                 map;
        std::vector<Fraction>     compTicks;
        std::vector<TakeGeometry> takes;
    };
    /** Everything an edge move changes, for an exact restore. */
    ColumnGeometry columnGeometry() const;
    /** Put back a columnGeometry() verbatim; false (and nothing changed)
     *  when the take count no longer matches. */
    bool restoreColumnGeometry( const ColumnGeometry &g );
    /** Where take `index` of `from` lands, in OLD column frames, under an
     *  edge move to [shift, shift + newDur). False when it would be EMPTY
     *  (what `resize-clip` refuses); `*ns`/`*ne` are then unclamped. */
    static bool edgeMovedExtent( const ColumnGeometry &from, int index,
                                 offset_t shift, length_t newDur,
                                 offset_t *ns, offset_t *ne );
    /** How far the REFERENCE take's anchor (the active take's, else take
     *  0's) moves, in the CONTENT's own units, when the left edge moves
     *  `shift` timeline frames: frames for audio, ticks for events. */
    Fraction edgeAnchorDelta( offset_t shift ) const;
    /** Apply an edge move computed FROM `from` (normally columnGeometry();
     *  the live drag passes the geometry it captured at the press). Takes
     *  that follow the left edge move their anchor by `*edgeAnchorDelta`, or
     *  by edgeAnchorDelta( shift ) when it is null. */
    void moveColumnEdges( const ColumnGeometry &from, offset_t shift,
                          const Fraction *edgeAnchorDelta, length_t newDur,
                          length_t loopLength, const Fraction &stretch,
                          bool revealSilence = false );

    // --- SILENCE IN A REVEALED REGION (QBX-472, cut inv. 10) --------------
    //
    // THE ALTERNATIVE TO extended-take-lane-shows-prior-material, chosen per
    // user (convention take-lane-reveal-silence-is-per-user; the Options
    // key `takes/extendReveals`). With `revealSilence` an edge move never
    // grows a take's extent past the source range that take was RECORDED
    // over: a follower of the left edge stops where its recording began, one
    // of the right edge where it ended, and the column frames in between are
    // covered by no take of that lane, which invariant 1' already plays as
    // silence and the painters already draw as no material. So preview and
    // playback agree by construction: there is no second reading of "silent".
    // Inside the recorded range the take's own material comes back, which is
    // what a trim followed by an extend needs.
    //
    // THE RECORDED RANGE is stored, because nothing else can tell it: in a
    // loop recording every pass shares one file, so the source just before
    // pass 2's start is pass 1's tail, and neither the window nor the file
    // says which frames were recorded FOR this take. It is captured when the
    // take ENTERS the column (`insertTake`, the one funnel: a recording, an
    // add-take, a split, a load), in the take's own source units (frames for
    // audio, ticks for events), so a slip or a stretch does not move it.
    // Serialized only where it says more than the current extent does
    // (`<recorded>`), so an untouched column writes exactly what it always
    // wrote. An edge move does not change it, so the edge move's undo needs
    // nothing new.
    //
    // READ AT THE EDIT, NEVER LATER: the preference picks what ONE edit
    // writes into the extents, and toggling it changes no existing take.
    struct RecordedRange {
        Fraction from = Fraction( 0 );
        Fraction to   = Fraction( 0 );
    };
    /** Take `index`'s recorded source range; false when there is no take. */
    bool takeRecordedRange( int index, RecordedRange *out ) const;
    /** Overwrite take `index`'s recorded range (the loader). */
    void setTakeRecordedRange( int index, const RecordedRange &r );
    /** `edgeMovedExtent`, and with `revealSilence` clamped to the take's
     *  recorded range wherever the move would GROW its extent. */
    bool revealedExtent( const ColumnGeometry &from, int index,
                         offset_t shift, length_t newDur, bool revealSilence,
                         offset_t *ns, offset_t *ne ) const;
    /** THE USER'S CHOICE, asked at the edit (`resize-clip` with no `reveal`
     *  named, the arranger's edge drag at its press). The shell installs the
     *  reader (this module cannot see the settings); none = prior material,
     *  the default. */
    using RevealPolicy = bool (*)();
    static void setRevealSilencePolicy( RevealPolicy p );
    static bool revealSilencePreferred();
    /** Set duration/loop/stretch on every take. Slip offsets are rescaled
     *  by newStretch/oldStretch (offsets live in the stretched OUTPUT
     *  domain — see CLIP_MODEL.md invariant 4). Extents clamp as above. */
    void applyWindowAll( length_t duration, length_t loopLength,
                         const Fraction &stretch );

    // --- SObject ---------------------------------------------------------
    std::shared_ptr<twComponent> getRootComponent() override;
    offset_t mapTimelineToComponentPos( offset_t off ) override;
    /**
     * A stack of EVENT takes resolves the way the audio side does (plan 53
     * §4.1's resolution rule). A DEGENERATE column -- no map, every take full
     * -- resolves to its active take, exactly as the audio delegation hands
     * out the active take's component (proposal 37 P1). A comped or partial
     * column SYNTHESISES one sequence from its takes along the comp map,
     * each take clipped to its extent, and returns it with an identity map
     * (QBX-189): the event twin of `twCompColumn`. Without this override the
     * track would route the stack into its event clip set -- contentKind()
     * says Event -- and get an empty record back, i.e. a silently mute
     * column.
     */
    twEventClipResolved resolveEventClip( offset_t clipPos ) override;
    /**
     * How many times this column has SYNTHESISED its event sequence (QBX-189).
     * A test seam (`assert-take-column eventBuilds=`): the track resolves the
     * column once per collect, i.e. once per page, so a rebuild there would
     * cost a whole-column collect per page. It must move only when the column
     * or a take changed.
     */
    int eventCompBuilds() const { return eventCompBuilds_.load(); }
    // Inv-1: resolve component + mapped position via the active take in
    // ONE call, so a take switch or lazy reader build can't split them.
    twResolvedClip resolveClip( offset_t off ) override;
    // Proposal 60 M7, D8: every take is a cut, a latency source (SObject).
    bool isLatencySource() const override { return true; }
    // Range-scoped invalidation. UNDER 1′ EVERY TAKE MAPS, not only the
    // active one: a comped or partial column makes an inactive take audible
    // over its own span, so an edit inside it must bump an epoch. The child's
    // ranges are shifted by its tStart (the base's ShiftMap already does that,
    // because tStart IS the take link's startTime) and INTERSECTED with its
    // extent — an edit outside the extent is windowed away and bumps nothing.
    QList<SDirtyRange> mapChildRangesToSelf(
        SLink *childLink, const QList<SDirtyRange> &childRanges ) override;
    // NO bumpRenderChainEpochRange OVERRIDE, AND THAT IS MEASURED rather than
    // assumed. A take column DOES own an engine component once it resolves
    // through `twCompColumn`, whose per-take `twView`s carry their own page
    // caches, so an override pushing the range into it looks obviously right
    // — and `STrack::bumpRenderChainEpochRange` already invalidates
    // `cpTrackMix_` over the same range, which reaches the column through the
    // clip entry it resolved. Added on a wrong diagnosis and then SABOTAGED:
    // with the push removed, all five of A0a's gates still pass, including
    // `take_extents_invalidate`, whose whole subject is this walk. A guard a
    // sabotage cannot bite is a guard with no reason to exist, and a second
    // invalidation of the same range is not free.
    //
    // (What actually made that diagnosis look right was the slip THROTTLE —
    // `SCut::SLIP_INVALIDATE_MS`, 333 ms, one immediate shot per process which
    // `add-take startOffset=` had already spent. See
    // `take_extents_invalidate.qxa`'s header.)
    //
    // (QBX-420 adds `bumpRenderChainEpoch`, which the base's range variant
    // calls, and it invalidates NOTHING: it republishes the column from the
    // model, on the main thread, before the track's own bump stales the
    // pages. The paragraph above is about pushing a RANGE into the column's
    // page caches, and still holds.)
    // Position walk (proposal 09 §15): a column is a window whose content is
    // its ACTIVE take — so the step is into that take, which is itself a
    // window and continues the chain. The base's childLinks() fallback would
    // descend into EVERY take and report an inactive one's arrangement as
    // sounding.
    //
    // UNDER 1′ THE STEP SUBTRACTS tStart and returns FALSE outside the extent:
    // the identity it used to be is the full-extent case of exactly that, and
    // a position the active take has no material for is not a position in it.
    bool windowStep( offset_t clipRel, SWindowStep &out ) const override;
    int seekTo( offset_t ) override;
    bool hasDuration() const override { return true; }
    length_t getDuration() const override;
    // Edit/signal-path duration (proposal 19 Phase 2b): blocking snapshot,
    // never the stale try-lock fallback. Used by durationChanged emitters.
    length_t getDurationBlocking() const override;
    /** The column's kind is its takes' kind (Audio while it is empty). */
    SContentKind contentKind() const override;
    // THE ACTIVE TAKE'S, WINDOWED TO ITS EXTENT since A0b (plan 53 §4.1 lists
    // this pair beside collectEnvelope/drawTake, and they landed together for
    // the reason A0a recorded: a preview is what the PAINTER reads, so
    // windowing one alone would have produced a half-windowed picture — an
    // envelope that stops at the extent inside a waveform that does not).
    // Outside the extent the probes are ZERO, which is how every consumer of
    // this seam already spells "no material".
    bool hasPreview() const override;
    int getPreview( preview_t *dest, offset_t start, length_t length,
                    offset_t nProbes ) override;
    QWidget *getDetailEditWidget( QWidget *parent ) override;
    QWidget *getInlineEditWidget( QWidget *parent ) override;
    SObjectRenderer *getInlineRenderer() override;

    int readPostChildrenAttributes( QDomElement &element ) override;

public slots:
    /** Generic duration setter (SObject slot): forwards to all takes. */
    void setDuration( length_t ) override;

signals:
    void activeTakeChanged( int index );

private slots:
    // A take cut's window changed (slip, duration, …). Forward as our own
    // durationChanged when it is the audible take, so the track resyncs.
    void onTakeCutChanged( length_t );
    // A take's EVENTS changed (a note edit, transpose, a tempo re-derivation):
    // drop the synthesised sequence (QBX-189).
    void onTakeEventsChanged( offset_t fromClipPos );

protected:
    int serializeSelfAttributes( QTextStream &o ) override;

private:
    // THE SILENT COMPONENT a stack with no take to hand out resolves to. Made
    // on the MAIN thread, by the first `publishCompColumn` (QBX-421), and read
    // by everyone through `std::atomic_load`; a first ask from a worker still
    // gets one, but is counted (`offModelThread_`).
    std::shared_ptr<twComponent> ensureSilence();

    int activeTake_ = -1;
    twCompMap compMap_;
    /**
     * THE COMP MAP'S SEGMENT POSITIONS IN TICKS, for an EVENT column only
     * (plan 53 P3, QBX-181). One entry per segment, parallel to
     * `compMap_.segments()`, or empty when there is nothing musical to track.
     *
     * The map says WHICH TAKE SOUNDS WHERE and its positions are column
     * FRAMES. For an audio column that is exactly right. For an event column
     * every position in sight is musical -- the takes' extents follow the bar
     * because their links are `timebase=beats` and their windows are
     * tick-native -- and the map did not follow, so a tempo edit left it
     * pointing at bars the takes no longer occupy. Measured on `main`, one
     * union column after `set-tempo bpm="60"`: the extents became
     * `[0-6144000; 1536000-3072000]` and the map still said
     * `0:0; 768000:1; 1536000:0`, i.e. the recording sounded over the bars
     * BEFORE the ones it was played over, and over none of its own.
     *
     * This is `SLink::startTicks_` for a comp map, and it works the same way:
     * written whenever the map is (`syncCompTicks_`), read back when the tempo
     * moves (`rederiveMusicalPositions`). NOT SERIALIZED, and it does not need
     * to be -- a project file carries one tempo, so re-deriving the ticks from
     * the loaded frames gives the same answer the writer had.
     */
    std::vector<Fraction> compTicks_;
    /** Capture `compMap_`'s positions as ticks; an event column only. */
    void syncCompTicks_();

    /**
     * THE COLUMN'S OWN LENGTH (invariant 1′). Not derivable from the takes
     * once one may be partial: W1's column, whose only full-extent take is an
     * inactive one, would otherwise report the active take's partial length.
     *
     * Serialized as `duration=` ONLY when it differs from derivedDuration(),
     * and derived as that maximum when the attribute is absent — which is
     * every file written before FORMAT_VERSION 3, so they all re-serialize
     * byte-identically.
     */
    length_t duration_ = 0;

    /** QBX-472: each take's RECORDED source range, keyed by its link (the
     *  take list reorders, a key does not). Written by insertTake, dropped by
     *  removeTake, overwritten by the loader. */
    std::map<const SLink *, RecordedRange> recorded_;
    /** The source range take `i`'s CURRENT extent shows. */
    RecordedRange currentSourceRange_( int i ) const;

    /** Cache behind hasPartialTake(); recomputed by refreshPartial_(). */
    bool hasPartial_ = false;
    void refreshPartial_();
    /**
     * The ONE body behind setDurationAll and applyWindowAll: move the column
     * to `duration` and CLAMP every take's extent into it (the rule spelled
     * above the two public setters). `wholeWindow` false preserves each take's
     * own loop and stretch, which is what setDurationAll promises.
     */
    void applyColumnLength_( length_t duration, bool wholeWindow,
                             length_t loopLength, const Fraction &stretch );

    // THE COMP COLUMN (proposal 43 N2), built ONLY when a map exists.
    //
    // With an EMPTY map this object hands out the ACTIVE TAKE's component
    // exactly as it always has, so every project written before proposal 43 --
    // and every golden -- renders through the same code as ever. That is not
    // compatibility theatre: an extra page copy is bit-exact, but routing a
    // stretched take's DSP state through a second component's chaining is not,
    // and no golden should have to prove that.
    //
    // PUBLISHED, NOT BUILT ON DEMAND (QBX-420). `publishCompColumn` fills it on
    // the main thread and stores it with `std::atomic_store`; the render
    // threads read it with `std::atomic_load` through `publishedCompColumn_`
    // and read `compRouted_` instead of the model's own predicate. Neither is
    // ever written off the main thread.
    std::shared_ptr<twCompColumn> cpComp_;
    std::atomic<bool> compRouted_{ false };
    // THE DEGENERATE PATH'S TAKE, as last published (QBX-421): the active
    // take's object and its extent start. A worker that does not route
    // through the column resolves through THIS, never through `activeTake_`
    // and the child list, which the main thread reassigns. Read and written
    // with `std::atomic_load` / `std::atomic_store`; written by
    // `publishCompColumn` only.
    struct RenderTake
    {
        SObject *take = nullptr;
        offset_t tStart = 0;
    };
    std::shared_ptr<const RenderTake> renderTake_;
    std::shared_ptr<const RenderTake> publishedTake_() const
    { return std::atomic_load( &renderTake_ ); }
    /** The published column (silence if none has been published yet). */
    std::shared_ptr<twComponent> publishedCompColumn_();
    /**
     * Does this column resolve through `twCompColumn`? On the main thread:
     * publish, then the model's own `resolvesThroughComp()`. Elsewhere: the
     * flag the last publish stored.
     */
    bool routesThroughComp_();
    /** The thread the model belongs to (the main thread, once one is marked). */
    static bool onModelThread_();
    /**
     * A MODEL READ the render must never make (QBX-421): false on the model's
     * thread; off it, COUNTED in `twRtThreadGuard::mainThreadRefusals()` --
     * which every --test-case run requires to be zero at exit -- and logged
     * once per `what`, then true. It does not refuse: the caller still reads,
     * because what is wrong is that it was reached, and the count says so.
     */
    static bool offModelThread_( const char *what );
    /**
     * Every mutation of this column's own state: drop the synthesised event
     * sequence AND republish the column. The one call the mutation sites make.
     */
    void compInputsChanged_();
    // The two inputs of the crossfade rule `publishCompColumn` and
    // `compXfadeAt` must agree on, read in ONE place each (QBX-196): take
    // `i`'s extent as the column receives it, and the project auto-fade in
    // frames.
    twCompColumn::TakeExtent compExtentOf_( int i ) const;
    int64_t compAutoXfade_() const;
    // Guards against per-take forwarding storms while setDurationAll/
    // applyWindowAll mutate every take; they emit ONE durationChanged after.
    bool forwardSuppressed_ = false;

    // THE SYNTHESISED EVENT SEQUENCE (QBX-189), the event twin of `cpComp_`.
    //
    // PUBLISHED on the MAIN thread, like the column (QBX-421): every mutation
    // that changes what the column sounds -- the map, the active take, a
    // take's extent, the column's length, a take's window or events -- moves
    // `eventCompGen_` and republishes, and `publishEventComp_` rebuilds when
    // the generation has moved since the last build. `resolveEventClip`, which
    // a collect calls once per page from whatever thread collects, only
    // `std::atomic_load`s what was published. It used to build here LAZILY,
    // on the collecting thread -- a worker, for an instrument's page.
    std::shared_ptr<const twEventSeq> buildEventComp_();
    void publishEventComp_();
    void invalidateEventComp_() { eventCompGen_.fetch_add( 1 ); }
    std::atomic<unsigned long long> eventCompGen_{ 1 };
    std::shared_ptr<const twEventSeq> eventCompSeq_;   // atomic_load/atomic_store
    unsigned long long eventCompSeqGen_ = 0;           // main thread only
    std::atomic<int> eventCompBuilds_{ 0 };
    std::shared_ptr<twComponent> cpSilence_ = nullptr;   // atomic_load/atomic_store
    STakeStackRendererInline *inlineRenderer_ = nullptr;
};

#endif // _STAKESTACK_H_
