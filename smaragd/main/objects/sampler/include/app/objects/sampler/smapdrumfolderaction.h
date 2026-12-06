#ifndef _SMAPDRUMFOLDERACTION_H_
#define _SMAPDRUMFOLDERACTION_H_

// smapdrumfolderaction.h — map-drum-folder: a DRUM KIT FROM A FOLDER of the
// user's own one-shots (QBX-351, stage 1).
//
//   <map-drum-folder trackPath="0" slotIndex="0" path="Drums/My Kit"
//                    maxSeconds="10" audio="1"/>
//
// Scans `path` recursively (hidden files and folders, files that are not
// audio and files twSampleSource cannot decode are skipped and counted),
// plans the kit with sdrumkitmap.h (General MIDI drum keys from generic drum
// vocabulary; variants as velocity layers or a round-robin group; what is not
// classified on free keys above the GM range) and REPLACES the instance's
// program with it in ONE undo step (the author's decision of 2026-12-03: one
// folder is one kit, no append mode):
//   - every zone goes, the plan's zones come in (key order, fresh ids from
//     nextId), and the program's `name` becomes the folder's own name;
//   - the rest of the program (polyphony, the bus drives and output levels,
//     master tune) and its <Pads> table are KEPT: they are how the instance
//     is played, not the kit, and a pad already names its key (36 + n by
//     default, QBX-277), so pad 0 plays the kick;
//   - each zone is one key (keyLo = keyHi = rootKey), keyTrack off, mode
//     oneshot; the hats are choke group 1, so a closed or pedal hat cuts an
//     open one (nassau-digital DESIGN §2);
//   - each layer's src says WHERE ITS SAMPLE COMES FROM (QBX-371, invariant
//     41; a project never newly references a file outside it by path): a
//     file inside the project's folder is used in place (`file:` + its
//     project-relative spelling); a vault item is `vault:<hash>`; any other
//     file is COPIED into <project>/media/<folder name>/ (its subfolders
//     kept; plan 38's copy rules, smediadrop::materialiseIntoDir: "(2)" on a
//     clash, the same bytes reused, nothing overwritten) and the layer names
//     the copy, project-relative. The copies stay on undo (QBX-360's rule).
//
// WHY ONE REPLACEMENT AND NOT A COMPOSITE OF add-zone / remove-zone: the
// mapping is one edit of the program through SSamplerProgram::edit(), so it
// is all or nothing (a refusal of the fortieth zone leaves the program
// bit-identical), it publishes ONE snapshot instead of one per zone, and its
// inverse is the one the other whole-program verbs already have,
// restore-sampler-state with the state before (set-sampler-library,
// flatten-sampler-library). set-sampler-program cannot be the vehicle: it
// sets program attributes only, never zones.
//
// UNDO is exact: restore-sampler-state puts the previous program back byte
// for byte, nextId included, as it does for set-sampler-library — the
// mapping's ids existed only in the state the undo leaves, and the redo puts
// that very state back (same ids), never a fresh scan of the folder.
//
// ON A LIBRARY INSTANCE (QBX-282, invariant 35: every program verb there is
// an overlay edit) the same replacement is recorded in the overlay: one
// hide-zone per zone that plays, one add-zone (+ add-layer per layer) per
// planned zone with ids from the overlay range, and set-program name; the
// base is not touched. Inverse restore-sampler-state, as for every overlay
// edit.
//
// THE AUDIO FALLBACK (QBX-351, stage 2; sdrumaudio.h): the scan also
// analyses every decoded one-shot (centroid, low and body shares, high share,
// flatness, decay, pitch), and the planner gives a file whose NAME settles no
// role (unclassified, or ambiguous between roles the audio picks one of) the
// role its sound says: kick, snare, closed or open hat, crash, tom. A name
// that classifies is never overridden. `audio="0"` turns the fallback off
// (the stage-1 cases, which gate the names alone).
//
// THE REPORT (sdrumkitmap.h) is logged line by line and kept on the program
// object (SSamplerProgram::drumMapReport), which assert-drum-map reads.
//
// REFUSED, changing nothing: no `path`; a path that is not a folder; a folder
// with nothing to map (every file skipped or not a one-shot); a folder whose
// samples would need copying while the project is UNTITLED ("save the project
// first": there is no folder to copy into); a slot that does not host
// NassauDigital. (A refusal that comes after the copies -- a copy that fails,
// a slot that hosts no NassauDigital, a library overlay the core refuses --
// leaves the copies made, as an undo does.)
//
// A ZIP (QBX-351 stage 4, invariant 42): a `path` ending `.zip` is resolved
// as a file and EXTRACTED INTO THE PROJECT, into <project>/media/<archive
// name>/, by the one decompressor (smediaarchive::extractZip: plan 38's copy
// rules, Deflate64 / encrypted / zip-slip entries refused with the reason);
// the kit is planned from the files that extraction wrote and mapped in
// place. Each refused entry is a report line
// `key=-|role=-|file=<entry>|not-extracted=<why>`, then
// `archive|files=|refused=|skipped=|reused=|into=`. Refused: an untitled
// project, a zip that is not there or cannot be read, nothing extracted. The
// VAULT's way in is the shell's import-into-vault, then this verb over the new
// vault folder (sdrumkitui).
//
// THE REPORT's last line says where the samples went:
//   samples|copied=N|reused=R|vault=V|in-place=P|into=<media/<folder> or ->

#include "app/objects/sampler/ssampleractions.h"

class SMapDrumFolderAction : public SSamplerAction {
public:
    SMapDrumFolderAction() = default;
    QString name() const override { return QStringLiteral( "map-drum-folder" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override;

    // THE LAST REFUSAL, in words a user can read (QBX-351 stage 3, invariant
    // 40): the UI's "Build drum kit from folder…" shows it, because a refused
    // action reaches its submitter only as a count. Set by every refusal of
    // apply(), cleared by clearLastRefusal() (the UI, before its submit); main
    // thread only, as every apply is.
    static QString lastRefusal();
    static void    clearLastRefusal();

private:
    // refuse(), noting `words` (default: the logged reason) as lastRefusal().
    SApplyResult refuseNoted( const QString &words, const QString &why ) const;
    SApplyResult refuseNoted( const QString &why ) const;

    QString path_;
    double  maxSeconds_ = 10.0;
    bool    audio_ = true;
    // The state the FIRST apply left, so the redo puts back the very program
    // it made (same ids, the same files) instead of scanning again. Not
    // serialized: a property of the moment, like add-zone's created ids.
    bool        done_ = false;
    bool        doneLibrary_ = false;
    std::string doneProgram_, doneBase_, doneOverlay_;
    QStringList doneReport_;
};

#endif
