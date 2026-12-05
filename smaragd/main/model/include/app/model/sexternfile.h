
#ifndef _SEXTERN_FILE_H_
#define _SEXTERN_FILE_H_

#include "app/model/sobject.h"
#include "app/model/svaultref.h"

class SProject;

/**
 * Interface for extern file objects. They act as interfaces betwee the file system
 * and the actual code.
 *
 * Thread affinity: MIXED (depends on implementation)
 * Implementations (SPlainWave, etc.) may be accessed from multiple threads:
 * - UI thread: for preview rendering, serialization, property access
 * - Audio thread: for sample data playback via getRootComponent()
 *
 * NOTE: Subclasses must ensure thread-safe access to shared resources like file handles.
 */
class SExternFile
    : public SObject
{
    Q_OBJECT
public:
    SExternFile( SProject *project );
    virtual ~SExternFile() {}

    virtual QString getFileName() const = 0;

    /**
     * Point this object at a DIFFERENT PATH HOLDING THE SAME BYTES — what
     * "Collect external media" does when it copies a sample into the project's
     * own folder. Only the reference moves: the resident sample data, its
     * content hash and every sidecar keyed on that hash stay exactly as they
     * are, because a copy is not a different sample.
     *
     * Callers go through SProject::relocateExternFile(), which also rekeys the
     * project's by-path dictionary — calling this directly leaves the project
     * indexing the object under its old name.
     *
     * Returns false by default: a subclass that cannot be re-pointed simply
     * does not participate, and the collect pass reports it as skipped rather
     * than silently doing nothing.
     */
    virtual bool relocateTo( const QString & ) { return false; }

    /**
     * THE VAULT REFERENCE this file was placed by (plan 59 V2, QBX-359), or
     * an invalid one for a file referenced by path. When valid, the file is
     * SAVED as the reference -- never as the local path it resolved to, which
     * is outside the project (D6) -- and getFileName() is that local path (or,
     * for a missing placeholder, `vault:<hash>`). Set by the loader after it
     * resolved the reference, and by add-sample when it places a vault item.
     */
    const SVaultRef &vaultRef() const { return vaultRef_; }
    void setVaultRef( const SVaultRef &ref ) { vaultRef_ = ref; }

    /**
     * RE-LINK A MISSING PLACEHOLDER, LIVE (QBX-368): this object stops being
     * a placeholder and reads `localPath`, a file "Find missing" found by its
     * HASH. The object keeps its identity -- every clip on it stays where it
     * is -- and its dependents are told (SObject::notifyDependentsRebound),
     * so they rebuild over the new source without a reload. Callers go
     * through SProject::relinkMissingExternFile(), which rekeys the project's
     * dictionary. Returns "" when re-linked, else why not; by default a
     * subclass does not participate.
     */
    virtual QString relinkMissingTo( const QString &localPath )
    {
        (void) localPath;
        return QStringLiteral( "this kind of file cannot be re-linked" );
    }

private:
    SVaultRef vaultRef_;
};

#endif
