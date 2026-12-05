#ifndef SVAULTENTRYTESTACTIONS_H
#define SVAULTENTRYTESTACTIONS_H

#include "app/actions/saction.h"

#include <QString>
#include <QStringList>

// write-test-zip — a GENERATED zip archive for the vault-import gates (plan 59
// V4, QBX-361; the author's rule: no third-party samples, the zip is made in
// the test). Every file below `from` (relative to the test output dir;
// sorted, hidden files included) becomes one entry named `prefix` + its path
// below `from`, through app/testkit/stestzip.h:
//
//   path       the archive to write (relative: below the test output dir)
//   from       the folder whose files become the entries (write-test-sample
//              makes them)
//   prefix     = ""  prepended to every entry name (e.g. "My Kit/")
//   deflate    = "1" compress the entries with Deflate ("0": stored)
//   deflate64  = ""  `;`-separated entry names (below `from`) whose headers
//                    CLAIM Deflate64 (method 9), the bytes stored as they are
//   encrypted  = ""  ...whose headers carry the "encrypted" flag
//
// A test seam that writes files: not undoable, never in a project.
class SWriteTestZipAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "write-test-zip" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override;

private:
    QString path_;
    QString from_;
    QString prefix_;
    bool    deflate_ = true;
    QString deflate64_;
    QString encrypted_;
};

#endif
