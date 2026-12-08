#ifndef SPLACEMENTS_H
#define SPLACEMENTS_H

#include "app/model/sclipwindow.h"
#include "app/model/sobject.h"
#include "app/model/sobjectpath.h"
#include "app/model/sproject.h"

/**
 * The placement service (proposal 14, follow-up to Phase 6): generic
 * container/placement resolution for action code.
 *
 * Most actions that used to dynamic_cast to STrack/SStdMixer only needed
 * (a) "give me a valid root container" and (b) "resolve this path to a lane
 * I may place clips on" — every operation that followed (childAt,
 * indexOfChild, childCount, setParent, setVolume, …) is plain SObject/SLink
 * API. Those casts were the objects-slice cycle. Lane-ness is expressed by
 * SObject::isLane() (STrack and SStdMixer return true; proposal 41 D3 split
 * it from isPathContainer(), which merely scopes generic path descent — a
 * fragment answers the latter true and this one false), so this
 * header names no concrete types and lives in the model.
 *
 * Actions that genuinely mutate the mixer's lane LIST (insertTrack,
 * removeTrack, reorderTrack, …) are type-specific by nature and live in the
 * mixer slice instead of using this service.
 */
namespace splacements {

// The project's root container, or null when there is no usable root.
inline SObject *rootContainer( SProject *project )
{
    return project ? project->masterRoot() : nullptr;
}

// Resolve `path` from `root` to a lane (a container clips/placements may be
// parented to: a track, or the root mixer itself). Null if the path is
// dangling or the object is not a lane.
inline SObject *laneAt( SObject *root, const QList<int> &path )
{
    SObject *obj = strackpath::resolveByPath( root, path );
    return ( obj && obj->isLane() ) ? obj : nullptr;
}

// THE PLACEMENT DESTINATION RESOLVER (proposal 45 AC5.1 / D6).
//
// `laneAt()` answers "is this a lane"; this answers the narrower question every
// verb that PUTS A CLIP SOMEWHERE has to ask: "is this a lane that accepts
// clips". A system lane is a lane in every other sense -- it has a head, a
// fader, a meter, solo/mute state and child tracks -- and it must not directly
// carry sample or event material (D6).
//
// IT IS A SEPARATE FUNCTION RATHER THAN A WIDENED laneAt() ON PURPOSE. laneAt()
// is also the resolver for REMOVING a clip, for resizing one, for splitting
// one and for finding a clip's parent; refusing a system lane there would make
// material that somehow got onto one impossible to take off again, and would
// turn every read path into a policy decision. The policy belongs at the
// DESTINATION and nowhere else.
//
// `SObject::acceptsClips()` existed from M1 as a predicate with NO CONSUMER --
// asserted by the testkit and read by nothing, so the policy it describes was
// not enforced anywhere. This is the consumer.
//
// IT TAKES THE VERB NAME because AC5.1 requires the refusal to be ANNOUNCED
// and to name the lane. A caller that merely returned null would refuse
// silently, and a silent refusal of a drag-and-drop reads to the user as the
// app having dropped their clip on the floor.
// RESOLVE A LANE FROM ITS SURFACE SPELLING, project-aware (proposal 45 M7).
//
// The one entry point that understands `$send:<name>` (AC7.2). Everything else
// in this header takes a QList<int>, which by then has lost the name -- and a
// name maps to a sentinel only against a particular root, so the resolution
// cannot live in the pure string->path parser (that one is called from
// readXml(), where there is no project, and it fails CLOSED on the name form
// rather than guessing).
//
// It also peels the root qualifier itself, honouring parseInto's "the first
// qualifier wins" rule through `rootInOut`, so a caller replaces the usual
// three lines (parseInto, rootNamed, resolveByPath) with one and gains the
// name form. A caller that keeps the three lines simply does not support
// `$send:<name>` and refuses it cleanly.
// `rootOut`, when given, receives the ROOT the spec resolved against -- a
// caller that goes on to ask pathOf() or walk childLinks() needs the same root
// this used, not one it re-derives and could disagree with.
SObject *laneBySpec( SProject *project, const QString &spec,
                     QString &rootInOut, SObject **rootOut = nullptr );

// THE INVERSE OF laneBySpec (QBX-231): the spelling that addresses `obj`, with
// the root qualifier of whichever root actually holds it -- "0,1" in the
// master, "Drums:0" in the arrangement Drums, "Riff:1" inside the asset
// fragment Riff. Empty when no root reaches it (it has left the project).
//
// A widget that holds a track POINTER and must submit an action addressing it
// asks this, never pathOf( rootContainer() ): that answers only for the master,
// so in an arrangement tab it came back empty and the insert strip's every
// gesture -- Add Effect, Remove, Bypass, Edit -- returned without a word.
// Roots are tried in the order rootNamed() resolves names (master, then
// arrangements, then assets), so the spelling produced is one that resolves
// back to the same object.
QString specOf( SProject *project, SObject *obj );

// THE ROOT OBJECT specOf() QUALIFIES ITS SPELLING WITH (QBX-246). Null when no
// root reaches `obj`.
//
// For a caller that holds a POINTER and needs the root ITSELF rather than a
// spelling -- to index a lane against it (sclipcolors::indexForLane), to walk
// its children, to hand it to a widget. Such a caller must not re-derive the
// root by parsing specOf()'s string and resolving the name again: the two
// walks could disagree, and the pair would then describe different roots for
// one object. Both answers come out of the same walk, in the same order, by
// construction.
//
// It is NOT a replacement for rootNamed(): a caller that has a NAME (a case's
// attribute, an action's pathRoot_) asks that one. This is for the inverse
// direction only -- object first, root second.
SObject *rootHolding( SProject *project, SObject *obj );

SObject *placementLaneAt( SObject *root, const QList<int> &path,
                          const char *verb );

// THE STRUCTURAL / LIVE-INPUT REFUSAL (proposal 45 AC5.2 / D6).
//
// True, having ANNOUNCED it, when `verb` must refuse because `obj` is a system
// lane. Used by the eight verbs D6 enumerates -- arm-track, set-monitor-mode,
// set-track-input, remove-track, reparent-track, move-track, set-track-solo
// and set-track-midi-output -- each of which resolves its own target and then
// asks this ONE question, so the eight messages cannot drift apart and a ninth
// verb has one obvious thing to call.
//
// It is deliberately NOT folded into the resolvers those verbs already use.
// `laneAt()` is shared with every read and every removal path (see above), and
// several of these verbs must keep working on a system lane's CHILDREN -- a
// user track nested under the master is an ordinary track in every respect.
// The question is about the addressed object alone.
bool refuseSystemLane( SObject *obj, const char *verb );

// ...and the same question ASKED, without announcing anything (QBX-396):
// true exactly when refuseSystemLane() would refuse `obj`, because it is the
// one test refuseSystemLane() itself makes. A VIEW deciding whether to draw a
// control those verbs would refuse -- the arranger head's R and monitor
// speaker, the mixer strip's R -- asks THIS, never a list of lane kinds of its
// own: the author's convention `no-refuse-only-controls-on-system-lanes`
// (main/timeline CONTRACT inv. 70). A private list agrees today and drifts
// the day a system role is added.
bool refusesSystemLaneVerbs( const SObject *obj );

// THE SOLO-REFUSAL TEST (QBX-398), NARROWER than refusesSystemLaneVerbs():
// true for the lanes where solo has no meaning -- the MASTER (it is the sum
// every solo is heard through, not a source in it) and the CONDUCTOR (it
// carries no audio). False for a SEND lane: soloing an FX return is a normal
// mixing move (the author's convention
// `solo-on-sends-hidden-on-master-conductor`), and false for every user
// track. set-track-solo refuses exactly where this is true, and the arranger
// head's S and the mixer strip's S are drawn exactly where it is false --
// asked of THIS, never of a list of lane kinds of their own (timeline
// inv. 70's rule, one control over).
bool refusesSolo( const SObject *obj );

// ...and what the USER is told about it (QBX-176): "Can't <doing> the
// <role> lane.", e.g. systemLaneRefusal( master, "arm" ) is "Can't arm the
// master lane." The verb's caller returns it as SApplyResult::reason, and
// the action history puts it on the status bar. `obj` must be the system
// lane refuseSystemLane() just refused.
QString systemLaneRefusal( const SObject *obj, const char *doing );

// Resolve `path` from `root` to a generic path CONTAINER (proposal 41 M2b):
// anything the index-path search may descend into, which since D3 is a
// STRICTLY WIDER set than isLane() -- a lane fragment answers isPathContainer()
// true and isLane() false. This is what makes a clip's PARENT resolvable when
// that parent is a fragment, while laneAt() -- the placement DESTINATION
// resolver -- stays exactly as strict as it always was: a clip still cannot be
// moved into or out of a fragment (unpack-clips remains the only way out), it
// can only be addressed once it is already there. Null if the path is
// dangling or the object is not a path container at all (e.g. a plain clip).
inline SObject *containerAt( SObject *root, const QList<int> &path )
{
    SObject *obj = strackpath::resolveByPath( root, path );
    return ( obj && obj->isPathContainer() ) ? obj : nullptr;
}

// --- Root-qualified resolution (proposal 09 D21, extended by proposal 41 M2b)
//
// The root a qualified path names: the MASTER when the qualifier is empty,
// else a registered ARRANGEMENT of that name, else -- new in M2b -- a
// registered ASSET of that name whose windowed content is a lane FRAGMENT
// (a non-lane path container), in which case the qualifier addresses the
// fragment's own children ("MyLoop:0" = the first clip packed into "MyLoop",
// the same shape "Drums:0" already has for an arrangement). An UNKNOWN name
// still yields null and NEVER falls back to the master -- that refusal is the
// safety property the whole scheme buys, and a fallback would reintroduce
// exactly the silent wrong-tree edit it exists to prevent.
//
// Arrangements WIN a name collision, so every path that already resolved
// keeps its current meaning; the asset fallback only ever fires where a name
// resolves to nothing today. An asset over a plain lane (STrack/SStdMixer,
// e.g. a folder-track "container asset") gains NO second name here -- that
// lane is already addressable by itself, and isLane() screens it out below.
// Addressing is by the asset's NAME, deliberately never reachable through a
// placement path (proposal 41 M2b D2): editing "through a placement" would
// falsely imply the edit is local to that one placement, when every edit
// inside a fragment is shared by construction (D2 -- one asset, N placements).
inline SObject *rootNamed( SProject *project, const QString &rootName )
{
    if( !project ) return nullptr;
    if( rootName.isEmpty() ) return project->masterRoot();
    if( SObject *arr = project->arrangement( rootName ) ) return arr;
    if( SObject *asset = project->asset( rootName ) ) {
        if( SClipWindow *w = SClipWindow::of( asset ) ) {
            SObject &content = w->windowContent();
            if( content.isPathContainer() && !content.isLane() ) return &content;
        }
    }
    return nullptr;
}

// Resolve a qualified spec ("Drums:0,1", or "0,1" for the master) to a lane.
// Null for an unknown root, a dangling path, or a non-container target.
inline SObject *laneAtQualified( SProject *project, const QString &spec )
{
    const strackpath::QualifiedPath q = strackpath::parseQualified( spec );
    SObject *root = rootNamed( project, q.root );
    if( !root ) return nullptr;
    return laneAt( root, q.idx );
}

// Resolve a clip PLACEMENT: `path` addresses a child link of a path
// CONTAINER (last index = link index within it). Null for dangling paths or
// when the addressed child is itself a lane (a nested track, not a clip).
//
// Proposal 41 M2b: the parent resolves through containerAt(), not laneAt() --
// a fragment is a path container but never a lane, so this is what makes a
// clip's PROPERTY editable once it is already inside one (resize-clip,
// set-pitch, ...), while every verb whose destination resolves through
// laneAt() directly (place-clip, pack-clips' own lane check, ...) keeps
// refusing to move a clip into or out of a fragment. The final check is
// UNCHANGED and still uses isLane(): a nested track is still never returned
// as if it were a clip, fragment or not.
inline SLink *placementAt( SObject *root, const QList<int> &path )
{
    if( path.isEmpty() ) return nullptr;
    QList<int> containerPath = path;
    int idx = containerPath.takeLast();
    SObject *container = containerAt( root, containerPath );
    SLink *lk = container ? container->childAt( idx ) : nullptr;
    if( !lk || lk->getSObject().isLane() ) return nullptr;
    return lk;
}

}  // namespace splacements

#endif
