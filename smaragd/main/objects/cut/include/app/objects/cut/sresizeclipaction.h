#ifndef SRESIZECLIPACTION_H
#define SRESIZECLIPACTION_H

#include <memory>
#include <vector>

#include "app/actions/saction.h"
#include "app/objects/cut/stakestack.h"
#include "tw/core/twfraction.h"
#include "tw/core/twwarpmap.h"
#include "tw/graph/tw303aenv.h"
#include <QList>

// Action: set an SCut clip's whole window — its link start time, the cut's start
// offset into the content, the cut duration, the loop-segment length, and the
// grain stretch factor. The undoable form of every clip-edge gesture (trim,
// extend, slip, loop, time-stretch). Inverse restores the previous window (so it
// round-trips on undo/redo). The clip is addressed by track-path + link index.
//
// Take stacks (proposal 17): duration/loopLength/stretch write through to
// EVERY take (length ops affect all lanes). With `take` >= 0 the slip applies
// to that ONE take. With no take named, a DIRECT column's edit is an EDGE MOVE
// (QBX-466, STakeStack::moveColumnEdges): `srcStart` minus the active take's
// anchor is how far the edge moved over the material, every lane's window
// changes identically and no lane's material moves.
class SResizeClipAction : public SAction {
public:
    SResizeClipAction() = default;
    SResizeClipAction( const QList<int> &clipPath,
                       offset_t startTime, const Fraction &srcStart, length_t duration,
                       length_t loopLength = 0, const Fraction &stretch = Fraction(1),
                       int take = -1, bool broadcast = true );

    // W1: opt-in warp-anchor payload — when set, apply() also replaces the
    // clip's warp-anchor list (empty = clear). Absent = anchors untouched.
    void setWarpAnchors( const std::vector<twWarpAnchor> &a ) {
        setAnchors_ = true;
        anchors_    = a;
    }

    // QBX-466: an INVERSE-ONLY payload. A column edge move is not reversible
    // by the rule alone (a trim clips takes and collapses comp segments that
    // an extend cannot know to bring back), so the edge move hands its
    // inverse the column's exact prior geometry, which that inverse restores
    // verbatim. Never serialized: only the action that consumed the
    // information can hand it back (split-clip's TakeRestore, same reason).
    void setColumnRestore( const STakeStack::ColumnGeometry &g ) {
        columnRestore_ = std::make_shared<STakeStack::ColumnGeometry>( g );
    }

    // QBX-472 (cut inv. 10): what a COLUMN EDGE MOVE shows in the region it
    // reveals. Unset = the user's preference (STakeStack::
    // revealSilencePreferred), read at the first apply and PINNED, so a redo,
    // an edit-group fan-out and a recorded script all repeat the edit that
    // was made, whatever the option says later. `reveal="material"|"silence"`.
    enum class Reveal { Unset, Material, Silence };
    void setReveal( Reveal r ) { reveal_ = r; }

    QString name() const override { return QStringLiteral("resize-clip"); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QList<int> clipPath_;
    offset_t   startTime_   = 0;
    Fraction   srcStart_    = Fraction(0);  // exact source-domain slip anchor
    length_t   duration_    = 0;
    length_t   loopLength_  = 0;
    Fraction   stretch_     = Fraction(1);
    int        take_        = -1;   // stacks only: which take the slip targets
    // Edit groups: fan out to the members' corresponding clips. The slip is
    // synced by EXPLICIT take index (decision 3), so a stack anchor resolves
    // its take before fanning out.
    bool       broadcast_   = true;
    // W1 warp anchors (see setWarpAnchors()).
    bool                      setAnchors_ = false;
    std::vector<twWarpAnchor> anchors_;
    // QBX-466 (see setColumnRestore()).
    std::shared_ptr<STakeStack::ColumnGeometry> columnRestore_;
    // QBX-472 (see setReveal()).
    Reveal reveal_ = Reveal::Unset;
};

#endif // SRESIZECLIPACTION_H
