#ifndef _SKEYAUDITION_H_
#define _SKEYAUDITION_H_

#include <cstdint>
#include <utility>
#include <vector>

#include <QObject>
#include <QPointer>
#include <QString>

class QTimer;
class SApplication;
class SProject;
class STrack;

/**
 * SKeyAudition - THE PIANO ROLL'S KEYBOARD AUDITION (QBX-434; eventui inv. 24,
 * shell inv. 101). A press on the piano roll's key column sounds the key on the
 * instrument of the track that owns the EDITED clip, a release ends it.
 *
 * The author's rules (thinktank conventions on main/eventui):
 *   - the TARGET is the edited clip's track (never the selection or the arm
 *     target), and what its notes play on under PLAYBACK ROUTING: the slot-0
 *     instrument `sliveplan::midiConsumerFor` names (the track's own, or the
 *     folder it bubbles its events up to), and every MIDI out on the same
 *     route (`sliveplan::midiOutRouteFor`), remapped to its `midiOutChannel`;
 *   - VELOCITY 96, on the editor's DRAW CHANNEL (0 today);
 *   - an instrument that is not live is HELD in the live lane for the gesture
 *     plus its release tail (SLiveMonitor::setAuditionHold): no arm, no record
 *     state, no undo step, no microphone. A hold NEVER changes the backing
 *     delay D: the held member plays late by its own chain, as under
 *     constrain (twLiveTrackPlan::unaligned);
 *   - an instrument that is ALREADY live (armed and monitored, or a MIDI input
 *     live under Auto, shell inv. 100) takes the note straight into its live
 *     input, with no hold to start or end;
 *   - the note NEVER reaches a take: it is pushed into a private sink of the
 *     live event source (SLiveMonitor::auditionSend), never into a MIDI input
 *     port's fan-out, which is what the MIDI recorder reads;
 *   - with nothing to sound it (no instrument, no MIDI out on the route) the
 *     press still lights the key, and a HINT says why nothing sounds.
 *
 * POINTERS. A press belongs to an (owner, pointer) pair: the owner is the view,
 * the pointer -1 for the mouse or a touch point's id, so a touch chord is one
 * note per finger and a mouse glissando one key at a time. A pointer pressing
 * a new key releases its old one first.
 *
 * THE HOLD ends `tailMs` after the LAST key on that track is released:
 * max(kMinTailMs, the instrument's own tailFrames()), at most kMaxTailMs. A new
 * press inside the tail keeps the hold. Every exit releases (releaseAll), and
 * a track that leaves the project or a document boundary drops everything.
 */
class SKeyAudition : public QObject
{
    Q_OBJECT
public:
    /// The author's fixed audition velocity (piano-roll-audition-velocity-96).
    static constexpr int kVelocity  = 96;
    /// The release grace after the last key up, when the instrument reports a
    /// shorter tail (the test sine and most instruments report 0).
    static constexpr int kMinTailMs = 500;
    /// ...and the longest tail a hold waits for.
    static constexpr int kMaxTailMs = 4000;
    /// The mouse's pointer id; touch points use their own (>= 0).
    static constexpr int kMousePointer = -1;

    explicit SKeyAudition( SApplication *app );
    ~SKeyAudition() override;

    /**
     * Press `key` for (`owner`, `pointer`) on `edited`, on `channel`. Returns
     * "" when something sounds the key, else the reason nothing does (also
     * emitted as hint()). The press is recorded either way, so the key lights.
     */
    QString press( const void *owner, int pointer, STrack *edited, int key,
                   int channel );
    /// Release what (`owner`, `pointer`) holds. False when it held nothing.
    bool release( const void *owner, int pointer );
    /// EVERY EXIT: release all of `owner`'s pointers (null = every owner).
    /// Returns how many keys went up. `why` goes to the log.
    int releaseAll( const void *owner, const char *why );
    /// The key (`owner`, `pointer`) holds, -1 for none.
    int keyOf( const void *owner, int pointer ) const;

    /// The project now current (SApplication::setCurrentProject). A different
    /// one is a document boundary: everything is forgotten first.
    void projectChanged( SProject *project );

    /**
     * The seam (`assert-audition`), APPENDED fields only:
     *
     *   held=<0|1>|keys=<k;k…>|track=<edited>|consumer=<name|->|channel=<c>|
     *   velocity=96|hold=<names|->|live=<0|1>|out=<port:ch,…|->|hint=<text>|
     *   tailMs=<ms>|sent=<n>|
     *
     * `held` is any key down; `track`, `consumer`, `channel`, `out` describe the
     * LAST press; `hold` the tracks the live lane holds for an audition right
     * now (SLiveMonitor's own set); `live` whether the last press's consumer is
     * live in the live lane; `sent` the note messages sent to a live source.
     */
    QString describe() const;

signals:
    /// Nothing sounds for this press, and why (the status bar shows it).
    void hint( const QString &text );
    /// A key of `owner`'s went up through an exit the owner did not ask for
    /// (a track that left, a document boundary): its lit mark goes too.
    void keyReleased( const void *owner, int key );

private:
    struct Out {
        QString port;
        int     channel = 0;    // the status channel actually sent
    };
    struct Down {
        const void      *owner   = nullptr;
        int              pointer = 0;
        int              key     = -1;
        int              channel = 0;      // the draw channel
        QPointer<STrack> edited;
        STrack          *editedId = nullptr;   // identity only
        QPointer<STrack> consumer;             // the instrument it went to
        std::vector<Out> outs;
    };
    struct Hold {
        STrack          *editedId = nullptr;   // identity only
        QPointer<STrack> edited;
        QTimer          *tail = nullptr;
        int              tailMs = kMinTailMs;
    };

    void   releaseDown_( const Down &d );
    void   sendOut_( const QString &port, int status, int d1, int d2 );
    Hold  *holdFor_( const STrack *editedId );
    void   startHold_( STrack *edited, STrack *consumer );
    void   maybeEndHold_( const STrack *editedId );
    void   endHold_( const STrack *editedId );
    int    tailMsFor_( STrack *consumer ) const;
    /// A track that left the project (or died) drops its keys and its hold.
    void   validate_();
    void   forget_( const char *why );

    SApplication       *app_ = nullptr;
    QPointer<SProject>  project_;
    std::vector<Down>   down_;
    std::vector<Hold>   holds_;

    // The last press, for describe().
    QString             lastTrack_;
    QString             lastConsumer_;
    int                 lastChannel_ = 0;
    QString             lastOut_;
    QString             lastHint_;
    QPointer<STrack>    lastConsumerPtr_;
    int                 lastTailMs_ = kMinTailMs;
    std::uint64_t       sent_ = 0;
};

#endif // _SKEYAUDITION_H_
