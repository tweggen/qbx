#ifndef SARMCENSUS_H
#define SARMCENSUS_H

#include "app/model/slink.h"
#include "app/model/sobject.h"
#include "app/model/sproject.h"

#include <QList>

/**
 * WHICH LANES ARE ARMED FOR RECORDING, over the WHOLE PROJECT.
 *
 * The arm flag is a plain per-lane boolean (`SObject::isArmedForRecording()`),
 * so there is no audibility rule here and nothing to get subtly wrong — but
 * "which lanes, project-wide" is still a question nobody could ask: every
 * existing reader walks the root it already has (the recorders walk the mixer,
 * the live plan walks the lane tree it is building a plan for). The status
 * bar's badge has to answer for lanes in roots nobody is looking at, which is
 * the whole reason it exists.
 *
 * A SIBLING OF `ssolo::soloedLanesInProject()`, NOT A SHARED WALK, and
 * deliberately: that function lives with the audibility RULE because solo's
 * effect IS that rule (in Global scope it follows the reference graph, not the
 * lane tree, and ssolorules.h's header spends forty lines on why). Arm has no
 * such rule — it never travels through a placement, because what is armed is
 * the lane the user armed — so folding the two walks together would put a
 * plain flag behind a doorway marked "here be solo scope".
 *
 * THE LANE TREE ONLY, every root. Only lanes carry the flag
 * (`SObject::isLane()`, proposal 41 D3), so the walk never descends into a
 * clip, and never into a fragment either: a fragment is a path container but
 * not a lane.
 *
 * NOTE ON A LOADED ARM. Until QBX-382 a project SAVED with a track armed came
 * back armed but INERT (design D9), and this census reported it because the
 * track's own Arm button did. Since QBX-382 the load itself DISARMS every
 * audio-input track (a post-load pass in objects/track, which walks the roots
 * through this census), so loading a project still opens no microphone, and an
 * instrument track that stays armed is live: census, button and live set
 * agree.
 */
namespace sarm {

namespace detail {

inline void collectArmedLanes( SObject *obj, QList<SObject *> &out )
{
    if( !obj ) return;
    for( SLink *lk : obj->childLinks() ) {
        if( !lk ) continue;
        SObject *child = &lk->getSObject();
        if( !child->isLane() ) continue;
        if( child->isArmedForRecording() ) out.append( child );
        collectArmedLanes( child, out );
    }
}

}  // namespace detail

/** Every armed lane in the project, master root first, then the arrangements
 *  in root order; parents before their children. */
inline QList<SObject *> armedLanesInProject( SProject *project )
{
    QList<SObject *> out;
    if( !project ) return out;
    // check_root_resolution: master -- enumerates EVERY root -- the master here, then project->arrangements() below
    if( SObject *master = project->masterRoot() )
        detail::collectArmedLanes( master, out );
    for( SObject *arr : project->arrangements() )
        detail::collectArmedLanes( arr, out );
    return out;
}

/** Is anything in the project armed? The predicate behind the badge's
 *  existence and the Disarm-all command's enabled state. */
inline bool anyArmedInProject( SProject *project )
{
    return !armedLanesInProject( project ).isEmpty();
}

}  // namespace sarm

#endif  // SARMCENSUS_H
