#ifndef _SMIDIINTESTACTIONS_H_
#define _SMIDIINTESTACTIONS_H_

#include <QString>

#include "app/actions/saction.h"

namespace audio {
class CaptureMidiInput;
}

/**
 * Headless MIDI INPUT (proposal 21 L0, design D9).
 *
 * The counterpart of the MIDI-out verbs, and deliberately much thinner: there
 * is no new device layer here, because the one that was needed already exists.
 * `CaptureMidiInput` (proposal 37 P7a) is a real `MidiInput` whose `inject()`
 * delivers bytes to the port's callback exactly as a driver would, on the
 * caller's thread, with the caller's host-time stamp — and
 * `SMARAGD_MIDI_BACKEND=capture` already selects it, already by default under
 * `--test-case`. These two verbs are the script's hand on that port.
 *
 * WHERE THE EVENTS GO. Nothing in the app consumes a `MidiInput` yet (proposal
 * 37 recorded that as known debt; proposal 21 L1a/L3a are what attach the live
 * lane and the MIDI recorder to it). So today an injected event reaches the
 * port and stops there — the verbs are gated on their own behaviour (order,
 * stamps, pacing), not on anything sounding. They exist NOW because the L1
 * phases need a way to feed input that does not involve a human with a
 * keyboard, and because a verb added later would have no way to prove it did
 * not change the timing of the cases written against it.
 *
 * THE PORT THE VERBS USE is `CaptureMidiInput::active()` — the live instance,
 * whichever component constructed it. When nothing has (which is the case
 * today), the first verb call mints a process-lifetime one and opens it, so a
 * script never depends on a consumer existing yet; once the app opens its own,
 * that one is `active()` and the verbs use it instead.
 */

namespace smidiin {
/**
 * The host time (MidiOutScheduler::hostNowNs domain) of the LAST message any
 * MIDI-in verb injected, or 0.
 *
 * It exists so `assert-audio-onset afterMidiIn="1"` can say how long after a
 * note-on the audio actually started, IN FRAMES, through the AUDIO capture
 * backend's own block log - the same independent mapping `assert-midi-out`
 * uses, and for the same reason: the thing being measured (the live lane) must
 * not also be the thing doing the measuring.
 */
qint64 lastInjectedHostNs();
void   setLastInjectedHostNs( qint64 ns );
/**
 * The capture port every MIDI-in verb injects into (null + `why` when the
 * MIDI backend is not `capture`). Shared with sampler-hold-keys (QBX-279), so
 * its notes take the same device input path as midi-in-event's.
 */
audio::CaptureMidiInput *injectionPort( QString &why );
/**
 * Set the CAPTURE backend's simulated device state for `port` (QBX-386):
 * `fail` | `gone` | `back`. False + `why` when the MIDI backend is not
 * `capture` or the state is not one of the three. Shared by
 * midi-in-port-state and assert-midi-options' whileOpenState.
 */
bool setCapturePortState( const QString &port, const QString &state, QString &why );
}  // namespace smidiin

// midi-in-event — inject ONE message.
//
//   kind      noteon | noteoff | cc | pitchbend | programchange |
//             channelpressure | polypressure          (default noteon)
//   key       note number / poly-pressure key / CC number when `cc` is absent
//   velocity  the message's last data byte: velocity, CC value, program …
//   channel   0-BASED, matching add-note channel= and the MIDI-out verbs
//   cc        controller number for kind=cc (overrides key)
//   bytes     "90 3C 64" — raw hex, INSTEAD of the fields above. Whatever the
//             script needs to send that the field form cannot spell.
//   atFrame   optional. The project frame to inject AT; valid ONLY while the
//             transport is PLAYING, because a frame is a position on a moving
//             playhead and there is no such thing while it is stopped (design
//             D2). Rejected — not ignored — when stopped.
//   timeoutMs how long atFrame may wait for the playhead (default 10000).
//
// atFrame is resolved by WAITING for the playhead to reach it and injecting
// then. The design's "map through the engine's delivered-frame clock" needs
// that clock, and it is L1a's deliverable (the engine-owned {seq,
// deliveredFrame, hostNs} atomic stamped in twSpeaker's callback); until it
// exists the app's published locator is the only frame clock there is, and it
// is the same one wait-playhead and the meters read. Accuracy today is
// therefore the locator's publication granularity, not a sample — a case that
// needs better than that should assert on the CAPTURED result, not on the
// injection.
class SMidiInEventAction : public SAction
{
public:
    SMidiInEventAction() = default;

    QString name() const override { return QStringLiteral( "midi-in-event" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString kind_ = QStringLiteral( "noteon" );
    int     key_      = 60;
    int     velocity_ = 100;
    int     channel_  = 0;
    int     cc_       = -1;
    QString bytes_;
    bool    hasAtFrame_ = false;
    qint64  atFrame_    = 0;
    int     timeoutMs_  = 10000;
};

// midi-in-replay — inject a whole performance, REAL-TIME PACED.
//
//   filePath   a .mid (read with twSmf) or a text log. The extension decides:
//              ".mid" / ".midi" is a Standard MIDI File, anything else is the
//              text form
//                  # comment
//                  0.0    90 3C 64      <- offset in MILLISECONDS, then bytes
//                  250.0  80 3C 00
//              which is what a captured log turns into, and what a case that
//              wants one awkward message writes by hand.
//   track      SMF track index (default -1 = every track merged)
//   channel    0-based override for every message (default -1 = as authored)
//   startFrame optional. Hold until the playhead reaches this project frame,
//              then start the performance. Requires the transport to be
//              PLAYING, for the same reason midi-in-event's atFrame does.
//   timeoutMs  how long startFrame may wait (default 10000).
//
// Pacing is on MidiOutScheduler::hostNowNs() — the ONE steady clock the audio
// capture backend stamps its blocks with — so a case can map what it hears
// back onto what it sent through CaptureBackend::frameAtHostTime, the same
// independent-measurement arrangement the MIDI-out cases use. The event loop
// is pumped while waiting, because everything a case is testing (the locator,
// the meters, the pumps) only runs when events are processed.
//
// A .mid's own timing is used: its PPQ and its tempo metas (500000 µs/quarter
// until one says otherwise), NOT the project tempo. A performance file
// describes a performance; re-timing it against the project would make the
// same file mean different things in two cases.
class SMidiInReplayAction : public SAction
{
public:
    SMidiInReplayAction() = default;

    QString name() const override { return QStringLiteral( "midi-in-replay" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString filePath_;
    int     track_   = -1;
    int     channel_ = -1;
    bool    hasStartFrame_ = false;
    qint64  startFrame_    = 0;
    int     timeoutMs_     = 10000;
};

// midi-in-port-state - the capture MIDI INPUT's simulated DEVICE (QBX-386,
// acceptance gate 0). The seam the port-recovery cases are written against.
//
//   port   the port id (default "capture"; only "capture" is ever listed)
//   state  fail  - listed, but every open() is refused (a busy device, a
//                  driver error); an instance already open keeps delivering;
//          gone  - unplugged: leaves the list, open() is refused, and every
//                  instance open on it goes deaf for good (its connection
//                  died, as an ALSA subscription does);
//          back  - present again: listed and openable. An instance opened
//                  before `gone` stays deaf - only a RE-OPEN hears it.
//
// REJECTED unless SMARAGD_MIDI_BACKEND is `capture`. Not undoable - it is the
// world outside the app, like plugging a cable.
class SMidiInPortStateAction : public SAction
{
public:
    SMidiInPortStateAction() = default;

    QString name() const override { return QStringLiteral( "midi-in-port-state" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString port_  = QStringLiteral( "capture" );
    QString state_ = QStringLiteral( "back" );
};

#endif // _SMIDIINTESTACTIONS_H_
