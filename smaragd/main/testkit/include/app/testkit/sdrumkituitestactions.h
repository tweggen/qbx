#ifndef SDRUMKITUITESTACTIONS_H
#define SDRUMKITUITESTACTIONS_H

#include "app/actions/saction.h"

#include <QString>

// The test verbs of "Build drum kit from folder…" (QBX-351 stage 3;
// objects/sampler CONTRACT invariant 40). The flow is widgets and two modal
// answers (a folder chooser, a replace question), and a --test-case run shows
// no window, so these QUEUE the answers the modals would have given and read
// back the report dialog the flow built. The sampler editor's button is
// `sampler-editor action="drum-kit"` (ssampleruitestactions.h); the media
// browser's items are reached with `media-browser-menu` (smediatestactions.h,
// the row-menu seam), whose `answer=` stands in for the replace question.
//
// drum-kit-queue — queue the modal answers for the NEXT run of the flow:
//   folder  = "<path>"     the folder chooser's answer ("" = cancelled); the
//                          attribute ABSENT queues nothing
//   answer  = "yes" | "no" the replace question's answer
//   reset   = "1"          first forget every queued answer, the last
//                          question and the last message
//   destination = "project" | "vault" | ""
//                          a ZIP's destination question's answer (QBX-351
//                          stage 4; "" = cancelled); ABSENT queues nothing
//   vaultFolder = "<path>" the chooser takes "From the vault…" (QBX-388) and
//                          its folder dialog answers this: relative to the
//                          vault's root, or absolute ("" = cancelled); the
//                          entry's own checks run (greyed, the vault's
//                          first-use question, a pick outside the vault).
//                          ABSENT queues nothing
// Not undoable: nothing in the project changes.
class SDrumKitQueueAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "drum-kit-queue" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override;

private:
    bool    hasFolder_ = false;
    QString folder_;
    QString answer_;
    int     reset_ = 0;
    bool    hasDestination_ = false;
    QString destination_;
    bool    hasVaultFolder_ = false;
    QString vaultFolder_;
};

// assert-drum-kit-report — read what the flow showed and asked:
//   open     = "1" | "0"   a report dialog is (not) open
//   contains, absent       substrings of SDrumKitReportDialog::describe()
//   asked    = "1" | "0"   a replace question was (not) put since the reset
//   question               a substring of that question
//   message                a substring of the last outcome told the user
//   destinationAsked       the zip's file name the destination question was
//                          last put about, EXACTLY ("" = never asked: no zip,
//                          or no vault open) (QBX-351 stage 4)
//   chooser                a substring of the chooser's entries
//                          (sdrumkitui::describeChooser(): `id;label` per
//                          line, a greyed one ending " [disabled]") (QBX-388)
//   chooserAbsent          ...a substring they must NOT hold
// An element that checks nothing is REJECTED.
class SAssertDrumKitReportAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-drum-kit-report" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override;

private:
    int     open_  = -1;
    int     asked_ = -1;
    QString contains_;
    QString absent_;
    QString question_;
    QString message_;
    bool    hasDestinationAsked_ = false;
    QString destinationAsked_;
    QString chooser_;
    QString chooserAbsent_;
};

#endif
