#ifndef _SPLUGINLATENCYTESTACTIONS_H_
#define _SPLUGINLATENCYTESTACTIONS_H_

#include "app/actions/saction.h"
#include <QString>

/**
 * Proposal 60 M3 (QBX-407): the two test seams of the D7 latency cache.
 *
 * `assert-plugin-latency` -- reads SPluginSlot::describeLatency(), the slot's
 * cached latency and its D7 counters, as substrings:
 *
 *   trackPath = ""   the track (any lane spelling), REQUIRED
 *   slotIndex = "0"  the slot
 *   contains  = ""   a substring the description must hold, e.g.
 *                    "cached=480|" or "|changes=1|"
 *   absent    = ""   a substring it must NOT hold
 *
 * The description is
 *   cached=N|requests=N|rereads=N|changes=N|invalidations=N|restarts=N|
 * (every field ends in "|", so "|invalidations=1|" cannot match 12; fields
 * are appended, never inserted). `cached` is the number the graph and the
 * badge read; `changes` counts REAL changes only; `invalidations` counts every
 * render-path invalidation of the slot, whatever caused it.
 *
 * `plugin-reset-storm` -- resets the slot's plugin instances `count` times,
 * as an out-of-order page does (twPluginSlotProcessor::resetInstances()), and
 * runs the slot's latency poll after EACH reset, so an iPlug2-style plugin's
 * re-report on every reset is drained `count` separate times rather than
 * coalesced into one flag. Synchronous: no timer can run inside it. It logs
 *
 *   plugin-reset-storm: N resets, R re-reports looked at, C changes,
 *   I invalidations, X restarts
 *
 * as deltas over the storm, which is what a case asserts (`assert-log`). It
 * first runs one poll on its own so a request left over from before the storm
 * is not counted in it.
 *
 *   trackPath = ""   REQUIRED
 *   slotIndex = "0"
 *   count     = "50"
 *   idleMs    = "0"  then pump events this long (the slot's poll timer runs)
 *                    and append "; idle T ms: Y restarts" -- restarts with
 *                    nothing rendering, i.e. ECHOES of our own restarts
 *                    answered; 0 unless that rule is broken
 */
class SAssertPluginLatencyAction : public SAction
{
public:
    SAssertPluginLatencyAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override { return QStringLiteral( "assert-plugin-latency" ); }
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ),
               QStringLiteral( "contains" ), QStringLiteral( "absent" ) }; }

private:
    QString trackPath_;
    int     slotIndex_ = 0;
    QString contains_;
    QString absent_;
};

/**
 * QBX-435: the Plugins page's per-user preference, through the REAL
 * SOptionsDialog built off screen (the assert-/set-mixing-options pattern).
 *
 * `assert-plugin-options contains=""` -- a substring of
 * SOptionsDialog::describePluginsPage() (`stateMarkDebounceMs=<n>`), so the
 * page SHOWS what the INI holds. REQUIRED.
 *
 * `set-plugin-options stateMarkDebounceMs="<n>"` -- sets the spin box through
 * SOptionsDialog::setPluginsControl() (a value outside its range is REFUSED
 * and nothing is pressed) and presses OK, which writes only the controls that
 * changed (servicesui inv. 15). Writes the per-user INI as set-option does.
 * Not undoable.
 */
class SAssertPluginOptionsAction : public SAction
{
public:
    SAssertPluginOptionsAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override { return QStringLiteral( "assert-plugin-options" ); }
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral( "contains" ) }; }

private:
    QString contains_;
};

class SSetPluginOptionsAction : public SAction
{
public:
    SSetPluginOptionsAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override { return QStringLiteral( "set-plugin-options" ); }
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral( "stateMarkDebounceMs" ) }; }

private:
    QString stateMarkDebounceMs_;
};

class SPluginResetStormAction : public SAction
{
public:
    SPluginResetStormAction() {}
    SApplyResult apply( SProject *project ) override;
    QString name() const override { return QStringLiteral( "plugin-reset-storm" ); }
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ),
               QStringLiteral( "count" ), QStringLiteral( "idleMs" ) }; }

private:
    QString trackPath_;
    int     slotIndex_ = 0;
    int     count_     = 50;
    int     idleMs_    = 0;
};

#endif
