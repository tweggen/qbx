#include "app/selection/stoggleselectionaction.h"
#include "app/model/sappcontext.h"
#include "app/model/sproject.h"
#include "app/model/splacements.h"
#include "app/selection/sselectionmanager.h"
#include "app/actions/sactionregistry.h"
#include "app/model/sobjectpath.h"
#include <QDomElement>

SToggleSelectionAction::SToggleSelectionAction(const QList<QList<int>> &paths)
    : paths_(paths)
{
}

SApplyResult SToggleSelectionAction::apply(SProject *project)
{
    if (!project) return {false, nullptr};

    SAppContext &app = SAppContext::get();

    // THE ROOT pathRoot_ NAMES, in all three places (QBX-328; selection
    // CONTRACT inv. 3). This validated against the master and toggled in the
    // ACTIVE tab's list whatever its root, so a toggle over "Drums:1,0" run
    // from the master tab toggled the master's own 1,0. rootNamed() fails
    // closed on a root nobody registered, as set-selection's guard does.
    if (!splacements::rootNamed(project, pathRoot_)) return {false, nullptr};

    SSelectionManager mgr;
    for (const QList<int> &path : paths_) {
        if (!mgr.isPathValid(path, project, pathRoot_)) {
            return {false, nullptr};
        }
    }

    // Apply: toggle each path in THAT root's list
    app.toggleSelectionFromPathsFor(paths_, pathRoot_);

    // Inverse: toggle the same paths again (self-inverse)
    SAction *inverse = new SToggleSelectionAction(paths_);
    return {true, inverse};
}

void SToggleSelectionAction::writeXml(QDomElement &elem) const
{
    QStringList pathStrs;
    for (const QList<int> &path : paths_) {
        // Qualified, as set-selection writes (QBX-245): the root readXml
        // parsed into pathRoot_ must survive the write.
        pathStrs << strackpath::qualifiedToString(pathRoot_, path);
    }
    elem.setAttribute("paths", pathStrs.join("|"));
}

bool SToggleSelectionAction::readXml(const QDomElement &elem, int /*version*/)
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

static const bool s_reg_toggleselection = (
    SActionRegistry::instance().registerType(
        QStringLiteral("toggle-selection"),
        []{ return new SToggleSelectionAction; }
    ), true
);
