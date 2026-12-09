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
 *   path      = ""   REFUSED until M4
 *   align     = ""   REFUSED until M4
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
               QStringLiteral( "align" ) }; }

private:
    QString trackPath_;
    int     slot_ = -1;
    QString own_;
    QString path_;
    QString align_;
};

#endif
