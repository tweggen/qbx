#ifndef _SDRUMKITMAP_H_
#define _SDRUMKITMAP_H_

// sdrumkitmap.h — the DRUM KIT FROM A FOLDER planner (QBX-351, stage 1): which
// file of a folder of one-shots goes on which General MIDI drum key, as zones
// and layers of a NassauDigital program. PURE: names and lengths in, a plan and
// its report out. No file is opened here and no program is touched; the verb
// that scans the folder and builds the program is map-drum-folder
// (smapdrumfolderaction.h), and drumkitmap_test drives everything below over
// INVENTED names.
//
// THE LEGAL RULE (the author's decision of 2026-12-03, not negotiable): the
// classifier knows GENERIC DRUM VOCABULARY only (kick, bd, snare, sd, hat, hh,
// ch, oh, tom, clap, rim, crash, ride, cowbell, shaker, ...). No table,
// spelling or special case here may be keyed to a particular pack, archive,
// vendor, machine or download, and no test names one.
//
// CLASSIFICATION (classify): a file's own name decides first; when it names no
// role, the folders above it do, nearest first, with the file name's modifiers
// still applying ("Hats/Open 01.wav" is an open hat). Ambiguity is reported,
// never guessed:
//   - two different instruments in one name ("Kick Snare Layer") -> ambiguous;
//   - a modifier pair that contradicts itself ("Open Closed Hat") -> ambiguous;
//   - an instrument word that names no single role ("bell": cowbell or ride
//     bell; "cymbal": crash or ride) -> ambiguous;
//   - a short ABBREVIATION (ch, oh, bd, sd, cp, ...) when the folder ALSO holds
//     a longer word that starts with it and is not drum vocabulary ("ch" beside
//     "chord") -> ambiguous, because the abbreviation may then be that word's.
// An ambiguous or unclassified file is never dropped: it goes on a free key
// above the GM range like any unclassified one, and the report marks it.
//
// VARIANTS (plan): files of one role, in one folder, whose names differ only
// by an explicit round-robin marker or a velocity tag form a GROUP, one zone:
//   - velocity tags (`v1`..`v4`, `vel 2`, soft / medium / hard) split the
//     velocity range into equal windows, softest lowest; files sharing a tag
//     take turns as a round-robin group inside their window;
//   - a round-robin marker and its number (`rr 2`, `alt1`, `var 3`) makes
//     one round-robin group;
//   - at most four layers per zone (the core's limit); a group's further
//     zones are placed like further sounds (below).
// A PLAIN number is NOT a variant (QBX-381, the author's decision of
// 2026-12-06): "Kick 1" and "Kick 2" are two different kicks, each on its own
// key, as are "Kick Deep" and "BD Punch". Several sounds of one role are
// ordered by their name without the number, then by the number's VALUE
// ("Kick 2" before "Kick 10"), then by path.
//
// KEYS (QBX-381): TWO PASSES.
//   Pass 1 gives every sound its role's standard key: each role's first
//   sound its first key, then the role's other standard keys (a second kick
//   on 35, a second snare on 40) to the next. The TOMS are PACKED on the
//   white keys 41 43 45 47 48, lowest on 41, sorted floor < high floor < low
//   < tom < mid < high; toms of one word sort by their plain number the
//   drummer's way, Tom 1 the HIGHEST (Tom 1..5 on 48 47 45 43 41); toms placed
//   by their sound sort by their measured pitch. A sixth tom is a leftover.
//   Pass 2 places the leftovers on a key the kit leaves empty NEAR their
//   role's standard keys: at most kNearby (6) semitones away, the nearest
//   first, the lower of two equally near; kicks only DOWNWARD from 36 (35,
//   34, 33, ...), toms only UPWARD from 48. Nothing free nearby: "on top",
//   the free keys 82..127 upward, then 34..0 downward. What is not
//   classified, and what is ambiguous, takes the next of those free keys
//   after every leftover, in path order. A file that finds no key at all is
//   reported `no-free-key`. Every zone off its role's first standard key
//   (for a tom: off its packed key) is marked `overflow`.
//
// NOT A ONE-SHOT: a name with `loop` in it, or a file longer than
// Options::maxSeconds, is listed `not-one-shot` and not mapped, whatever it
// sounds like.
//
// THE AUDIO FALLBACK (stage 2, sdrumaudio.h): a file whose name's confidence
// is below Options::audioBelow (0.5: every name that classifies scores at
// least 0.525, so this is exactly an UNCLASSIFIED or AMBIGUOUS name) takes the
// role its sound says (Input::audio), when there is one:
//   - an ambiguous name takes it only when it is one of the name's own
//     candidates ("Kick Snare Layer" may become a snare, never a hat);
//   - a file placed by its sound is its own group (no variants are read from
//     a name that said nothing), on its role's keys as any other group;
//   - toms placed by their sound keep the role `tom` and are packed with
//     the other toms by their measured pitch, lowest first (KEYS above);
//   - its report line carries `|by-audio|features=...` at the END (and
//     `|name-ambiguous=a/b` for an ambiguous name), the summary `|by-audio=N`.
// A name that classifies is never overridden by its sound, with ONE
// refinement (QBX-366, the author's decision of 2026-12-05): a name that says
// only HAT ("Hat 01", "HH 2", "Hats/01"; no open, closed or pedal, so it
// classifies as a closed hat at 0.7) keeps the hat role and lets its DECAY
// decide closed (42) or open (46), via Input::hat (sdrumaudio.h hatByDecay).
// A name that says open, closed or pedal still wins over the sound. Such a
// line APPENDS `|split-by-sound|features=...`, the summary
// `|split-by-sound=N`. `audio="0"` turns it off with the rest of the audio.

#include <QString>
#include <QStringList>
#include <QSet>
#include <QVector>

namespace sdrumkit {

enum class Role {
    None,
    Kick, SideStick, Snare, Clap,
    ClosedHat, PedalHat, OpenHat,
    TomFloor, TomLow, Tom, TomMid, TomHigh,
    Crash, Ride, RideBell, China, Splash,
    Tambourine, Cowbell, Vibraslap,
    Bongo, Conga, Timbale, Agogo, Cabasa, Shaker,
    Whistle, Guiro, Claves, Woodblock, Cuica, Triangle,
};

// "kick", "closed-hat", ... — the report's spelling. "-" for None.
QString roleName( Role role );

// The keys a role is placed on, first choice first. `second` puts a pair
// instrument's other GM key first: a LOW bongo, conga, timbale, agogo or
// woodblock, a HIGH floor tom, a LONG whistle or guiro, a MUTED cuica or
// triangle. A tom's key is its place in a full five-tom kit (floor 41, low
// 43, tom 45, mid 47, high 48); the planner PACKS the toms a kit has onto
// 41 43 45 47 48 instead (QBX-381), so a lone tom of any word plays on 41.
QVector<int> roleKeys( Role role, bool second = false );

// The hi-hat roles share one choke group (nassau-digital DESIGN §2: a note in
// group g cuts the voices of group g), so a closed or pedal hat cuts an open
// one. 0 = no choke group.
int roleChoke( Role role );

// The words a name is made of: lower case, split at every non-alphanumeric
// character, at letter/digit boundaries and at camel case ("ClosedHat01" ->
// closed, hat, 01). Pure.
QStringList tokens( const QString &segment );

// What the WHOLE folder says, for the abbreviation rule: every token of every
// path.
struct FolderContext {
    QSet<QString> tokens;
    static FolderContext of( const QStringList &relPaths );
};

struct Classification {
    Role        role       = Role::None;
    bool        ambiguous  = false;
    QStringList candidates;        // ambiguous: what it could be ("kick", "snare")
    double      confidence = 0.0;  // 0..1; 0 when None or ambiguous
    QString     by;                // the word(s) that decided, or why it is ambiguous
    bool        second     = false;  // the pair's other key first (roleKeys)
    bool        loop       = false;  // the name says `loop`
    int         velRank    = 0;    // 0 = no velocity tag
    int         number     = -1;   // the round-robin number (rr/alt/var), -1 = none
    QString     stem;              // the folder plus the name without rr/velocity tag: one group
    bool        hatOnly    = false;  // the name says hat and no open/closed/pedal (QBX-366)
    // QBX-381: a PLAIN number is a different sound, not a variant.
    int         plain      = -1;   // the name's last plain number, -1 = none
    QString     base;              // the stem without that number: the sounds' order
};

// relPath: the file's path below the mapped folder, '/'-separated, extension
// included. Pure.
Classification classify( const QString &relPath, const FolderContext &ctx );

struct Input {
    QString relPath;
    double  seconds = -1.0;   // the decoded length; < 0 = not known
    // What the file SOUNDS like (sdrumaudio.h), filled by the scan.
    bool    analysed = false;
    Role    audio    = Role::None;
    double  pitch    = 0.0;    // Hz, for spreading toms; 0 = none
    QString features;          // featuresText, for the report
    // A hat name's closed/open split by its decay (hatByDecay, QBX-366):
    // ClosedHat or OpenHat, None when not analysed.
    Role    hat      = Role::None;
};

struct Options {
    double maxSeconds = 10.0;  // longer than this is not a one-shot
    bool   audio      = true;  // the audio fallback
    double audioBelow = 0.5;   // a name's confidence below this asks the audio
};

struct PlanLayer {
    QString relPath;
    int     velLo   = 1;   // velocity runs 1..127 (QBX-337)
    int     velHi   = 127;
    int     rrGroup = 0;
    // QBX-366: a hat name whose closed/open came from its decay; the
    // features that decided, for the report.
    bool    splitBySound = false;
    QString features;
};

struct PlanZone {
    int                key  = -1;
    Role               role = Role::None;   // None for unclassified / ambiguous
    int                choke = 0;
    bool               overflow     = false;
    bool               unclassified = false;
    bool               ambiguous    = false;
    QString            by;                   // the first layer's classification
    QString            candidates;           // ambiguous: "kick/snare"
    bool               byAudio = false;      // the role came from the sound
    QString            features;             // byAudio: featuresText
    QString            nameAmbiguous;        // byAudio: the name's candidates, if it had any
    QVector<PlanLayer> layers;
};

struct Plan {
    QVector<PlanZone> zones;       // in key order
    // One line per file (mapped files in zone order, then the rest by path),
    // after a summary line; the seam assert-drum-map reads (see the .cpp for
    // the grammar).
    QStringList report;
    int mapped = 0, unclassified = 0, ambiguous = 0, notOneShot = 0, noKey = 0, byAudio = 0;
    int splitBySound = 0;   // hat names split closed/open by their decay (QBX-366)
};

// inputs: every audio file found, any order (they are sorted by path here).
// `skipped`: files the scan skipped (hidden, not audio, undecodable), only
// counted into the summary.
Plan plan( const QVector<Input> &inputs, const Options &options, int skipped = 0 );

}  // namespace sdrumkit

#endif
