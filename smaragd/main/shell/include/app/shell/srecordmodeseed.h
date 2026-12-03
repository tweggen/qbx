#ifndef _SRECORDMODESEED_H_
#define _SRECORDMODESEED_H_

#include <QString>

class SProject;

/**
 * Seed a BRAND-NEW project's record mode from the user's INI (plan 53 §5.2).
 *
 * WHY IT LIVES IN shell, AND NOT IN SProjectProps::defaults(). `defaults()` is
 * in `model`, and model may not include `servicesui` where SOpt lives
 * (tools/check_layering.py gives model no app-layer edges at all). So the seed
 * runs where the shell CONSTRUCTS a project that will not be loaded into.
 *
 * And not in `servicesui` either, which is where plan 53 §5.2 put it: SOpt's
 * KEYS are in servicesui but SSettings, which READS them, is in shell, and
 * servicesui may not depend on shell. The helper has to sit beside the reader.
 *
 * CALL IT ONLY FOR A FRESH PROJECT, NEVER AFTER fileOpen(). fileOpen's
 * `new SProject()` is the empty shell the loader fills, and property loading
 * MERGES over whatever is already there
 * (SProject::readPreChildrenAttributes inserts per loaded key), so a seed
 * written there would survive for every file that LACKS the key -- i.e. every
 * project saved before plan 53 would silently read the user's INI value
 * instead of "takes".
 *
 * Since QBX-169 the load itself resets the properties to
 * SProjectProps::defaults() before reading the file's keys, so a seed written
 * BEFORE the load is wiped on every load path, and record_mode_ini_seed.qxa
 * asserts exactly that negative (a file without the key, loaded into a project
 * seeded `replace`, reads `takes`). The rule still matters for a seed written
 * AFTER the load, which would survive, and which no .qxa can reach.
 *
 * It writes the property only when the seeded value DIFFERS from
 * SProjectProps::recordModeDefault(), so a user on the default INI gets a
 * project that states nothing and serializes exactly as it did before this
 * feature existed.
 */
namespace srecmodeseed {

/** Map SOpt::MidiRecordMode onto a plan-53 mode and store it on `project`. */
void seedInto( SProject *project );

/**
 * THE INVERSE, for the transport selector's "Use as default for new projects"
 * (QBX-170, plan 53 §5.2) -- the one control besides the Options -> Recording
 * page that writes SOpt::MidiRecordMode. A plan-53 mode in the INI's own
 * vocabulary: `takes` -> `new-take` (the spelling the INI has always had for
 * it), and `takes-split`, `overdub`, `replace` -> themselves, each of which
 * seedInto() maps straight back. Anything else -> `new-take`.
 */
QString iniSpellingFor( const QString &projectMode );

/**
 * Write iniSpellingFor( projectMode ) to SOpt::MidiRecordMode and return it.
 * Writes NOTHING ELSE: no project property, no undo step -- it is a per-user
 * preference about projects not yet created, exactly as the Options page's
 * Apply is.
 */
QString storeAsDefault( const QString &projectMode );

} // namespace srecmodeseed

#endif // _SRECORDMODESEED_H_
