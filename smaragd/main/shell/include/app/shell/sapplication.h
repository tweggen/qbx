
#ifndef _SAPPLICATION_H
#define _SAPPLICATION_H

#include <memory>
#include <atomic>

#include "tw/graph/tw303aenv.h"
#include "tw/graph/twcomponent.h"
#include "tw/render/render_session.h"
#include "tw/playback/playback_context.h"
#include "tw/metering/tw_level_probe.h"
#include "app/model/sappcontext.h"
#include <QApplication>
#include <QElapsedTimer>
#include <QString>
#include <QHash>
//#include <qptrlist.h>

class tw303aEnvironment;
class twSpeaker;
class twWhiteNoise;
class SObject;
class SLink;
class SProject;
class SActionHistory;
class SAction;
class SMidiOutPump;
class SMidiInputHub;
class SAutomationRecorder;
class SLiveMonitor;
class SAudioRecorder;
class SMidiRecorder;
class SSamplerKeyTaps;
class SKeyAudition;
class SMediaAccountManager;
class QTimer;

typedef QList<SLink*> SSelectionList;

/**
 * This object glues all wires together.
 *
 * Besides other things, it contains various stuff that should
 * not be here and later hopefully will migrate to proper
 * objects:
 * - The default speaker output object.
 */
class SApplication
    : public QApplication,
      public audio::PlaybackContext,  // app services for twSpeaker (proposal 14, Phase 0)
      public SAppContext              // app services for the core modules (Phase 6)
{
    Q_OBJECT
public:
    SApplication( int &argc, char **argv );
    virtual ~SApplication();
    static SApplication &app();

    std::shared_ptr<twSpeaker> getSpeaker() const;
    tw303aEnvironment *get303aEnvironment() const override;

    SLink *getCurrentSelectedSLink() const;

    // --- Selection is PER EDITOR ROOT (proposal 09 §3) --------------------
    //
    // One global selection was wrong the moment two arrangers could be on
    // screen: selecting a clip in the drums tab must not be deleted by a menu
    // action driven from the master tab. The selection is therefore kept per
    // ROOT -- keyed by arrangement name, empty for the master -- and the
    // ACTIVE tab's list is the app-wide one every existing reader sees, which
    // is exactly what §3 specifies ("the active tab publishes itself as the
    // current selection context").
    //
    // Per ROOT rather than per VIEW, and the two are the same thing here: the
    // shell dedups by root identity, so one root has at most one view. Keying
    // on the root means the storage needs no view pointer and survives a tab
    // being closed and reopened -- closing a tab destroys a view, and losing
    // the selection with it would be a second surprise.
    void setActiveSelectionRoot( const QString &root );
    const QString &activeSelectionRoot() const { return activeSelectionRoot_; }

    // Root-explicit forms. The selection ACTIONS use these with the root they
    // carry (D21), so a scripted set-selection over "Drums:0,0" lands in
    // Drums' list whichever tab happens to be active. The bare forms above
    // mean the active root and are what the UI uses.
    void addSelectedSLink( SLink *lk, const QString &root );
    void unselectSLink( SLink *lk, const QString &root );
    void clearSelection( const QString &root );
    const SSelectionList &selectionListFor( const QString &root ) const;

    // Every root's `current` must be null or a MEMBER of that root's own list.
    // Pointer comparisons only, so the question is answerable on a root that
    // holds a stale entry -- which is what makes it the oracle for the
    // `current` half of QBX-230's purge: emptying the lists and leaving a
    // per-root `current` on the freed link breaks exactly this, and breaks it
    // without anything having to dereference the dead pointer to notice.
    // Names the first offending root in *offending when it answers false.
    bool selectionCurrentIsConsistent( QString *offending = nullptr ) const;

    // Is this link in ANY root's selection, not just the active one? The
    // destroyed() wire is per LINK and not per root (see addSelectedSLink), so
    // an unselect may only drop that wire once no root carries the link any
    // more -- dropping it while another root still holds the link strands that
    // root with a pointer nothing will ever purge, which is QBX-230 by hand.
    bool isSLinkSelectedAnywhere( const SLink *lk ) const;

    // Drop EVERY root's selection. A project swap deletes the whole object
    // graph, so every pointer in `selections_` belongs to the document being
    // closed -- while `selections_` is keyed by arrangement NAME, which the
    // next document re-registers. SProject::clearArrangements' own comment
    // states the rule this answers: anything held in a by-name registry rather
    // than in the object tree has to be dropped explicitly, or it is inherited
    // by the document being opened (proposal 09 M1). QBX-230.
    //
    // CALLED AT BOTH DOCUMENT BOUNDARIES, which is the whole of QBX-234.
    // There are two and only two: the project POINTER changes
    // (setCurrentProject), or a load replaces the contents IN PLACE
    // (SProject::arrangementsCleared). The second one is the master root's
    // only hope -- `selections_` is keyed by arrangement NAME, the master's
    // key is QString(), and a nameless root is never unregistered -- and a
    // load never crosses the first, because it loads INTO the same SProject.
    // One function for both, so the two boundaries cannot answer differently.
    void clearAllSelections();

    bool isSelectionEmpty() const;
    bool isSLinkSelected( SLink * ) const override;
    const SSelectionList &getSelectionList() const;

    // Path-based selection methods (for action-backed operations)
    void setSelectionFromPaths(const QList<QList<int>> &paths) override;
    void setSelectionFromPathsFor(const QList<QList<int>> &paths,
                                  const QString &root) override;
    QList<QList<int>> getCurrentSelectionPathsFor(const QString &root) const override;
    void toggleSelectionFromPathsFor(const QList<QList<int>> &paths,
                                     const QString &root) override;
    void addSelectionFromPathsFor(const QList<QList<int>> &paths,
                                  const QString &root) override;
    void removeSelectionFromPathsFor(const QList<QList<int>> &paths,
                                     const QString &root) override;
    void addSelectionFromPaths(const QList<QList<int>> &paths) override;
    void removeSelectionFromPaths(const QList<QList<int>> &paths) override;
    void toggleSelectionFromPaths(const QList<QList<int>> &paths) override;
    QList<QList<int>> getCurrentSelectionPaths() const override;

    // SLink-based selection action submission (convenience for UI)
    void submitSetSelectionAction(SLink *link);
    void submitAddSelectionAction(SLink *link);
    void submitToggleSelectionAction(SLink *link);
    void submitClearSelectionAction();

    SProject *getCurrentProject() const override;
    void setCurrentProject( SProject * );
    // Push the per-user solo scope (SOpt::SoloScope) onto the current
    // project (QBX-256). Called when the project changes and whenever the
    // option is written; public so nothing has to fake a settings change to
    // apply it.
    void pushSoloScope();
    // Re-fetch the project root component's first output and connect it to
    // the speaker. Call this when the synth graph has changed (tracks
    // added, busses inserted, etc.) so that playback uses the current
    // wiring rather than the snapshot taken at project-creation time.
    void rewireSpeaker() override;
    offset_t getGlobalLocatorPos() const override;   // SAppContext (proposal 37 P5)
    // The last position the user explicitly NAVIGATED the playhead to — a
    // click on the timeline, "0"/Home (go to range start), End (go to range
    // end), or the testkit's `set-locator` verb. Deliberately NOT the same
    // thing as getGlobalLocatorPos(): that one also moves under playback and
    // under Stop's own "second press returns to 0" convenience, neither of
    // which is a navigation. Space resumes playback from HERE (item o);
    // Shift+Space resumes from getGlobalLocatorPos() instead, unchanged.
    offset_t lastNavigatedLocatorPos() const { return lastNavigatedLocatorPos_; }
    // Record a direct user navigation of the playhead (see
    // lastNavigatedLocatorPos above). Called ALONGSIDE setGlobalLocatorPos, at
    // the few call sites that are genuinely a user picking a position — never
    // from playback advance, never from Stop's reset-to-0, never from the
    // count-in/pre-roll or MIDI-record preamble's own internal seeks.
    void noteUserNavigatedLocator( offset_t pos ) { lastNavigatedLocatorPos_ = pos; }
    // Store the playback position from the REALTIME AUDIO THREAD. This only does
    // an atomic store — it must NOT emit any Qt signal or otherwise touch QObject
    // machinery, because doing so from the raw render std::thread makes Qt adopt
    // that thread; the adopted thread's Qt-TLS cleanup then runs during DLL
    // THREAD_DETACH at thread exit and deadlocks the join() in stopOutput(). The
    // UI playhead is instead driven by a main-thread QTimer (see pumpLocator()).
    void setGlobalLocatorPosRealtime( offset_t );
    // QBX-237 TEST ENTRY POINT (`advance-locator`): ONE tick of the playback
    // poll, with the position the audio thread would have stored -- the
    // realtime store, then pumpLocator(), so globalLocatorMoved AND
    // locatorAdvanced fire exactly as they do under playback, with no device
    // and no wall clock. Main thread only.
    void tkPumpLocatorTo( offset_t o ) { setGlobalLocatorPosRealtime( o ); pumpLocator(); }
    bool isPlaying() const;
    bool isRenderingActive() const override;
    bool isRecordingActive() const;
    // Proposal 34: is the metering pump running? (Also true during the decay
    // tail after the transport stops.)
    bool isMeteringActive() const;
    // The MASTER level at `pos` — read from the frozen pages of the very
    // component the engine plays (rootComponent()), by the same page-probe
    // mechanism the per-track meters use, so master and tracks agree. False when
    // there is nothing to measure (no project, or no frozen page at pos).
    // Consequence of reading the graph rather than the device: an underrun reads
    // as normal level, not as a dip.
    bool masterLevel( offset_t pos, twLevelSample &out );
    // N-lane form (proposal 36 B8) plus the width to ask for: the mixer root's
    // declared channel count, i.e. the project's.
    bool masterLevel( offset_t pos, twLevelSampleSet &out, int wantLanes );
    int  masterChannels();
    // Locator position captured when the current recording began. The view uses
    // it (with the live locator) to draw the growing in-progress capture region.
    offset_t recordingStartFrame() const { return recordingStartFrame_; }
    void setRecordingStartFrame( offset_t f ) { recordingStartFrame_ = f; }
    SActionHistory *actionHistory() const;
    // The project changed by something that is not an action, so it makes no
    // undo step: SActionHistory::markModified() (QBX-313). Also reached
    // through SAppContext by model code (QBX-479).
    void markProjectModified() override;
    void submitAction(SAction *action);

    audio::RenderSession *renderSession() const override;
    bool startRender(const audio::RenderParams &params, QString *error = nullptr) override;

    // THE RUN BARRIER (proposal 37 D4 / 4.4). A "run" is one contiguous
    // traversal of the graph by a consumer: an offline render, or a playback
    // start. Instruments are the only CLASS-1 components in the graph whose
    // state is not position-addressed - a synth voice carries its envelope
    // across pages - so a run that inherits the previous run's continuity
    // renders different audio for the same position. Two renders of the same
    // project would then not be byte-identical, which is F4.
    //
    // The barrier is: for every track whose slot 0 is an INSTRUMENT,
    //   1. slot->forgetContinuity()            - the processor stops believing
    //      the next page continues the last one, so it repositions (reset +
    //      chase + pre-roll K, D4) instead of continuing stale voices; and
    //   2. invalidateRenderPathRange(pos, INT64_MAX) - the app-side path walk
    //      up to the root, which is the ONLY thing that carries a change from a
    //      tap up to the components the consumers ask (F13).
    // In that ORDER: a page rendered after the epoch bump is then guaranteed to
    // have seen the cleared continuity, and one rendered in between is staled by
    // the bump and re-rendered. Effects are deliberately NOT barriered - their
    // splice at a page boundary is what they do today.
    //
    // MAIN THREAD ONLY, and always BEFORE the run's first demand: from
    // startRender() before the session thread spawns, and from every play-start
    // path immediately before twSpeaker::startOutput() (which performs the
    // engine's pre-readahead seekTo + startReadahead on this thread). NOT from
    // setGlobalLocatorPos - a stopped locate demands nothing, and requestSeek
    // only runs while playing. NEVER from the readahead thread, and never on a
    // seek during playback or a loop wrap: those keep today's page-boundary
    // splices (a mid-page re-stale would be an audible switch at an arbitrary
    // offset, F14).
    //
    // Idempotent under any ordering: a late barrier costs one re-render, never
    // a wrong page served as current (verify-at-publish self-staleness,
    // schedule inv. 8). A project with no instrument does nothing at all.
    void beginRun( offset_t pos );

    // AUDIO RECORDING (proposal 21 L3b). One recorder per app; it owns the
    // take, the growing clip and the placement. Never null after construction.
    SAudioRecorder *audioRecorder() const { return audioRecorder_.get(); }
    SSamplerKeyTaps *samplerKeyTaps() const { return samplerKeyTaps_.get(); }
    // MIDI RECORDING (proposal 21 L4 = 37 P8b). The SECOND recorder, and the
    // split between them is by TRACK INPUT rather than by two record buttons:
    // an armed track whose `trackInput` is `midi:`/`keyboard` belongs to this
    // one, every other armed track to the audio recorder. A record start runs
    // both, so a project with an armed guitar and an armed synth part records
    // both in one pass. Never null after construction.
    SMidiRecorder *midiRecorder() const { return midiRecorder_.get(); }
    /// Begin a take on every armed track, audio and MIDI. False when nothing
    /// is armed or the audio input would not open for the audio half.
    ///
    /// COUNT-IN AND PRE-ROLL (proposal 21 L5) are handled HERE, around the two
    /// recorders, because they are TRANSPORT behaviours and neither recorder
    /// owns the transport on its own. With either configured and the transport
    /// stopped this returns true immediately and the take begins later, from
    /// `pumpRecordPreamble()`; `recordPreambleActive()` says so.
    bool startRecording();
    /// End the take and commit the placement as ONE undo step for the whole
    /// PRESS, however many recorders contributed. A preamble still running is
    /// CANCELLED (nothing was recorded yet).
    ///
    /// CONTRACT CHANGE (plan 53 §5.4, QBX-165). This said "one undo step per
    /// recorder", and that was both the documented intent and a bug: an armed
    /// audio track plus an armed MIDI track cost TWO undos, and the count
    /// depended on what was captured, because the audio recorder returns
    /// before its macro when it has nothing placeable. One press is one
    /// gesture, so it is one step.
    ///
    /// A recorder that already ended ITSELF at the punch-out is committed
    /// here with the rest (QBX-190); see `recorderPunchedOut()`.
    void stopRecording();
    /**
     * A RECORDER ENDED ITS CAPTURE AT THE PUNCH-OUT (QBX-190). Called from
     * that recorder's own tick, after its phase 1 (`endCapture_()`), with its
     * take PENDING and not committed.
     *
     * The press ends when its LAST half does: while another recorder is still
     * capturing this does nothing, and the one that ends last calls it again.
     * Then it is `stopRecording()`, so every pending half commits inside ONE
     * record-commit scope and the transport and locator are handled once, as
     * for a `record-stop`.
     *
     * WHY THE HALVES END APART. Each recorder ends on its own clock and must:
     * the MIDI half when the PLAYHEAD passes the out point, because its clock
     * is only valid while the transport runs; the audio half when its recorded
     * MATERIAL does, one input latency later, or the take loses its tail. Each
     * used to commit on its own tick, inside its own scope, and the two scopes
     * never overlapped: a punched mixed press was TWO undo steps. Neither
     * recorder's clock is moved by this -- only WHEN the commits run.
     *
     * WHO STOPS THE TRANSPORT. The press, here: a MIDI-only punch used to
     * commit its take and leave the transport rolling, because only
     * `stopRecording()` gives back the transport a MIDI-only take owns, and a
     * punch-out never went there.
     */
    void recorderPunchedOut();

    /// --- the recording as ONE thing, for the record dialog (QBX-290) -----
    ///
    /// The dialog used to watch the AUDIO recorder alone, so a MIDI-only take
    /// (the audio half refused with "no armed tracks" while the MIDI half
    /// recorded) was reported as a failed recording at its first poll. These
    /// answer for the PRESS instead, whichever recorders took part.
    ///
    /// In progress: a take is running, or its count-in / pre-roll is.
    bool recordingInProgress() const
        { return isRecordingActive() || recordPreambleActive(); }
    /// How long the take has run: the audio recorder's captured length when
    /// it has a half in the take, otherwise the wall-clock time since the
    /// MIDI half began (a MIDI recorder holds no growing content to measure,
    /// and a cycle wraps the locator, so the playhead cannot stand in).
    double recordedSeconds() const;
    /// The error of a recorder that TOOK PART in the last take, or empty. A
    /// recorder that refused to start (nothing armed for it) is not an error
    /// of the take: both refusing is startRecording() returning false.
    QString recordingError() const;
    /**
     * WHY A PRESS WAS REFUSED, for the "Cannot Record" box (proposal 58
     * §2.6). The reason of each recorder that had something ARMED: a recorder
     * whose only complaint is that nothing was armed FOR IT is not the
     * reason, so a MIDI-only press that was refused says what the MIDI
     * recorder said ("'Arr' is not placed in the master"), never the audio
     * recorder's "no armed tracks". Both reasons, joined, when both had
     * something armed; "no armed tracks" when neither did.
     */
    QString recordRefusal() const;

    /// --- the per-press recording macro (plan 53 §5.4) -------------------
    ///
    /// Opened LAZILY, which is the whole point. A Qt macro that closes with no
    /// commands in it is still a command ON the stack, so an outer
    /// beginMacro/endMacro around a pass that placed nothing would leave an
    /// undo entry that undoes nothing -- and `isClean()` would report the
    /// project dirty after a take that recorded nothing. So the scope is armed
    /// here, the macro is opened by the first submitAction inside it, and
    /// endRecordCommit() closes it only if it was ever opened.
    ///
    /// RE-ENTRANT, and that is not decoration. Each recorder opens this scope
    /// around its own commit too, and stopRecording() opens an OUTER one
    /// around both: a press is one step, and nothing is ever submitted outside
    /// a scope, whoever calls a recorder's stop(). The depth counter is what
    /// makes the two nest without the inner one closing the macro early.
    /// (A punch-out used to call a recorder's stop() from its own tick, which
    /// is how a punched mixed press became two steps; since QBX-190 it ends
    /// only the capture and the commit goes through stopRecording(), see
    /// recorderPunchedOut().)
    void beginRecordCommit();
    void endRecordCommit();

    // --- count-in / pre-roll (proposal 21 L5) ------------------------------

    /**
     * THE READING TAKEN, stated once, here.
     *
     * COUNT-IN: the click plays for N bars BEFORE the record position while
     * the transport is STOPPED (the playhead sits at the locator), then the
     * transport starts and recording begins AT THE LOCATOR. The placed clip
     * therefore lands exactly where it would have with no count-in, and the
     * capture holds N bars of clicks before the first recorded frame. That is
     * Cubase / Logic / REAPER; the alternative reading -- roll the count-in
     * bars ON the timeline, so the take lands N bars later -- would make the
     * count-in silently move the user's recording.
     *
     * PRE-ROLL: the transport STARTS N bars before the locator and rolls
     * through them (so the arrangement is heard), and recording begins when
     * the playhead reaches the locator. The take is recorded into a run that
     * was already playing, so `SAudioRecorder` sees `wasPlaying_` and the
     * trim floor is the transport start, exactly as for a punch-in.
     *
     * The two compose: the count-in runs first, then the pre-roll rolls.
     */
    bool recordPreambleActive() const { return preamblePhase_ != 0; }
    /// Abandon a preamble in flight. Nothing was recorded, so there is nothing
    /// to commit and nothing to undo.
    void cancelRecordPreamble();
    /// "off" | "countIn N/M" | "preRoll at F" — for the UI and the testkit.
    QString recordPreambleState() const;

    // --- the latency readout (proposal 21 L5, design D5) -------------------

    /// The device's output latency in PROJECT frames, WITHOUT the "only while
    /// playing" gate `heardLatencyFrames()` applies. The readout has to show a
    /// number while the transport is stopped; a compensation must not.
    /// The ONE output-latency conversion (proposal 60 M9, shell inv. 22): the
    /// device term of `heardLatency()` below, and the readout's number.
    offset_t outputLatencyFramesProject() const;

    /**
     * THE HEARD CONVERSION (proposal 60 M11, D4, D6; shell inv. 6, 22, 25).
     * What the performer hears at host time t is the frame published at t
     * minus the device's output latency AND minus D, the live lane's backing
     * delay (shell inv. 97: the backing is read D late while a latent chain is
     * monitored; D is 0 under constrain, inv. 98, and with no live lane). The
     * two terms come from ONE function so no consumer adds D by itself and
     * none forgets it (proposal 60 T5): placement, the MIDI clock (MIDI out
     * and MIDI record), the meters and the drawn playhead all read it.
     * Ungated, like `outputLatencyFramesProject()`: the recorder reads it with
     * its anchor (inv. 22).
     */
    struct HeardLatency {
        offset_t output       = 0;   ///< the device's, project frames
        offset_t backingDelay = 0;   ///< D, project frames
        offset_t total() const { return output + backingDelay; }
    };
    HeardLatency heardLatency() const;
    /// `heardLatency().total()`: out + D, ungated.
    offset_t heardLatencyFramesProject() const { return heardLatency().total(); }
    /// D alone: the speaker's live backing delay as the last plan published it
    /// (`twSpeaker::liveBackingDelay()`), 0 with no speaker.
    offset_t liveBackingDelayFrames() const;
    /// The open input device's reported latency in PROJECT frames, or 0:
    /// the device's own frames at the bridge's inputRate(), scaled. The ONE
    /// input-latency conversion: the audio recorder's placement reads it too
    /// (QBX-417, shell inv. 22 and 36).
    offset_t inputLatencyFramesProject() const;
    /**
     * "in 4800 fr (100.0 ms) | out 1024 fr (21.3 ms) | round trip 5824 fr
     * (121.3 ms)" — the transport bar's readout and its tooltip, from the
     * devices that are actually OPEN. Terms whose device is closed read 0.
     */
    QString latencyReport() const;

    // SAppContext: start/stop transport playback (speaker + playing flag).
    void setPlaybackRunning( bool play ) override;

    // audio::PlaybackContext — the speaker's view of the app. rootComponent()
    // and locatorPosition() run on the UI thread; publishPosition() runs on the
    // AUDIO thread (atomic ops only, no Qt).
    //
    // `locatorHeldElsewhere()` is RETIRED (proposal 21 L3b, design D7). It
    // existed because the old recording path drove the playhead from the record
    // worker and had to stop the render callback from also publishing it. A
    // record start now goes through `setPlaybackRunning()` like any other
    // transport start, so THE OUTPUT PUBLICATION IS THE PLAYHEAD AUTHORITY IN
    // EVERY MODE — which is also what the placement conversion's anchor needs
    // (it reads the engine clock, which was being stamped all along while the
    // locator was "held").
    std::shared_ptr<twComponent> rootComponent() override;
    std::uint64_t locatorPosition() override { return getGlobalLocatorPos(); }
    void publishPosition(std::uint64_t absPos) override {
        setGlobalLocatorPosRealtime((offset_t) absPos);
    }

    // How many times the RT thread has published a position in this process.
    // The MIDI-out pump anchors its clock on a PUBLICATION rather than on a
    // position CHANGE: twSpeaker defers the device start until the readahead is
    // primed, so between "play" and the first callback the playhead sits still
    // at the locator, and a due time hung on that static value would put the
    // first bar on the wire before a single frame had been delivered. Written
    // by the audio thread with a relaxed store (single writer, no signal, no
    // Qt), read by the main thread.
    std::uint64_t locatorPublishSeq() const {
        return locatorPublishSeq_.load( std::memory_order_relaxed );
    }

    // Frames to subtract from the published locator so a consumer reads the
    // audio that is being HEARD rather than the audio just handed to the
    // device: `heardLatencyFramesProject()` (out + D) while the transport
    // runs, 0 while it is stopped. The meters (proposal 34) first needed it as
    // the device latency alone (`meterLatencyFrames()`, renamed); since
    // proposal 60 M11 it carries the backing delay D too, and the meters, the
    // drawn playhead and the MIDI clock (MIDI out and MIDI record) read it.
    offset_t heardLatencyFrames() const;
    // The HEARD POSITION of a published locator value: `pos -
    // heardLatencyFrames()`, never below the HOLD FLOOR (QBX-424: the position
    // the run started from, or the last locate or cycle wrap of the run, so
    // the cursor waits there until the sound arrives instead of stepping
    // back), and never below 0. THE function the metering pump, the playhead
    // poll and every view that draws the playhead call (shell inv. 6), so
    // meters and playhead agree by construction. While stopped it is `pos`
    // itself.
    offset_t heardPositionOf( offset_t pos ) const;
    // The playhead as it is DRAWN: `heardPositionOf( getGlobalLocatorPos() )`.
    // The arranger's cursor (and its arrangement-tab derivation), the
    // transport readout and the recording overlay read this, never the raw
    // locator, which leads what is heard by out + D while playing.
    offset_t drawnPlayheadPos() const { return heardPositionOf( getGlobalLocatorPos() ); }
    // THE POSITION AN EDIT "AT THE PLAYHEAD" ACTS AT (QBX-427, the author's
    // rule at-the-playhead-means-heard-position; shell inv. 6): the heard
    // position of the current locator, the same number drawnPlayheadPos()
    // draws, so while the transport runs an edit lands where the user HEARD
    // it, never out + D early at the raw locator. While stopped it is the
    // locator (and since QBX-424 the locator has settled on the heard
    // position at Stop). The ONE function every such edit calls: a control's
    // automation write tick (the mixer strip, the track head, both plugin
    // editors, `automation-write-tick` without `time`), "split at the
    // playhead" (via SMVActualView::localLocatorPos()), a Read lane's point
    // (set-track-volume / -pan / -mute), the end of a write pass at Stop
    // (setPlaying), and the virtual keyboard's step write (an add-note). It keeps the raw locator it converted beside what it
    // answered, for the seam below; it is never recomputed there.
    offset_t playheadEditPos() const override;
    // The QBX-427 seam (`assert-playhead-edit`): "editFrom=<raw locator the
    // last playheadEditPos() converted>|editPos=<what it answered>|
    // editLag=<editFrom - editPos>|playing=<0|1>|" followed by the automation
    // recorder's describeLastPass(). Fields are appended, never inserted.
    QString describePlayheadEdit() const;
    offset_t lastPlayheadEditFrom() const { return lastEditFrom_; }
    offset_t lastPlayheadEditPos() const { return lastEditPos_; }
    // The inv. 6 seam (`assert-heard-position`): "out=<o>|backingDelay=<D>|
    // heard=<o+D>|meterLag=<raw - pos of the last meter tick>|drawnLag=<raw -
    // pos of the last playhead emission>|playing=<0|1>|". The lags are the
    // values the two pumps EMITTED, kept beside the raw locator each was
    // computed from, never recomputed here. Fields are appended, never
    // inserted.
    QString describeHeardPosition() const;
    // QBX-424's half of the seam, appended by `assert-heard-position` after
    // the views' lags: "holdFloor=<f>|drawn=<last drawn>|playStartStep=<the
    // drawn position at the Play edge - the position Play started from>|
    // stopStep=<the locator after the last Stop - the drawn position at that
    // Stop>|settled=<0|1>|wrapHolds=<n>|". playStartStep is 0 with the hold
    // (it was -(out + D) under M11 alone) and stopStep 0 with the settle (it
    // was +(out + D)). Fields are appended, never inserted.
    QString describeHeardHold() const;
    // The raw locator the playhead poll last converted, beside what it
    // emitted (lastShownLocator_): for the seam above and the view's lag.
    offset_t lastDrawnFromLocator() const { return lastDrawnFrom_; }
    offset_t lastDrawnLocator() const { return lastShownLocator_; }
    // The device's buffer size, in PROJECT frames. twSpeaker publishes the
    // position AFTER the pull, so the frame just handed to the device is
    // `published - this`; the MIDI-out pump needs that correction and nothing
    // else does. 0 when unknown.
    offset_t outputBufferFramesProject() const;

    // The MIDI-out pump (proposal 37 P7b). Never null after construction; the
    // Options dialog asks it for the port lists rather than minting a
    // MidiOutput of its own (see SMidiOutPump::outputPorts).
    SMidiOutPump *midiOutPump() const { return midiOutPump_.get(); }
    // The live lane (proposal 21 L1b). Never null after construction; the
    // arm/disarm ordering, the pump and the input device all live in there.
    SLiveMonitor *liveMonitor() const { return liveMonitor_.get(); }
    // The piano roll's keyboard audition (QBX-434, shell inv. 101). Never
    // null after construction; destroyed before the live monitor.
    SKeyAudition *keyAudition() const { return keyAudition_; }
    // The app's MIDI INPUT ports (proposal 21 L2). Never null after
    // construction. Owned here rather than by SLiveMonitor because the MIDI
    // recorder (L4) is a second consumer of the same ports, and neither of
    // them may own the other's device.
    SMidiInputHub *midiInputHub() const { return midiInputHub_.get(); }
    // The Nextcloud accounts model (proposal 38 GATE 5b). Never null after
    // construction; Options -> Media and the media browser's source combo
    // both read it, and it is what installs smedia::CredentialProvider.
    SMediaAccountManager *mediaAccounts() const { return mediaAccounts_.get(); }
    // The computer keyboard as a real MIDI port (design D9). The piano-roll
    // dock reaches it through here: `app/eventui` may not include tw/devices,
    // and routing the two calls through the shell is the same arrangement the
    // arranger's zoom uses.
    void keyboardNoteOn( int key, int velocity, int channel = 0 );
    void keyboardNoteOff( int key, int channel = 0 );
    // SAppContext: a track was armed / disarmed, or its input or monitor mode
    // moved. One plan rebuild, here, on the main thread.
    void liveLanesChanged() override;
    // SAppContext (proposal 60 M8): the path latency was re-published; a
    // running transport's read-ahead follows at once.
    void pathLatencyPublished() override;
    // SAppContext (proposal 60 M8): a plugin's real latency change; the live
    // plan is republished.
    void pluginLatencyChanged() override;

    // Test output directory for artifacts (screenshots, renders, etc.)
    void setTestOutputDir(const QString &path);
    QString testOutputDir() const override;
    bool ensureOutputDirExists() const override;

    // Set by main.cpp before the window exists, from --test-case. The ONLY
    // consumer today is notifyAudioOutputUnavailable() below: a headless run
    // must never pop the "audio device unavailable" dialog (there is nobody
    // to click it, so it would burn the whole CTest timeout — the qoffscreen
    // failure mode again). Guarding at the SOURCE, rather than at every place
    // that might one day connect to audioOutputDeviceFailed(), is what keeps
    // that true regardless of how many listeners the signal grows.
    void setTestCaseMode( bool v ) { testCaseMode_ = v; }
    bool isTestCaseMode() const { return testCaseMode_; }

    // A CONFIGURED, expected-to-work output device failed to open (either the
    // interactive startup probe or a failed Play). Logs always; emits
    // audioOutputDeviceFailed() at most ONCE per session — and never at all
    // under --test-case — so a user who keeps hitting the same unavailable
    // device is not nagged on every attempt. The notice resets when the user
    // picks a different device in Options (see SOptionsDialog::applyAudioPage,
    // clearAudioOutputFailureNotice below), giving the new choice its own
    // first chance.
    void notifyAudioOutputUnavailable();

    /**
     * ARMED LANES THAT DID NOT TAKE THE PASS (plan 53 B6, QBX-164).
     *
     * Logs always and emits `recordingLanesSkipped()`. Called ONCE per pass by
     * `SAudioRecorder::commitPlacement_()`, never once per lane: a band punch
     * across eight lanes that all refuse must not produce eight notices.
     *
     * UNLIKE notifyAudioOutputUnavailable THIS IS NOT INTERACTIVE-ONLY, and
     * the difference is the surface rather than the severity. That one opens a
     * MODAL, which a headless `--test-case` run could never dismiss, so it
     * checks isTestCaseMode() before emitting. This one is a status-bar line:
     * nothing blocks, nothing has to be dismissed, and suppressing it under
     * test would mean the signal is never exercised by anything at all.
     *
     * `firstWhy` is the first lane's reason, which is the one worth showing:
     * within one pass the lanes almost always skip for the same cause, and the
     * full list is on the recorder (`skippedLanes()`) for whatever presents it
     * properly -- the Unused recordings dock, which is P6's.
     */
    void notifyRecordingLanesSkipped( int laneCount, const QString &firstWhy );

    /**
     * A TAKE LANDED, AND HERE IS WHAT THE ARRANGER DID ABOUT IT (plan 53 Q11,
     * P6).
     *
     * A recorded take goes onto a take COLUMN, and a collapsed track draws a
     * column as one clip: the pass is there and it plays, but nothing on
     * screen says a second take arrived. So a landing either opens the take
     * lanes or says that it did not -- `expanded` is which.
     *
     * Logged always and emitted always, the `recordingLanesSkipped` rule and
     * for its reason: this is a status-bar line, nothing blocks and nothing
     * has to be dismissed, so suppressing it under `--test-case` would mean
     * the signal is exercised by nothing at all. `takes_auto_expand.qxa`
     * gates the hint through the log line.
     *
     * ONCE PER PASS, never once per lane.
     */
    void notifyTakesLanded( int takeCount, int trackCount, bool expanded );

    /**
     * A TAKE WENT INTO AN ARRANGEMENT WHOSE TRACK IS STILL ARMED (proposal 58
     * answer 11). QBX-283 keeps every placement of an arrangement on its last
     * good capture while a track it hears is armed, so the master hears the
     * new take only after the disarm -- the author's decision, kept, and SAID:
     * logged (the gate reads the line) and emitted for the status bar, once
     * per press, naming every such arrangement.
     */
    void notifyRecordedIntoArrangements( const QStringList &roots );
    // Give the next audio-output failure its own chance to notify (called
    // when the user changes the output device selection in Options).
    void clearAudioOutputFailureNotice() { audioDeviceFailureNotified_ = false; }

    /**
     * USE THIS OUTPUT DEVICE, NOW (QBX-387, shell inv. 96). What Options ->
     * Audio's Apply/OK does with a changed output device, and what the
     * `set-output-device` verb does: a genuinely different choice resets the
     * "device unavailable" notice, the speaker stores the id, and the live
     * monitor re-opens a live lane that holds the old device (or lets it land
     * at the transport stop). Persisting the choice (`audio/deviceId`) is the
     * caller's: the dialog writes it, the verb does not - a --test-case run
     * never reads it back and shares the INI with the developer.
     */
    void applyOutputDevice( const QString &id );

    // --- plugin discovery (proposal 08 M2) ---------------------------------
    // Push the persisted search paths into the engine registry. Called at
    // startup and whenever the options dialog changes the list.
    void pushPluginSearchPaths();
    // Start a background scan (the registry owns the worker thread). force
    // re-probes modules whose previous probe failed or timed out.
    void rescanPlugins( bool force );
    bool isPluginScanActive() const;
    // "N plugins, M modules scanned (K cached, S skipped)" for the options page.
    QString pluginScanStatusText() const;

    // --- late plugins (QBX-302, convention late-plugin-reattach) -----------
    // A scan that finishes AFTER a project loaded may find plugins that the
    // project's inserts name: those were loaded as Missing placeholders. When
    // pluginScanFinished fires, every such insert of the current project whose
    // (format, uid) the registry now resolves is re-attached in place, with
    // the state chunk it was loaded with (SPluginSlot::reattachIfAvailable).
    //
    //   * the STARTUP scan (initPluginRegistry's) re-attaches SILENTLY;
    //   * any LATER scan (rescanPlugins, i.e. the options dialog) re-attaches
    //     and announces it: latePluginsReattached(notice) carries the status
    //     line, which SMainWindow shows.
    //
    // NOT AN ACTION and not a modification: nothing the user did changed, the
    // descriptor and the chunk are untouched and a re-save is byte-identical.
    // It is the strip's Reload button run for every insert at once, and that
    // button is deliberately not an action for the same reason.
    //
    // Returns the number of inserts this call re-attached.
    int reattachLatePlugins( bool announce );
    // The status line for `n` re-attached inserts (n > 0).
    static QString latePluginNotice( int n );

    // TEST SEAM for simulate-plugin-scan: "a scan with this origin ran and
    // found these plugins". It joins any real scan still in flight (whose
    // publish would otherwise replace the list afterwards), marks the scan
    // started through the SAME bookkeeping a real start uses
    // (noteScanStarted_), publishes the descriptors as a scan's publish would
    // (twPluginRegistry::publishScannedForTest, each `path` resolved like a
    // project's module path) and then runs the REAL finish poll,
    // pumpPluginScan(), which emits pluginScanFinished. Testkit has no edge to
    // tw/plugins, hence the app-typed struct.
    struct ScannedPluginForTest {
        QString format, uid, name, vendor, path;
        int     nIn = 2, nOut = 2;
        bool    isInstrument = false;
    };
    void simulatePluginScanForTest( bool startup,
                                    const QList<ScannedPluginForTest> &found );

    // Proposal 37 P6: the Touch/Latch/Write recorder. One per app, because a
    // pass is a transport-wide thing and only one control can be held at a
    // time; it lives here rather than in a view because BOTH the arranger's
    // fader (app/timeline) and the plugin parameter editor (app/pluginui) feed
    // it, and the shell is the only module both may reach.
    SAutomationRecorder &automationRecorder() const { return *automationRecorder_; }

    // App-wide status/mode line shown in the main window's status bar. Views
    // push the active (or hover-telegraphed) gesture here; the main window
    // reflects it. Empty string means "no special mode" (idle).
    const QString &getStatusMode() const { return statusMode_; }

signals:
    void globalLocatorMoved( offset_t newPos, offset_t oldPos );
    // Emitted ONLY from pumpLocator() — i.e. when the playhead advances under
    // playback or recording, never on a manual seek (setGlobalLocatorPos). The
    // view-follows-playhead feature listens to this so manual positioning never
    // scrolls the view.
    void locatorAdvanced( offset_t newPos, offset_t oldPos );
    // The transport started or stopped (QBX-433 / QBX-432): emitted at the
    // END of setPlaying(), on a real edge only, once isPlaying() and the
    // settled locator are final. A Stop under the QBX-424 settle moves
    // nothing the playhead poll would emit, so a reader whose picture
    // depends on whether the transport RUNS (the event editor's playhead
    // line and its playback-lit keys) needs this edge of its own rather than
    // globalLocatorMoved.
    void transportRunningChanged( bool playing );
    void statusModeChanged( const QString &mode );
    /**
     * THE LIVE SET MAY HAVE MOVED, raised at the end of liveLanesChanged().
     *
     * That function is the one chokepoint every arm, input and monitor verb
     * already calls (SAppContext::liveLanesChanged, see sliveinputactions.h),
     * plus the metronome property and the options dialog -- so this is the
     * only signal a reader can use to hear an ARM, and it is deliberately a
     * SUPERSET of "the arm set changed": hence "may". A consumer recomputes
     * and must assume nothing moved.
     *
     * A SOLO FLIP raises it too (QBX-307: SProject::soloSetChanged and
     * soloTopologyChanged are wired to liveLanesChanged() in
     * setCurrentProject), because which unarmed lanes the live plan reads as
     * frozen inputs depends on solo. That widens "may" further: a solo flip
     * usually moves no arm and often no plan membership at all -- the arm
     * set never changes on it -- and refreshPlan_()'s `sameSet` path turns
     * such a call into a cheap republish.
     *
     * A MUTE FLIP raises it as well, for the same reason (QBX-311:
     * SProject::muteSetChanged), and never moves the arm set either.
     *
     * It invalidates nothing and re-wires nothing -- SLiveMonitor::refresh()
     * has already done that work by the time this is emitted. The only
     * consumers are readers, the status bar's record-arm badge first.
     */
    void liveLanesMayHaveChanged();
    // Emitted from the MAIN thread once a background plugin scan has finished
    // (see pumpPluginScan). The scan thread must never emit this itself: a Qt
    // signal from a worker thread makes Qt adopt it, and the adopted thread's
    // TLS cleanup deadlocks the teardown join.
    void pluginScanFinished();
    // A LATER scan (not the startup one) re-attached inserts whose plugin it
    // found (QBX-302); `notice` is the status line to show.
    void latePluginsReattached( const QString &notice );
    /**
     * A MIDI INPUT PORT CAME OR WENT (QBX-386, shell inv. 95): the backend's
     * port list moved, or SMidiInputHub closed a port whose device left or
     * (re-)opened one whose device is back. Raised from pollMidiInputs(), on
     * the main thread, AFTER liveLanesChanged() has re-attached the armed
     * tracks. The Options MIDI page rebuilds its lists from it.
     */
    void midiInputPortsChanged();

    // Proposal 34 — one tick for EVERY meter in the app, ~30 Hz.
    //   pos    is already LATENCY-COMPENSATED (see heardPositionOf): it is the
    //          position being HEARD, not the one just handed to the device. Every
    //          meter shares it, so all of them stay mutually consistent.
    //   nowMs  monotonic timestamp for the ballistics, which integrate over the
    //          ACTUAL dt rather than counting ticks.
    //   live   false when the transport is not running. Meters must then decay
    //          (twMeterBallistics::idle) instead of re-measuring a static
    //          position, which would show a steady level forever.
    // A signal rather than a registry: the track heads are deleteLater()'d on
    // every refreshTrackTree(), so their connections drop themselves.
    void meterTick( offset_t pos, qint64 nowMs, bool live );
    // Meters should return to the floor and clear their clip latch. Emitted when
    // the transport starts.
    void meterReset();

    // A CONFIGURED, expected-to-work output device could not be opened — see
    // notifyAudioOutputUnavailable(). Interactive-only by construction: the
    // emitter checks isTestCaseMode() before emitting, so nothing under
    // --test-case ever reaches a listener. SMainWindow is the one listener,
    // showing a dialog that offers Options → Audio.
    void audioOutputDeviceFailed();

    // ARMED LANES DID NOT TAKE THE PASS -- see notifyRecordingLanesSkipped().
    // `count` lanes were skipped and `firstWhy` is the first one's reason.
    // NOT interactive-only: the listener shows a status-bar line, which
    // blocks nothing, so this is emitted under --test-case as well.
    void recordingLanesSkipped( int count, const QString &firstWhy );
    void takesLanded( int takeCount, int trackCount, bool expanded );
    void recordedIntoArrangements( const QString &message );

public slots:
    // Set the status/mode line. Emits statusModeChanged only when it changes.
    void setStatusMode( const QString &mode );
    void setSelectedSLink( SLink * );        
    void addSelectedSLink( SLink * );
    void clearSelection();
    void unselectSLink( SLink * );
    void setGlobalLocatorPos( offset_t );
    void setPlaying( bool );

private slots:
    void unselectSLink();
    // Main-thread poll: pick up the position the audio thread stored and emit
    // globalLocatorMoved so the playhead repaints. Driven by locatorTimer_ while
    // playing.
    void pumpLocator();
    // Main-thread poll of the engine's plugin scanner: when it goes idle, stop
    // the timer and emit pluginScanFinished from HERE, the main thread.
    void pumpPluginScan();
    // Proposal 34: emit meterTick. Deliberately NOT folded into pumpLocator —
    // that one only does work when the position CHANGED and self-stops the
    // instant playback stops, whereas meters need a tick at a static position
    // (to decay) plus a tail after stop, or the bars freeze mid-level.
    void pumpMeters();
    /// The count-in / pre-roll poll (proposal 21 L5).
    void pumpRecordPreamble();
    // A render suspends every live lane for its duration and comes back as a
    // FRESH arm (proposal 21 design D4). The render session signals completion
    // from ITS OWN thread, so this is reached by a queued invocation and runs
    // where every other model edit runs.
    void resumeLiveAfterRender();
    // The MIDI input device layer's tick (QBX-386): SMidiInputHub::poll()
    // every SMidiInputHub::kPollMs, on every backend.
    void pollMidiInputs();

private:
    // Remove a DYING link from every root, by pointer value, touching nothing
    // on the object itself (docs/PHASE3_SAFETY_ADDENDUM.md states that rule
    // for SObject::dependentLinks_). QBX-230: the active root cannot be
    // trusted in a destroyed() handler -- destroying an arrangement root fires
    // SViewTabs::onRootDestroyed, which removes the tab and re-points the
    // active root BEFORE the root's own children announce their destruction.
    void purgeDestroyedLink( SLink *lk );

    // Recompute the ACTIVE root's `current` from its own list, the way
    // unselectSLink has always done it: the single selected link, or null.
    void syncCurrentForActiveRoot();
    // The live monitor drives metering and reads the master width; both are
    // app state it has no business duplicating.
    friend class SLiveMonitor;
    void initPluginRegistry();
    // THE METRONOME SWITCH IS A PLAN-REBUILD TRIGGER (proposal 21 L5). A real
    // pointer-to-member-function slot, not a lambda: Qt::UniqueConnection is
    // silently a NO-OP for a functor/lambda connection (it logs "unique
    // connections require a pointer to member function of a QObject
    // subclass" and makes NO connection at all, not even the first one), so
    // the lambda this used to be left the metronome property watched by
    // NOTHING - toggling it off mid-playback changed the project property
    // but never reached SLiveMonitor::refresh(), and the click kept sounding
    // until the next unrelated live-plan rebuild (e.g. a transport stop).
    // See setCurrentProject() for the connect() call.
    void onProjectPropertyChangedForLive( const QString &key, const QVariant &value );
    // A LOAD INTO THE CURRENT PROJECT rebuilds the live set (QBX-382, shell
    // CONTRACT 11b). `load-project` loads into the running SProject and runs
    // no project switch, so projectChanged() never sees what the file armed;
    // without this an instrument track saved armed was not live after it,
    // and the live state of the REPLACED document dangled. QUEUED: File ->
    // Open emits loaded() BEFORE its second setCurrentProject() has pushed
    // the loaded project's rate. Pointer-to-member, for UniqueConnection
    // (see above).
    void onProjectLoadedForLive();
    // An unregistered arrangement takes its selection entry with it.
    // `selections_` is keyed by arrangement NAME, so an entry left behind is
    // inherited by the next root registered under that name. QBX-230.
    void onArrangementUnregistered( const QString &name );
    // Proposal 38 gate 3: the media cache's root/cap and smediadrop's
    // placement hook. See the definition for why the hook exists at all.
    void initMediaLayer();

    // Start (or re-arm) the metering pump. No-op during an offline render.
    void startMetering();

    // How many idle ticks to keep pumping after the transport stops, so every
    // meter can decay all the way to the floor before the timer stops. Worst
    // case is the held peak tick from the top of the scale:
    // holdSec + (ceilDb-floorDb)/holdDecayDbPerSec = 1.5 + 66/12 = 7.0 s.
    static constexpr int METER_TAIL_TICKS = 240;   // ~8 s at 33 ms

    static SApplication *singleton_;
    // Per-root selection (see setActiveSelectionRoot). selectionList_ /
    // currentSelectedSLink_ below are the ACTIVE root's entry, kept as
    // pointers into the map so every existing reader is unchanged.
    struct SSelectionEntry {
        SSelectionList list;
        SLink         *current = nullptr;
    };
    QHash<QString, SSelectionEntry> selections_;
    QString activeSelectionRoot_;
    SSelectionList *selectionList_;
    tw303aEnvironment *t3Env_;
    std::shared_ptr<twSpeaker> t3Speaker_;
    std::shared_ptr<twWhiteNoise> t3WhiteNoise_;
    SActionHistory *actionHistory_;
    std::unique_ptr<audio::RenderSession> renderSession_;
    std::unique_ptr<SAudioRecorder> audioRecorder_;
    std::unique_ptr<SMidiRecorder>  midiRecorder_;   // proposal 21 L4
    // Every NassauDigital instance's tap of its track's MIDI input: the last
    // key played (proposal 56 Q6). After the input hub, destroyed before it.
    std::unique_ptr<SSamplerKeyTaps> samplerKeyTaps_;
    // True while a MIDI-only take is running, i.e. one that the AUDIO recorder
    // did not start the transport for. It decides who stops the transport at
    // the end, and it is a flag rather than a re-derivation because the armed
    // set is cleared by the commit before the stop finishes.
    bool midiOwnsTransport_ = false;
    // Which recorders started for the current (or last) take, and when the
    // MIDI half began: recordedSeconds() / recordingError() (QBX-290).
    bool audioInTake_ = false;
    bool midiInTake_  = false;
    QElapsedTimer midiTakeClock_;
    // The per-press recording macro (QBX-165); see beginRecordCommit().
    int  recordCommitDepth_ = 0;
    bool recordMacroOpen_   = false;

    SLink *currentSelectedSLink_;

    // Written by the audio thread (atomic store, no signal) and by the UI thread
    // (setGlobalLocatorPos, which also emits). Read by both.
    std::atomic<offset_t> globalLocatorPos_;
    // Incremented by the AUDIO thread on every publishPosition (see
    // locatorPublishSeq). Atomic store only - no signal, no QObject.
    std::atomic<std::uint64_t> locatorPublishSeq_{ 0 };
    offset_t lastShownLocator_ = 0;   // last position the UI emitted (main thread only)
    // Proposal 60 M11, the inv. 6 seam: the raw locator lastShownLocator_ was
    // converted from, and the last meter tick's raw locator and position.
    offset_t lastDrawnFrom_  = 0;
    // QBX-424: the hold floor heardPositionOf() never goes below while playing
    // (the run's start, its last locate, its last cycle wrap), the raw locator
    // of the last poll (to tell a wrap), and the Play/Stop edges the seam
    // reports.
    offset_t holdFloor_       = 0;
    offset_t lastPolledRaw_   = 0;
    offset_t playStartFloor_  = 0;
    offset_t playStartDrawn_  = 0;
    offset_t drawnAtStop_     = 0;
    offset_t locatorAfterStop_ = 0;
    bool     settledAtStop_   = false;
    int      wrapHolds_       = 0;
    // The cycle region the engine loops over (Cycle && RangeValid), read from
    // the project properties as setPlaybackRunning() pushes them.
    bool cycleRegion_( offset_t &start, offset_t &end ) const;
    // QBX-427: the raw locator the last playheadEditPos() converted, and what
    // it answered (main thread only; mutable because the conversion is const).
    mutable offset_t lastEditFrom_ = 0;
    mutable offset_t lastEditPos_  = 0;
    offset_t lastMeterFrom_  = 0;
    offset_t lastMeterPos_   = 0;
    offset_t recordingStartFrame_ = 0; // locator at record start (for the live region)
    // See lastNavigatedLocatorPos()/noteUserNavigatedLocator() above (item o).
    // Main-thread only — every call site that updates it already runs there.
    offset_t lastNavigatedLocatorPos_ = 0;

    QTimer *locatorTimer_ = nullptr;  // drives the playhead repaint while playing
    QTimer *pluginScanTimer_ = nullptr;  // polls the background plugin scan
    // QBX-302: whether the scan in flight (or last started) is the one
    // initPluginRegistry started. Set ONLY when a scan really started --
    // rescanAsync() refuses a second scan while one runs, and a refused
    // re-scan must not relabel the startup scan it could not replace.
    bool pluginScanIsStartup_ = false;
    void startPluginScan_( bool force, bool startup );
    void noteScanStarted_( bool startup ) { pluginScanIsStartup_ = startup; }
    void onPluginScanFinished_();
    QTimer *meterTimer_ = nullptr;    // drives meterTick (proposal 34)
    QTimer *midiPortTimer_ = nullptr; // drives pollMidiInputs (QBX-386)
    // The count-in / pre-roll sequencer (proposal 21 L5). A 5 ms poll rather
    // than a single-shot QTimer of the count-in's DURATION: the count-in ends
    // when the RT has actually been handed N bars of click, which is a frame
    // count on the live ring and not a wall-clock interval (twlivering.h).
    bool startRecordingNow_();
    void beginPreRoll_( offset_t preRoll );
    void finishRecordPreamble_();
    QElapsedTimer preambleClock_;
    QTimer  *preambleTimer_ = nullptr;
    int      preamblePhase_ = 0;      // 0 off, 1 count-in, 2 pre-roll
    offset_t preambleTarget_ = 0;     // the LOCATOR the take must begin at
    qint64   preambleDeadlineMs_ = 0; // a device that never runs must not hang
    QElapsedTimer meterClock_;        // monotonic ms handed to the ballistics
    int meterTailTicks_ = 0;          // remaining decay ticks after a stop
    twLevelProbe masterProbe_;        // reads the mixer root's frozen pages
    std::unique_ptr<SMidiOutPump> midiOutPump_;   // proposal 37 P7b
    std::unique_ptr<SLiveMonitor> liveMonitor_;   // proposal 21 L1b
    SKeyAudition *keyAudition_ = nullptr;         // QBX-434 (a QObject child)
    std::unique_ptr<SMidiInputHub> midiInputHub_; // proposal 21 L2
    std::unique_ptr<SMediaAccountManager> mediaAccounts_; // proposal 38 GATE 5b
    std::unique_ptr<SAutomationRecorder> automationRecorder_;  // proposal 37 P6
    bool isPlaying_;
    SProject *currentProject_;
    QString statusMode_;
    QString testOutputDir_;        // directory for test artifacts (screenshots, renders)
    bool testCaseMode_ = false;    // set from --test-case before the window exists
    // See notifyAudioOutputUnavailable(): at most one dialog per session per
    // device choice.
    bool audioDeviceFailureNotified_ = false;
};

#endif
