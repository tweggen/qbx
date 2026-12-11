#ifndef _SASSERTPATHLATENCYACTION_H_
#define _SASSERTPATHLATENCYACTION_H_

#include "app/actions/saction.h"
#include <QString>

/**
 * `assert-path-latency` -- proposal 60's describe seam for the graph's latency
 * vocabulary (§3.1, §5). M1 (QBX-406) is its SCAFFOLDING: it answers `own`
 * only. `path` and `align` are known attributes so a case that names them
 * fails loudly instead of passing on a verb that ignores them; M4 answers
 * them, appending to STrack::describePathLatency(), never inserting.
 *
 *   trackPath = ""   the track (any lane spelling), REQUIRED
 *   slot      = -1   < 0: the track (its plugin chain component, the series
 *                    sum of its inserts); >= 0: that slot's insert alone
 *   own       = ""   the exact own latency in frames, as the graph's
 *                    twComponent::ownLatencyFrames() answers it
 *   path      = ""   M4: the exact path latency the latency walk published
 *                    on the component (twComponent::pathLatencyFrames())
 *   align     = ""   M4, TRACK only: the delay the sum consuming the track
 *                    applies to it (the root's mixer or a folder's clip sum),
 *                    or "none" when nothing sums it; a slot has no align
 *                    field, so asking for one fails
 *   lin       = ""   M4, SLOT only: the insert's input latency, where its
 *                    parameter lanes are evaluated (P - lin, D10)
 *   mainAlign = ""   M5, SLOT only: the offset read on the insert's MAIN
 *                    input, lin - path(main) (D5: the key is the later)
 *   keyAlign  = ""   M5, SLOT only: the offset read on its sidechain KEY,
 *                    lin - path(key) (the main input is the later); 0 on an
 *                    unkeyed slot
 *   faderLin  = ""   M5, TRACK only: the fader's (twGainStage's) input
 *                    latency, where its self:Volume/Muted/Pan lanes are
 *                    evaluated (P - faderLin, section 3.8)
 *
 * Before reading, the verb runs SProject::publishLatency() -- the product's
 * own publication, the same walk the render session runs at its start -- so
 * it reports what the next render reads.
 *
 * It reads the SAME function the product will align with, not a
 * recomputation: the value comes from the component, which reads the slot's
 * CACHED latency (twPluginSlotProcessor::latencyFrames()), never the plugin.
 * Since M3 (QBX-407) that cache follows a saved state and every real change;
 * its counters are `assert-plugin-latency`.
 */
class SAssertPathLatencyAction : public SAction
{
public:
    SAssertPathLatencyAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override { return QStringLiteral( "assert-path-latency" ); }
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral( "trackPath" ), QStringLiteral( "slot" ),
               QStringLiteral( "own" ), QStringLiteral( "path" ),
               QStringLiteral( "align" ), QStringLiteral( "lin" ),
               QStringLiteral( "mainAlign" ), QStringLiteral( "keyAlign" ),
               QStringLiteral( "faderLin" ) }; }

private:
    QString trackPath_;
    int     slot_ = -1;
    QString own_;
    QString path_;
    QString align_;
    QString lin_;
    QString mainAlign_;
    QString keyAlign_;
    QString faderLin_;
};

#endif
