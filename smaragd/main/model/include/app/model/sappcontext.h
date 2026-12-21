#ifndef _SAPPCONTEXT_H_
#define _SAPPCONTEXT_H_

#include <QList>
#include <QString>

#include "tw/core/twtypes.h"

class SProject;
class SLink;
class SObject;
class tw303aEnvironment;

namespace audio {
struct RenderParams;
class RenderSession;
}

/**
 * The narrow application context the core modules (model, actions,
 * persistence, selection, object slices) are allowed to see — proposal 14,
 * Phase 6. SApplication implements this; nothing below the UI layer may
 * include app/shell/sapplication.h anymore.
 *
 * Method names deliberately match SApplication's so the implementation is
 * pure inheritance; keep new methods to the MINIMUM a non-UI module truly
 * needs — every addition here is a coupling everyone below the shell gets.
 *
 * Threading: all methods are UI-thread unless noted; none may be called
 * from audio/render/record worker threads.
 */
class SAppContext {
public:
    virtual ~SAppContext() = default;

    // Document / engine context
    virtual SProject *getCurrentProject() const = 0;
    virtual tw303aEnvironment *get303aEnvironment() const = 0;

    // Re-fetch the project root's output and connect it to the speaker
    // (call after structural graph changes: add/remove/reparent track).
    virtual void rewireSpeaker() = 0;

    // Selection state (lives with the app until it grows its own service)
    virtual bool isSLinkSelected( SLink * ) const = 0;
    virtual void setSelectionFromPaths( const QList<QList<int>> &paths ) = 0;

    // Root-carrying variants (proposal 09 D21 / §3). A selection ACTION knows
    // which root its paths address and must write into THAT root's list --
    // otherwise a scripted set-selection over "Drums:0,0" lands in whichever
    // tab happens to be active. Non-pure and defaulting to the active-root
    // forms, so an implementation with no notion of roots (the test stub) is
    // unaffected.
    virtual void setSelectionFromPathsFor( const QList<QList<int>> &paths,
                                           const QString &root )
    { (void) root; setSelectionFromPaths( paths ); }
    virtual QList<QList<int>> getCurrentSelectionPathsFor( const QString &root ) const
    { (void) root; return getCurrentSelectionPaths(); }
    // toggle-selection's root-carrying form (QBX-328): resolve `paths` in
    // `root` and toggle each link in THAT root's list, not the active one's.
    virtual void toggleSelectionFromPathsFor( const QList<QList<int>> &paths,
                                              const QString &root )
    { (void) root; toggleSelectionFromPaths( paths ); }
    // add-to-selection / remove-from-selection's root-carrying forms
    // (QBX-334), as toggle-selection's above: resolve `paths` in `root` and
    // edit THAT root's list, not the active one's.
    virtual void addSelectionFromPathsFor( const QList<QList<int>> &paths,
                                           const QString &root )
    { (void) root; addSelectionFromPaths( paths ); }
    virtual void removeSelectionFromPathsFor( const QList<QList<int>> &paths,
                                              const QString &root )
    { (void) root; removeSelectionFromPaths( paths ); }
    virtual void addSelectionFromPaths( const QList<QList<int>> &paths ) = 0;
    virtual void removeSelectionFromPaths( const QList<QList<int>> &paths ) = 0;
    virtual void toggleSelectionFromPaths( const QList<QList<int>> &paths ) = 0;
    virtual QList<QList<int>> getCurrentSelectionPaths() const = 0;

    // Headless test artifacts
    virtual QString testOutputDir() const = 0;
    virtual bool ensureOutputDirExists() const = 0;

    // Services (for generic actions)
    // False when the render did not start (QBX-145): no thread runs, nothing
    // stays suspended, and *error (when given) carries the reason. A caller
    // must not wait on a render this returned false for.
    virtual bool startRender( const audio::RenderParams &params,
                              QString *error = nullptr ) = 0;
    virtual bool isRenderingActive() const = 0;
    // The session of the most recent startRender() (QBX-152), so a caller
    // that waited for isRenderingActive() to turn false can read THAT
    // render's outcome: lastSuccess() and errorMessage(). Stopping is not
    // succeeding -- a writer that fails mid-stream ends the render with a
    // partial file on disk. Null before the first render. Not pure, so the
    // test stubs that never render need not answer; a caller must treat
    // null as "no outcome", never as success.
    virtual audio::RenderSession *renderSession() const { return nullptr; }
    // Start/stop transport playback (speaker output + playing flag).
    virtual void setPlaybackRunning( bool play ) = 0;
    // The global locator, in project frames. Proposal 37 P5 needed it: a
    // set-track-volume / set-track-mute on a track that carries a READ lane
    // becomes a point ON that lane. "Where" is playheadEditPos() since
    // QBX-427 (below).
    virtual offset_t getGlobalLocatorPos() const = 0;
    // THE POSITION AN EDIT "AT THE PLAYHEAD" ACTS AT (QBX-427, the author's
    // rule at-the-playhead-means-heard-position; shell inv. 6). While the
    // transport runs that is the HEARD position, the drawn playhead (the
    // locator less out + D, never below the hold floor), never the raw
    // locator; while it is stopped, the locator itself. A Read lane's point
    // (set-track-volume / -pan / -mute), a control's automation write tick,
    // "split at the playhead", the end of a write pass at Stop and the
    // virtual keyboard's step write all ask this. Not pure: a context with no transport answers the locator.
    virtual offset_t playheadEditPos() const { return getGlobalLocatorPos(); }

    // A LIVE-LANE input changed (proposal 21 L1b, design §3 "plan rebuild
    // triggers"): a track was armed or disarmed, or its trackInput /
    // monitorMode moved. The shell rebuilds the live plan; every other
    // implementation may ignore it, which is why it is not pure.
    //
    // It is a NOTIFICATION, not a command: the verbs stay pure model edits and
    // the arm/disarm sequence (retire -> setLiveOwned -> rewire -> epoch ->
    // publish) lives in one place, where the pump and the speaker are.
    virtual void liveLanesChanged() {}

    // THE GRAPH'S PATH LATENCY WAS JUST RE-PUBLISHED (proposal 60 M8, D12):
    // SProject::publishLatency() ran, after an edit or a plugin's real latency
    // change. The shell hands a RUNNING transport the new read-ahead at once
    // (twSpeaker::followPathLatency); with the transport stopped there is
    // nothing to do, the next start reads it. A notification, not pure.
    virtual void pathLatencyPublished() {}

    // A PLUGIN'S LATENCY REALLY CHANGED (proposal 60 M8, D7): raised by
    // SPluginSlot, after it re-published the path, on the next turn of the
    // event loop. The shell republishes the live plan. Never raised for a
    // re-report of the same value.
    virtual void pluginLatencyChanged() {}

    // THE PROJECT CHANGED BY SOMETHING THAT IS NOT AN ACTION, so it makes no
    // undo step (QBX-313: SActionHistory::markModified(), QUndoStack::
    // resetClean()). SApplication overrides it; model code that learns of
    // such a change on its own - SPluginSlot's compare after a plugin's
    // values report found a real difference (QBX-479) - raises it here.
    // Not pure: a context with no undo stack has nothing to mark.
    virtual void markProjectModified() {}

    // Process-wide instance, set once by SApplication at startup.
    static void setInstance( SAppContext *ctx );
    static SAppContext &get();
    // False in a unit test that runs model code without an application (and
    // before SApplication's constructor). Code that only CONSULTS the runtime
    // (proposal 56 Q2: "is a render running?") asks this first instead of
    // tripping get()'s assert.
    static bool hasInstance() { return instance_ != nullptr; }

private:
    static SAppContext *instance_;
};

#endif
