#ifndef SOBJECTCLONE_H
#define SOBJECTCLONE_H

#include <QString>

class SObject;
class SProject;

// A DEEP COPY OF ONE MODEL OBJECT, through its own file format (QBX-225).
//
// copy-plugin duplicates an instrument together with the model objects its
// slot OWNS (proposal 56 B4: NassauDigital's SSamplerProgram is an SObject
// child of the slot, in neither the descriptor nor the state blob). There is
// no clone() on SObject, and writing one per type is how a copy would come to
// differ from what a save + load gives back. So the copy IS a save + load of
// the one object: serialize() it, read the element back with the type's own
// registered instantiate function, exactly as SProjectLoader does for a file.
//
// The object's own <SLink> children name OTHER objects by id (a program's
// asset links name asset bodies); those are SHARED by the copy, never copied
// -- the same rule duplicate-clip keeps for content. The loader's dictionary
// is filled with handles to exactly those targets, so the type's instantiate
// function resolves them as it would on load.
//
// Returns the new object with ONE reference held for the caller (removeRef()
// once something else holds it), or null with `why` set: an element type with
// no registered loader, or one whose instantiate function failed. Main thread.
namespace sobjectclone {

SObject *deepCopy( SProject &project, SObject &original, QString *why = nullptr );

}  // namespace sobjectclone

#endif  // SOBJECTCLONE_H
