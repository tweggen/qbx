#ifndef _SEVENTEDITORVIEW_H_
#define _SEVENTEDITORVIEW_H_

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <functional>
#include <vector>

#include "app/objects/midi/smidisequence.h"
#include "tw/core/twfraction.h"
#include "tw/core/twtypes.h"

class SAction;
class SEventTimeAxis;
class SLink;
class SMidiCut;
class SProject;

/**
 * SEventEditorView - the abstract face every event editor presents to the dock
 * (proposal 37 6.2).
 *
 * The dock owns the toolbar, the ruler and the CLIP PATH; a view owns nothing
 * but a way to draw a snapshot of that clip and a way to commit an edit. That
 * split is what lets a tracker grid, a score and a drum grid be added later as
 * pure additions: they are bound to the same clip snapshot, the same time axis
 * and the same batch verbs, and the dock never learns which one it is showing.
 *
 * THE RULES A SUBCLASS INHERITS (and must not re-spell):
 *
 *  1. NEVER cache an SLink* or an SMidiCut*. A view holds an index PATH and
 *     re-resolves it on every use (timeline invariant 8) - any action can
 *     destroy a selected link, and this codebase has been burned by exactly
 *     that use-after-destruction.
 *  2. EVERY edit commits through a P1 verb, one action per GESTURE (timeline
 *     invariant 3). A drag of N notes is one `set-notes`, not N `add-note`s;
 *     the live drag paints a preview out of `drag_` and touches no model at
 *     all, and the release REVERTS the preview and submits the action.
 *  3. Positions cross the tick<->frame boundary only through the project's
 *     twTempoMap and the clip's own rate (POSITION_DOMAINS rule 7). The
 *     helpers below are the only place this module does that arithmetic.
 */
class SEventEditorView : public QWidget
{
    Q_OBJECT
public:
    explicit SEventEditorView( QWidget *parent = nullptr );
    ~SEventEditorView() override;

    /** Registry key ("pianoroll"), and the label the kind switch shows. */
    virtual QString kind() const = 0;

    /**
     * The clip this view edits: an index path inside the ROOT that holds it
     * (QBX-244). `root` is a root NAME as splacements::rootNamed() reads one
     * -- empty for the master, an arrangement's or an asset's name otherwise.
     * Until QBX-244 the path was resolved against the master unconditionally,
     * so an event clip inside an arrangement could not be edited here at all.
     */
    void setClip( const QString &root, const QList<int> &clipPath );

    /**
     * EVERY EXIT RELEASES (QBX-434, inv. 24): let go of whatever the view is
     * auditioning - a key held on the piano roll's key column. setClip() calls
     * it for a DIFFERENT clip, the dock for an editor-kind switch and for its
     * own closing. A kind that plays nothing does nothing.
     */
    virtual void releaseAudition( const char *why ) { (void) why; }
    const QList<int> &clipPath() const { return clipPath_; }
    const QString &clipRoot() const { return clipRoot_; }

    /** The shared axis. Not owned; the dock outlives every view. */
    void setTimeAxis( SEventTimeAxis *axis );
    SEventTimeAxis *timeAxis() const { return axis_; }

    /** Grid division as the toolbar spells it ("1/16", "1/8t"). */
    void setGrid( const QString &grid );
    const QString &grid() const { return grid_; }

    /** Re-resolve the clip and repaint. Cheap, idempotent, re-entrancy safe. */
    virtual void refresh();

    /**
     * The test face (`assert-event-editor`). The BASE fields, in this order:
     *
     *     kind=<kind>|notes=<n>|grid=<div>|linked=<0/1>|empty=<0/1>|selection=<n>
     *
     * The order is load-bearing: the qxa `contains=` matches a CONTIGUOUS
     * substring, so a case asserts "notes=1|grid=1/16|linked=1" as one string.
     * A subclass appends its own fields AFTER these.
     */
    virtual QString describe() const;

    /** Extra fields a subclass appends to describe(). Empty by default. */
    virtual QString describeExtra() const { return QString(); }

    /** How many notes the view currently shows, and how many are selected. */
    virtual int noteCount() const = 0;
    virtual int selectionCount() const = 0;

    /**
     * The horizontal span, in this widget's pixels, over which the view draws
     * TIME - what the dock's scroll bar pages over (QBX-216). The base answer
     * is the whole width; a view with a key column or a vertical scroll bar
     * narrows it.
     */
    virtual int timeLeft() const { return 0; }
    virtual int timeRight() const { return width(); }

    /**
     * The bound clip's placement on the TIMELINE, in frames: [start, end).
     * False when nothing is bound. What the scroll bar's range must cover.
     */
    bool clipFrames( offset_t *start, offset_t *end ) const;

    // --- the playhead (QBX-433, CONTRACT inv. 22) -------------------------
    //
    // The line the view draws where the transport is HEARD (the author's rule
    // at-the-playhead-means-heard-position, and event-editor-playhead-line-
    // no-follow). ONE function computes it and BOTH the paint and the seam
    // call it, so the seam cannot report a line the paint does not draw.
    //
    // Its source is SApplication::drawnPlayheadPos(), the very function the
    // arranger's cursor reads (SMVActualView::localPlayhead), with the QBX-424
    // hold at Play and settle at Stop inside it -- never the raw locator and
    // never a recomputation of out + D here. In an ARRANGEMENT root that
    // master frame is walked down through whatever places the root with
    // splayhead::derivedPos, the same walk the arrangement tab's cursor takes,
    // and while the root is not heard the line RESTS where it was last heard
    // (parkedFrame_), dimmed, as the tab's cursor does.
    //
    // The view NEVER scrolls to follow it: an x outside the time span is
    // simply not drawn. Only the shell's link to the arranger moves the axis.
    struct Playhead {
        bool     valid    = false;  // a clip is bound and an axis is set
        bool     playing  = false;  // the transport runs
        offset_t master   = 0;      // drawnPlayheadPos(), a MASTER frame
        offset_t frame    = 0;      // the same moment in the clip's root
        bool     sounding = false;  // the root is heard at `master`
        bool     inClip   = false;  // `frame` inside the clip's [start, end)
        int      x        = 0;      // WIDGET x: timeLeft() + the axis's x
        bool     visible  = false;  // timeLeft() <= x < timeRight()
        // Drawn bright exactly when the edited clip is under the heard
        // playhead in a root that is heard; dimmed otherwise (outside the
        // clip's span, or the root not sounding). Stopped, the same rule
        // applies at the locator, as the arranger's cursor does.
        bool bright() const { return sounding && inClip; }
    };
    Playhead playhead() const;

    /**
     * The keys the bound clip SOUNDS at `ph` (QBX-432, inv. 23): what the
     * playback walk itself produces at that frame. A one-clip twEventClipSet
     * holding this placement, resolved through SObject::resolveEventClip
     * exactly as STrack inserts it into its own clip set (the set the
     * instrument slot and the MIDI-out pump collect), is collected over
     * [frame, frame + 1): its chase notes are what is sounding, and a note-on
     * or note-off at the frame itself is applied on top. Keys AS HEARD, the
     * clip's transpose included. Empty unless the transport runs and the root
     * is heard: while stopped nothing sounds.
     */
    QSet<int> soundingKeys( const Playhead &ph ) const;

    /**
     * The seam (`assert-piano-roll-playhead`), from playhead() itself:
     *
     *   playing=<0|1>|master=<f>|frame=<f>|x=<px>|visible=<0|1>|
     *   sounding=<0|1>|inClip=<0|1>|bright=<0|1>|moves=<n>|
     *
     * `moves` counts the column changes the view's own globalLocatorMoved
     * handler saw since the clip was bound: the wiring that repaints the line
     * as it moves. Fields are appended, never inserted.
     */
    QString describePlayhead() const;

protected:
    /**
     * The playhead may have moved (globalLocatorMoved, transportRunningChanged,
     * a rebind). The base repaints the line's old and new columns and counts
     * the move; a subclass that draws more off the playhead (the piano roll's
     * playback-lit keys) re-derives it here. `ph` is playhead().
     */
    virtual void playheadChanged( const Playhead &ph );

private:
    void onPlayheadSignal();
    mutable offset_t parkedFrame_ = 0;   // where the root was last heard
    int              lastPlayheadX_ = -1;  // the column last invalidated
    int              playheadMoves_ = 0;

protected:
    /**
     * A resolved clip. Built fresh at every use and NEVER stored in a member
     * (rule 1 above). `valid()` is the only gate a caller needs.
     */
    struct Resolved {
        SProject      *project = nullptr;
        SLink         *link    = nullptr;   // the placement (timeline start)
        SMidiCut      *cut     = nullptr;   // the window
        SMidiSequence *seq     = nullptr;   // the content
        bool valid() const { return project && link && cut && seq; }
    };
    Resolved resolve() const;

    // --- the tick <-> frame <-> pixel chain (rule 3) ----------------------
    //
    // A content tick is the domain `add-note` / `set-notes` speak; a timeline
    // frame is the domain the axis speaks. The window's anchor and rate sit
    // between them, exactly as SMidiCut::timelineToSourceExact spells it.
    offset_t frameOfTick( const Resolved &r, qint64 tick ) const;
    qint64   tickOfFrame( const Resolved &r, offset_t frame ) const;
    int      xOfTick( const Resolved &r, qint64 tick ) const;
    qint64   tickOfX( const Resolved &r, int x ) const;

    /** The grid division in CONTENT ticks (0 when it does not parse). */
    qint64 gridTicks( const Resolved &r ) const;
    /** Snap a content tick to the current grid. */
    qint64 snapTick( const Resolved &r, qint64 tick ) const;

    /** The clip's notes, sorted, straight out of the content table. */
    std::vector<SEvent> notesOf( const Resolved &r ) const;

    /**
     * Commit an absolute new NOTE state as ONE `set-notes` (rule 2). Non-note
     * events are untouched by the verb, so drawing never destroys CCs.
     */
    // `gesture` is SSetNotesAction's merge token: 0 (the default) makes this
    // edit its own undo step, which is what every surface that commits ONCE
    // wants. A surface that submits a stream within one gesture -- the
    // auto-repeating arrow keys -- passes the same token each time so the
    // hold collapses into one step (QBX-203).
    void commitNotes( const Resolved &r, const std::vector<SEvent> &notes,
                      quint64 gesture = 0 );

    /**
     * Every edit this view (or a subclass) commits goes through here: the
     * action is STAMPED with the clip's root before it is submitted, so a
     * bare `clipPath_` resolves in the tree it was taken from and its inverse
     * inherits the same root (applyPropagatingRoot). Never submitAction()
     * directly from a view.
     */
    void submitForClip( SAction *a ) const;

    QString         clipRoot_;   // empty == the master (rootNamed's reading)
    QList<int>      clipPath_;
    SEventTimeAxis *axis_ = nullptr;
    QString         grid_ = QStringLiteral( "1/16" );
};

/**
 * The KIND REGISTRY (proposal 37 6.2). A view kind registers itself from a
 * static initializer in its own .cpp, exactly as the actions and the loader
 * factories do - which is why `app_ui` must stay an OBJECT library.
 *
 * The dock therefore has no list of editors in it: adding a tracker grid is a
 * new file plus one static initializer, and the kind switch grows an entry.
 */
class SEventEditorRegistry
{
public:
    using Factory = std::function<SEventEditorView *( QWidget * )>;

    static SEventEditorRegistry &instance();

    /** `kind` is the registry key AND the `assert-event-editor kind=` value. */
    void registerKind( const QString &kind, const QString &label, Factory f );

    /** Registration order, which is the order the kind switch lists them. */
    QStringList kinds() const;
    QString labelFor( const QString &kind ) const;
    /** Null for an unknown kind. */
    SEventEditorView *create( const QString &kind, QWidget *parent ) const;

private:
    SEventEditorRegistry() = default;
    struct Entry { QString kind; QString label; Factory factory; };
    std::vector<Entry> entries_;
};

#endif // _SEVENTEDITORVIEW_H_
