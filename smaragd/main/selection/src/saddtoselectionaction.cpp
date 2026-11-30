#include "app/selection/saddtoselectionaction.h"
#include "app/selection/sremovefromselectionaction.h"
#include "app/model/sappcontext.h"
#include "app/model/sproject.h"
#include "app/model/splacements.h"
#include "app/selection/sselectionmanager.h"
#include "app/actions/sactionregistry.h"
#include "app/model/sobjectpath.h"
#include <QDomElement>

SAddToSelectionAction::SAddToSelectionAction(const QList<QList<int>> &paths)
    : paths_(paths)
{
}

SApplyResult SAddToSelectionAction::apply(SProject *project)
{
    if (!project) return {false, nullptr};

    SAppContext &app = SAppContext::get();

    // THE ROOT pathRoot_ NAMES, in all three places (QBX-334, as QBX-328 did
    // for toggle-selection; selection CONTRACT inv. 3). This validated
    // against the master and edited the ACTIVE tab's list whatever its root.
    // rootNamed() fails closed on a root nobody registered.
    if (!splacements::rootNamed(project, pathRoot_)) return {false, nullptr};

    SSelectionManager mgr;
    for (const QList<int> &path : paths_) {
        if (!mgr.isPathValid(path, project, pathRoot_)) {
            return {false, nullptr};
        }
    }

    // Apply: add paths to THAT root's selection
    app.addSelectionFromPathsFor(paths_, pathRoot_);

    // Inverse: remove these paths
    SAction *inverse = new SRemoveFromSelectionAction(paths_);
    return {true, inverse};
}

void SAddToSelectionAction::writeXml(QDomElement &elem) const
{
    QStringList pathStrs;
    for (const QList<int> &path : paths_) {
        // Qualified, as set-selection writes (QBX-245): the root readXml
        // parsed into pathRoot_ must survive the write.
        pathStrs << strackpath::qualifiedToString(pathRoot_, path);
    }
    elem.setAttribute("paths", pathStrs.join("|"));
}

bool SAddToSelectionAction::readXml(const QDomElement &elem, int /*version*/)
{
    paths_.clear();
    const QString pathsStr = elem.attribute("paths", "");
    if (pathsStr.isEmpty()) return true;

    const QStringList pathStrs = pathsStr.split("|", Qt::SkipEmptyParts);
    for (const QString &ps : pathStrs) {
        paths_ << strackpath::parseInto( pathRoot_, ps );
    }
    return true;
}

static const bool s_reg_addtoselection = (
    SActionRegistry::instance().registerType(
        QStringLiteral("add-to-selection"),
        []{ return new SAddToSelectionAction; }
    ), true
);
