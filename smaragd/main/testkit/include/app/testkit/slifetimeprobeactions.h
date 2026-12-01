#ifndef _SLIFETIMEPROBEACTIONS_H_
#define _SLIFETIMEPROBEACTIONS_H_

#include "app/actions/saction.h"
#include <QString>
#include <QStringList>

/**
 * QBX-344: the test verbs that gate WHO DELETES what an applied inverse
 * returns.
 *
 * Applying an inverse hands back an action of its own -- the inverse's
 * inverse, a redo -- and whoever applied it owns that object. The undo path
 * deletes it (`SActionHistory::submit(…, true)`), a redo adopts its own
 * (`SActionUndoCommand::redo()`, QBX-276), and until QBX-344 a composite's
 * ROLLBACK applied each collected inverse and dropped the result on the floor.
 * Nothing about a leak is visible from the project, so this probe counts.
 *
 * `probe-lifetime` changes nothing in the project. Its apply returns an
 * inverse, and that inverse's apply returns a fresh `probe-lifetime` (the
 * redo), whose apply returns a fresh inverse, and so on. Every object an
 * APPLY made is counted process-wide: how many were made, and how many are
 * still alive. A probe the SCRIPT parsed is not counted, so the numbers do not
 * depend on how many probes a case declares further down.
 *
 *   fail="1"         the forward refuses (a composite's LATER child failing)
 *   failInverse="1"  the inverse it returns refuses (an undo failing part-way)
 *
 * `assert-lifetime-probe made= live=` checks the two counts. `made` keeps
 * `live` honest: a rollback that never ran also leaves nothing alive.
 *
 * Both answers are integers kept by constructors and destructors, never a
 * dereference of something possibly freed.
 */
class SProbeLifetimeAction : public SAction
{
public:
    SProbeLifetimeAction() = default;
    ~SProbeLifetimeAction() override;

    SApplyResult apply( SProject *project ) override;
    QString name() const override { return QStringLiteral( "probe-lifetime" ); }
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral( "fail" ), QStringLiteral( "failInverse" ) }; }

    // A probe an inverse's apply made (counted; see the class comment).
    static SProbeLifetimeAction *madeByApply();

    // Process-wide: objects an apply made, and those of them still alive.
    static int made();
    static int live();
    static void noteMade();
    static void noteDeleted();

private:
    bool fail_        = false;
    bool failInverse_ = false;
    bool counted_     = false;   // made by an apply, so in made()/live()
};

class SAssertLifetimeProbeAction : public SAction
{
public:
    SApplyResult apply( SProject *project ) override;
    QString name() const override { return QStringLiteral( "assert-lifetime-probe" ); }
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral( "made" ), QStringLiteral( "live" ) }; }

private:
    int made_ = -1;      // < 0 = not checked
    int live_ = -1;      // < 0 = not checked
};

#endif
