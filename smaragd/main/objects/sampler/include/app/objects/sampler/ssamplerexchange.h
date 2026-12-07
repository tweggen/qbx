#ifndef _SSAMPLEREXCHANGE_H_
#define _SSAMPLEREXCHANGE_H_

// ssamplerexchange.h — EXCHANGING THE SOUNDS ON TWO KEYS (QBX-393; the
// author's decision of 2026-12-07; objects/sampler CONTRACT invariant 48).
//
// The editor's Pad view (pad onto pad) and Key view (key onto key) drag a
// SOUND -- the zones covering a key -- onto another key. The zones keep their
// ids and everything but their keys; only `keyLo`, `keyHi` and `rootKey`
// move, so the pads (which name keys, not zones), the keyboard and incoming
// MIDI notes all follow. A pad is never re-pointed (`set-pad-key` stays the
// pad-only edit).
//
// THE RULE (plan()), the one function the verb applies and the editor's drag
// previews, so the two can never disagree:
//
//   A = the zones covering fromKey, B = the zones covering toKey (the core's
//   zonesCoveringKey: keyLo <= key <= keyHi, at any velocity). Several zones
//   on one key (velocity layers stacked as zones) are ONE sound and move
//   together, keeping their layout.
//
//   * B empty: a MOVE. Every zone of A moves by d = toKey - fromKey.
//   * B == A (both keys inside the same sound, e.g. a melodic zone dragged by
//     one of its own keys): a MOVE of that sound by d, the same way.
//   * A and B disjoint: an EXCHANGE. The sounds swap their key spans (a span
//     is lowest keyLo .. highest keyHi of the sound): A moves by
//     spanB.lo - spanA.lo, B by the opposite. Only when the spans hold the
//     same number of keys (one-key drum zones always do).
//   * Every moved zone's rootKey moves by the same offset as its range, so
//     every key of the sound keeps its distance to the root and the sound
//     plays exactly as it did on its new keys: the pitch (key - rootKey, the
//     core's keyOffset, when keyTrack is on and the zone is not in tempo
//     mode) and the filter key tracking (filterKeyTrack * (key - rootKey))
//     alike. A stretched (tempo-mode) zone or one with keyTrack off has no
//     key pitch to keep, and its root still moves with it, so the filter key
//     tracking stays as it was. A root outside the range moves too.
//
// REFUSED (the reason in words; nothing changes):
//   * a key outside 0..127, fromKey == toKey;
//   * no zone covers fromKey (there is no sound to move);
//   * A and B share some zones but not all (which sound moves is ambiguous);
//   * an exchange whose spans hold different numbers of keys;
//   * a moved zone whose keyLo, keyHi or rootKey would leave 0..127;
//   * a moved zone whose keys would overlap a zone that does not move (at any
//     velocity -- the drop rule's reading of "a key a zone covers").
//
// Qt for the reason text only; no QObject. Main thread (it reads the model).

#include "app/objects/sampler/ssampleractions.h"

#include <QString>
#include <QVector>

#include <cstdint>
#include <vector>

namespace audio {
class twSamplerProgramModel;
}

namespace ssamplerexchange {

struct Move {
    std::uint32_t zone = 0;
    int keyLo = 0, keyHi = 0, rootKey = 0;   // before
    int toLo = 0, toHi = 0, toRoot = 0;      // after
};

struct Plan {
    bool ok       = false;
    bool exchange = false;   // false: a move
    QVector<std::uint32_t> from;   // the zones covering fromKey
    QVector<std::uint32_t> to;     // the zones covering toKey
    std::vector<Move> moves;       // every zone that moves, A first, in program order
    QString why;                   // the refusal, when !ok
};

Plan plan( const audio::twSamplerProgramModel &model, int fromKey, int toKey );

// "1;3" for the log and the reasons.
QString idText( const QVector<std::uint32_t> &ids );

}  // namespace ssamplerexchange

// exchange-zone-keys: `trackPath`, `slotIndex`, `fromKey`, `toKey` (each
// 0..127; REQUIRED). Applies ssamplerexchange::plan(): one undo step however
// many zones move. On a program of its own the zones are edited through
// SSamplerProgram::edit() (one core set-zone per zone: keyLo, keyHi, rootKey,
// absolute) and the inverse is `restore-sampler-values` with every replaced
// value; on a LIBRARY instance (invariant 35) each moved zone is one overlay
// `set-zone` with `keyLo.was`, `keyHi.was`, `rootKey.was`, the base untouched,
// and the inverse is `restore-sampler-state`. The selection is not touched:
// it holds zone ids, and the ids do not change, so it follows the sounds.
class SExchangeZoneKeysAction : public SSamplerAction {
public:
    SExchangeZoneKeysAction() = default;
    SExchangeZoneKeysAction( const QString &trackPath, int slotIndex, int fromKey, int toKey )
        : SSamplerAction( trackPath, slotIndex ), fromKey_( fromKey ), toKey_( toKey ),
          hasFrom_( true ), hasTo_( true ) {}
    QString name() const override { return QStringLiteral( "exchange-zone-keys" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override;

private:
    int  fromKey_ = -1;
    int  toKey_   = -1;
    bool hasFrom_ = false;
    bool hasTo_   = false;
};

#endif
