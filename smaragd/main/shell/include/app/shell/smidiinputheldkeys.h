#ifndef _SMIDIINPUTHELDKEYS_H_
#define _SMIDIINPUTHELDKEYS_H_

#include <QObject>
#include <QSet>
#include <QString>

#include "tw/devices/midi_in_fanout.h"

class QTimer;

/**
 * SMidiInputHeldKeys - the keys HELD on one MIDI input source right now
 * (QBX-432, the author's rule piano-roll-lit-keys-input-and-playback).
 *
 * THE SOURCE OF TRUTH IS THE PORT, as it is for every other reader of MIDI
 * input in the app: a private SINK of the port's SMidiInputHub fan-out (its
 * own SPSC ring, filled on the device thread), acquired with the track's
 * channel as the fan-out's own mask, exactly as the NassauDigital editor's
 * hand-selection tap (SSamplerEditor::syncTap / pollTap) and the shell's key
 * taps (SSamplerKeyTaps) acquire theirs. The hub's interface is unchanged:
 * this is one more consumer of the fan-out it already offers, so the live
 * lane, the recorder and thru do not know it exists. A device port, the
 * computer keyboard's in-process port (`keyboard`, which the virtual
 * keyboard plays through SApplication::keyboardNoteOn) and the capture port
 * a headless case injects into are all just ports here.
 *
 * WHICH SOURCE: the caller says, with setSource(port, channel) -- the port
 * and channel of the EDITED TRACK's MIDI input (STrack::trackInputMidiPort /
 * trackInputMidiChannel). An empty port releases the tap. A source that did
 * not change keeps its sink and what is in its ring; a changed one is
 * released and acquired anew, and the held set is cleared (a key held on the
 * old source is not held on the new one).
 *
 * THE HELD SET: a note-on (velocity > 0) adds its key, a note-off or a
 * note-on at velocity 0 removes it, CC 120 / CC 123 (all sound / all notes
 * off) clear it. Keys only: two channels holding the same key on an "any"
 * source are one lit key, which is what a key column can show.
 *
 * LOCAL HOLDS (the QBX-434 hook): holdLocal(key, down) marks a key held by
 * the editor itself -- the piano roll's own keyboard audition, which is
 * filed (QBX-434) and not built. It is a separate set, merged into held(),
 * so an audition that sends its note straight to the instrument (and so
 * never reaches the track's input port) still lights the key it plays, and
 * a source change does not drop it.
 *
 * THREADING: main thread only, apart from the ring the device thread fills.
 * A 10 ms poll runs while a sink is held (the sampler editor's cadence).
 */
class SMidiInputHeldKeys : public QObject
{
    Q_OBJECT
public:
    explicit SMidiInputHeldKeys( QObject *parent = nullptr );
    ~SMidiInputHeldKeys() override;

    /** Follow `port` / `channel` (-1 = any). Empty port = no source. */
    void setSource( const QString &port, int channel );

    /** Drain the ring now (the poll's work; what a test seam calls). Returns
     *  how many messages it read. */
    int poll();

    /** Every key held right now: the source's and the local holds. */
    QSet<int> held() const;

    /** The QBX-434 hook: a key the editor holds itself (see above). */
    void holdLocal( int key, bool down );

    const QString &port() const { return port_; }
    int  channel() const { return channel_; }
    /** True while a sink on the source's port is held. */
    bool tapped() const { return sink_ != nullptr; }

signals:
    /** held() changed. */
    void changed();

private:
    void release_();

    QString                    port_;
    int                        channel_ = -1;
    audio::MidiInFanout       *fanout_ = nullptr;
    audio::MidiInFanout::Sink *sink_   = nullptr;
    QTimer                    *timer_  = nullptr;
    QSet<int>                  held_;
    QSet<int>                  local_;
};

#endif // _SMIDIINPUTHELDKEYS_H_
