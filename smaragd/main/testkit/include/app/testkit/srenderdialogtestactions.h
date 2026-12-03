#ifndef SRENDERDIALOGTESTACTIONS_H
#define SRENDERDIALOGTESTACTIONS_H

#include "app/actions/saction.h"

#include <QString>
#include <QStringList>

/**
 * `assert-render-dialog` - WHAT File > Render WOULD RENDER, read off the real
 * dialog (QBX-350).
 *
 *   <assert-render-dialog contains="extent=selection|start=8.000000|end=16.000000"/>
 *
 * Builds the REAL `SRenderDialog` for the current project OFF SCREEN and never
 * shows it (the house pattern of `assert-midi-options`: a shown dialog would
 * appear on a Windows developer's screen and could steal focus), takes the
 * dialog's own `getRenderParams()` with its defaults untouched, and matches
 * against
 *
 *   extent=<selection|project>|start=<s>|end=<s>
 *
 * with the seconds at six decimals. `selection` is the dialog's default "Time
 * selection" radio, which renders the project's STORED range when it has one
 * and the whole project when it has none (SProject::getTimeSelection). This is
 * the only headless reach of the dialog's extent, which is what a new
 * project's seeded bars 5-9 range moves.
 *
 * `contains` and `absent` are substrings of that line; at least one is
 * required. Not undoable, writes nothing.
 */
class SAssertRenderDialogAction : public SAction
{
public:
    QString name() const override
    { return QStringLiteral( "assert-render-dialog" ); }
    QStringList knownAttributes() const override;
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString contains_;
    QString absent_;
};

#endif // SRENDERDIALOGTESTACTIONS_H
