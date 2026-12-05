#ifndef _SVAULTREF_H_
#define _SVAULTREF_H_

#include <QList>
#include <QPair>
#include <QString>

#include <functional>

class QDomElement;

/**
 * A REFERENCE TO A VAULT ITEM (plan 59 V2, QBX-359; §3.6, §3.7, inv. 1/4/5/6).
 *
 *   <vaultref hash="sha256:…" size="123456" name="Kick 01.wav"
 *             hint="Drums/Analog/Kick 01.wav" vault="<vault id>"/>
 *
 * `hash` IS THE IDENTITY: SHA-256 of the file's bytes, `sha256:<64 hex>`.
 * `size` is a cheap first check. `name` and `hint` (the last path inside the
 * vault it was seen at) are for humans and for the missing report; they are
 * NEVER used to resolve (inv. 1). `vault` is informational. Attributes this
 * build does not know are kept and written back, so a reference is saved
 * verbatim whatever wrote it (inv. 5).
 *
 * WHERE IT APPEARS. As a <vaultref> child of an extern file element
 * (`<SPlainWave filename='vault:sha256:…'><vaultref …/></SPlainWave>`; the
 * `filename` spelling is what an older build keeps, as a placeholder), and as
 * a sampler layer's `src="vault:sha256:…"` in the program's own value syntax,
 * with the reference's other fields in qbx's <SSamplerProgram> element.
 *
 * RESOLUTION (§3.7, inv. 4). A reference resolves to a LOCAL path before
 * anything downstream sees it, through ONE resolver the shell installs (the
 * vault index lives there; the model, the wave and the sampler slices cannot
 * see it). Without a resolver -- no shell, a unit test -- nothing resolves.
 */
struct SVaultRef
{
    QString hash;            // "sha256:<64 lowercase hex>"
    qint64  size = -1;       // -1: not recorded
    QString name;
    QString hint;            // path inside the vault, '/'-separated
    QString vault;           // the vault id it was placed from
    // Attributes this build does not know, sorted by name, written back as is.
    QList<QPair<QString, QString>> extra;

    bool isValid() const { return isValidHash( hash ); }
    bool operator==( const SVaultRef &o ) const
    {
        return hash == o.hash && size == o.size && name == o.name && hint == o.hint
               && vault == o.vault && extra == o.extra;
    }
    bool operator!=( const SVaultRef &o ) const { return !( *this == o ); }

    // `sha256:` followed by exactly 64 lowercase hex digits.
    static bool isValidHash( const QString &hash );

    // The program value syntax: `vault:<hash>`.
    static QString srcOf( const QString &hash ) { return QStringLiteral( "vault:" ) + hash; }
    static bool    isVaultSrc( const QString &src ) { return src.startsWith( QLatin1String( "vault:" ) ); }
    // The hash a `vault:` src names, or "" (also for a malformed one).
    static QString hashOfSrc( const QString &src );

    // Reads every attribute of a <vaultref> element. False when it is not one.
    static bool fromElement( const QDomElement &e, SVaultRef *out );
    // `<vaultref hash='…' size='…' name='…' hint='…' vault='…' …/>`, the
    // known attributes in that order (each only when set), then the unknown
    // ones. Escaped for a single-quoted attribute.
    QString toXml() const;

    // For a report: `"Kick 01.wav" (hint: Drums/Kick 01.wav, sha256:…)`.
    QString label() const;
    // `hash=..|size=..|name=..|hint=..|vault=..` for the gates.
    QString describe() const;
};

namespace svaultref {

struct Resolution {
    QString   path;   // the LOCAL absolute path; "" when it did not resolve
    QString   why;    // why not (empty when it resolved)
    SVaultRef found;  // hash, size, and the vault path (hint) it was found at
};

using Resolver = std::function<Resolution( const SVaultRef &ref )>;

// The shell installs the one resolver (SVaultIndex); an empty one uninstalls.
void setResolver( Resolver r );
bool hasResolver();
// Through the installed resolver. Without one: unresolved, "no vault".
// A reference whose hash is malformed never reaches the resolver.
Resolution resolve( const SVaultRef &ref );

// THE OTHER DIRECTION (plan 59 V4, QBX-361): is the LOCAL file at `absPath`
// a vault item? Its reference -- hash (hashed now when the index has none
// yet), size, name, hint (the path inside the vault) and vault id -- when it
// is; an invalid reference when it is not (outside the vault, not indexed,
// unreadable, or no vault). A placement that walks a FOLDER (the drum mapper,
// map-drum-folder) asks this per file, so a folder inside the vault is mapped
// as `vault:<hash>` sources and never as a path into the vault (D6). The shell
// installs the one lookup beside the resolver (SVaultIndex::installResolver);
// without one nothing is a vault item.
using ItemLookup = std::function<SVaultRef( const QString &absPath )>;
void setItemLookup( ItemLookup f );
SVaultRef itemAt( const QString &absPath );

}  // namespace svaultref

#endif
