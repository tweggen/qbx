#ifndef _SAUTOFADESEED_H_
#define _SAUTOFADESEED_H_

class SProject;

/**
 * Seed a BRAND-NEW project's playback auto-fade from the user's INI
 * (plan 53 P5, decision D3a (a); QBX-192).
 *
 * WHY IT LIVES IN shell, beside `srecmodeseed::seedInto` and for exactly its
 * reason (see srecordmodeseed.h, which states it at length): the seed READS
 * the INI, `SOpt::AutoFadeMs`, and `SSettings` -- the reader -- is in shell,
 * while `model` may not see any app layer (tools/check_layering.py). Before
 * QBX-192 the seed was a literal and so lived in `model` as
 * `sautofade::seedInto`; it moved here the moment it had an INI key behind it.
 * Everything ELSE about the auto-fade (`msOf`, `framesOf`, the per-edge
 * policy, the seamless test, `reapplyAll`) stays in `model/sautofade.h`,
 * because both of its consumers, `objects/track` and `objects/cut`, need it
 * and neither may see shell.
 *
 * CALL IT ONLY FOR A FRESH PROJECT, NEVER AFTER fileOpen(): the record-mode
 * seed's rule, for the same reason. fileOpen's `new SProject()` is the empty
 * shell the loader fills and the property load MERGES over what is already
 * there, so a seed written on that path would survive for every file that
 * LACKS the key -- every project saved before plan 53 -- and each of them
 * would render differently than it does today. (Since QBX-169 a seed written
 * BEFORE the load is wiped by the load's reset to defaults(), and
 * auto_fade_seed.qxa gates that by render; a seed AFTER the load would still
 * survive.)
 *
 * Unlike the record-mode seed it ALWAYS writes the property, as the literal
 * seed always did: the read default (`SProjectProps::autoFadeMsDefault()`) is
 * 0 and the seed's default is 3 ms, so "equal to the default, write nothing"
 * would change what a new project sounds like. A user who set 0 gets a project
 * that states 0, which reads exactly as one that states nothing.
 *
 * `auto_fade_seed.qxa` is the gate: it sets the key through the Options page,
 * builds a fresh project through close-project, and asserts the RENDER shows
 * that length -- the only thing that would catch this seed still reading a
 * literal.
 */
namespace sautofadeseed {

/** The value `seedInto` would write, in milliseconds: `SOpt::AutoFadeMs`,
 *  clamped to the Options control's 0..100, and `SOpt::def` for a key that is
 *  absent or not a number. */
double seedMs();

/** Store `seedMs()` on `project` as `SProjectProps::AutoFadeMs`. */
void seedInto( SProject *project );

} // namespace sautofadeseed

#endif // _SAUTOFADESEED_H_
