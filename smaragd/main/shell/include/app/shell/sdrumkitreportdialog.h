#ifndef SDRUMKITREPORTDIALOG_H
#define SDRUMKITREPORTDIALOG_H

// sdrumkitreportdialog.h — what went where after "Build drum kit from
// folder…" (QBX-351 stage 3; objects/sampler CONTRACT invariant 40).
//
// The mapper's report (sdrumkitmap.cpp's grammar, kept on the program as
// drumMapReport(), the seam assert-drum-map reads) shown to the user as a
// table: key, note, sound, file, and what the user should know about the
// line. The lines a user must LOOK AT are MARKED (a bold row and its remark):
//   unclassified    the name says no drum: on a free key, move it;
//   ambiguous       the name could be two drums: on a free key, move it;
//   by-audio        the name said nothing, the SOUND chose the drum;
//   split-by-sound  a plain "hat": its decay chose closed or open;
//   overflow        a second set of one drum, on the family's next key;
//   not-one-shot    a loop or a long file: not mapped;
//   no-free-key     no key left: not mapped.
//   not-extracted   an entry of a zip the decompressor refused (QBX-351
//                   stage 4: Deflate64, encrypted, …): not mapped.
//
// One dialog at a time (a new report replaces the old one), not modal, so the
// user can play the kit with the report open. A --test-case run builds it
// and never shows it; describe() is what a gate reads.

#include <QDialog>
#include <QString>
#include <QStringList>
#include <QVector>

class QLabel;
class QTreeWidget;

class SDrumKitReportDialog : public QDialog {
    Q_OBJECT

public:
    // One row of the table, as the user reads it.
    struct Row {
        int     key = -1;        // -1: not mapped
        QString note;            // "C2", "-" when not mapped
        QString sound;           // "Kick", "Closed hat"; "-" when none
        QString file;            // relative to the folder
        QString detail;          // "layer 2/3, velocity 43-85", "round robin 1"
        QString mark;            // one of the kinds above, "" when none
        QString remark;          // what the mark means, in words
    };
    // The report's lines, parsed and put in words. Pure.
    static QVector<Row> rowsOf( const QStringList &report );
    // The headline: how many sounds on how many keys, and what needs a look.
    static QString summaryOf( const QString &folderName, const QString &where,
                              const QStringList &report );
    // WHERE THE SAMPLES WENT (QBX-371), from the report's `samples|` line: how
    // many were copied into the project and where, how many are vault
    // references, how many were already in the project. "" without the line.
    // For a ZIP (QBX-351 stage 4, an `archive|` line) instead: how many files
    // the archive brought into the project, where, and how many it could not.
    static QString samplesOf( const QStringList &report );

    // Show (replacing any open report) the report of mapping `folder` onto
    // `where` (the track's name). Parented to `parent`'s window.
    static SDrumKitReportDialog *showReport( QWidget *parent, const QString &folder,
                                             const QString &where, const QStringList &report );
    // The report dialog open now, or null.
    static SDrumKitReportDialog *current();

    // THE SEAM: one state line, then one line per row:
    //   open=1|title=<window title>|summary=<headline>|rows=<n>|marked=<n>|samples=<samplesOf>
    //   <key>|<note>|<sound>|<file>|<detail>|<mark>|<remark>
    // joined by '\n'. A field is APPENDED, never inserted.
    QString describe() const;

protected:
    void closeEvent( QCloseEvent *e ) override;

private:
    SDrumKitReportDialog( QWidget *parent, const QString &folder, const QString &where,
                          const QStringList &report );

    QString       summary_;
    QString       samples_;
    QVector<Row>  rows_;
    QLabel       *headline_ = nullptr;
    QTreeWidget  *table_    = nullptr;
    bool          closed_   = false;
};

#endif
