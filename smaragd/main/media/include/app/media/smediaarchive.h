// app/media/smediaarchive.h — THE ONE DECOMPRESSOR (plan 59 V4, QBX-361).
//
// The author's decision of 2026-12-05: zip import uses miniz (MIT, vendored in
// smaragd/third_party/miniz with its licence), Deflate64 and encrypted entries
// are REFUSED with a reason, and the DESTINATION FOLLOWS WHERE THE USER
// IMPORTS TO -- into the vault it is a new vault folder named after the
// archive (`import-into-vault`, the shell), into a project it is the project's
// own folder (QBX-351 stage 4, the drum mapper's zip input). Both call THIS,
// with the destination they chose; nothing here knows of a vault or a project.
//
// It lives in app/media (app_core) because both callers reach it: the shell
// directly, objects/sampler through its declared `media` edge
// (tools/check_layering.py). miniz is an implementation detail of the .cpp:
// no miniz type crosses this header.
//
// WHAT AN EXTRACTION DOES, entry by entry, in the archive's order:
//   - a FILE entry is decompressed into a hidden temporary file beside its
//     destination, its CRC checked (miniz), and then placed by the media
//     browser's copy rules, smediadrop::materialiseIntoDir: the name sanitised
//     for this file system, "name (2).ext" on a clash, NEVER an overwrite, and
//     the same bytes already there reused (counted `reused`). The temporary is
//     removed whatever happens;
//   - its folders (the entry's path inside the archive) are recreated below
//     `destDir`, each one sanitised;
//   - REFUSED, with the reason, the rest of the archive still extracted:
//     an encrypted entry (traditional or strong encryption, or AES, method
//     99), a Deflate64 entry (method 9), any method but stored (0) and
//     deflate (8), a symbolic link, a path that would leave `destDir` (`..`,
//     a drive letter: "zip slip"), an entry larger than the space left on the
//     destination's volume, and an entry that fails to decompress (a CRC
//     mismatch, a truncated archive);
//   - SKIPPED, counted with the reason: folder entries (their folders are made
//     when a file needs them), and hidden or system entries -- any path
//     component starting with '.', and macOS's `__MACOSX/` resource forks.
//
// The archive is read through QFile (so a Windows path outside the ANSI code
// page opens), never with miniz's own stdio.
//
// Synchronous, on the calling thread; constructs no QObject but QFile /
// QSaveFile-family objects, so a caller on a raw std::thread must not use it
// (see twqtfree.h). No widget, ever (media CONTRACT).

#ifndef SMEDIAARCHIVE_H
#define SMEDIAARCHIVE_H

#include <QString>
#include <QStringList>

namespace smediaarchive {

// Whether `path` names a zip archive, by its suffix (`.zip`, any case).
bool isZipPath( const QString &path );

struct Result {
    // False: the archive itself could not be read (missing, not a zip, a
    // damaged central directory); `error` says why and nothing was written.
    bool        opened = false;
    QString     error;
    QStringList written;   // the absolute path each extracted file landed at
    int         reused = 0;   // ...of which this many were already there, byte for byte
    QStringList refused;   // "<entry>: <why>"
    QStringList skipped;   // "<entry>: <why>"
    // `files=<n> refused=<n> skipped=<n> reused=<n>`, the log line's tail.
    QString line() const;
};

// Extracts every file entry of the zip at `zipPath` below `destDir` (created
// when missing), as described above.
Result extractZip( const QString &zipPath, const QString &destDir );

// The reason a central-directory entry with these fields is refused, or ""
// when it is extractable. Exposed for media_archive_test; extractZip() asks
// exactly this.
QString refusalFor( int method, int bitFlag, bool minizEncrypted, quint32 externalAttr,
                    bool madeByUnix );

}   // namespace smediaarchive

#endif   // SMEDIAARCHIVE_H
