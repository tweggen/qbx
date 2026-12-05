#ifndef _SPREFGROUPS_H_
#define _SPREFGROUPS_H_

#include <QList>
#include <QString>
#include <QStringList>

// WHICH INI KEY ROAMS, AND IN WHICH FILE (plan 59 §3.10, §8.5, D9; QBX-358).
//
// Every key SSettings knows is EITHER a machine fact, which stays in this
// machine's smaragd.ini, OR a work-style preference, which roams with the user
// vault in `<vault>/.prefs/<group>.json`, one file per group. The groups are
// the author's (plan 59 §8.5):
//
//   recording       recording and new-project defaults: record mode,
//                   auto-fade, count-in, metronome and the other seeds
//   mixer-sampler   solo scope, the sampler's default view, the mixer's
//                   display options
//   look-and-feel   theme, mouse, editor preferences, log settings
//   media-browser   the media browser's options
//
// and the machine facts: the audio device, MIDI ports, paths (`vault/path`
// among them), the plugin scan, window and dock layout, accounts and secrets.
//
// THE TABLE IS IN sprefgroups.cpp, AND THE SHELL CONTRACT MIRRORS IT (inv.
// 81). tools/check_pref_groups.py fails the gate when a key any source reads
// or writes through SSettings matches no row, and when the CONTRACT's table
// and this one disagree. A key that reaches SSettings at run time without a
// row (a test's own key, a hand-edited INI) is treated as a MACHINE fact --
// it stays where it always was -- and is logged once.
namespace sprefgroups {

enum class Group {
    Machine,
    Recording,
    MixerSampler,
    LookAndFeel,
    MediaBrowser,
    Unclassified
};

// A row matches one key exactly, or a FAMILY: `p` itself and every key below
// `p/` (`audio/recordingOffsetMs/<device>`). Only machine facts are families;
// every roaming key is exact, so a group's keys can be listed (keysOf()).
enum Match { Exact, Prefix };

struct Row {
    const char *pattern;
    Match       match;
    Group       group;
};

// The table, for the checker's twin and for keysOf().
const Row *rows( int *count );

// The key's group: an exact row first, then the LONGEST matching family.
Group groupOf( const QString &key );

bool isRoaming( Group g );

// The file stem of a roaming group (`recording`, `mixer-sampler`,
// `look-and-feel`, `media-browser`); `machine` and `unclassified` otherwise.
QString stem( Group g );

// The four roaming groups, in a fixed order.
const QList<Group> &roamingGroups();

// The exact keys of a roaming group, sorted. Empty for any other group.
QStringList keysOf( Group g );

}  // namespace sprefgroups

#endif
