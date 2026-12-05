#ifndef SDRUMKITUITESTACTIONS_H
#define SDRUMKITUITESTACTIONS_H

#include "app/actions/saction.h"

#include <QString>

// The test verbs of "Build drum kit from folder…" (QBX-351 stage 3;
// objects/sampler CONTRACT invariant 40). The flow is widgets and two modal
// answers (a folder chooser, a replace question), and a --test-case run shows
// no window, so these QUEUE the answers the modals would have given, drive the
// media browser's row menu through the panel's own builder, and read back the
// report dialog the flow built. The sampler editor's button is
// `sampler-editor action="drum-kit"` (ssampleruitestactions.h).
//
// drum-kit-queue — queue the modal answers for the NEXT run of the flow:
//   folder  = "<path>"     the folder chooser's answer ("" = cancelled); the
//                          attribute ABSENT queues nothing
//   answer  = "yes" | "no" the replace question's answer
//   reset   = "1"          first forget every queued answer, the last
//                          question and the last message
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
};

// assert-drum-kit-report — read what the flow showed and asked:
//   open     = "1" | "0"   a report dialog is (not) open
//   contains, absent       substrings of SDrumKitReportDialog::describe()
//   asked    = "1" | "0"   a replace question was (not) put since the reset
//   question               a substring of that question
//   message                a substring of the last outcome told the user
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
};

// media-browser-menu — the media browser's ROW MENU, as a right-click opens
// it (QBX-351 stage 3): the row named `name` (depth-first, the first of that
// name), its menu built by the panel's own builder (every contributor), no
// popup. Then, with `item`, trigger the item of that id ("drum-kit/new": a
// submenu's id, '/', the item's id); a GREYED item is refused, as a menu
// refuses it. `expect` = "1" (default) | "0": what opening (and triggering)
// must return. Not undoable itself: what an item submits is.
class SMediaBrowserMenuAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "media-browser-menu" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override;

private:
    QString row_;
    QString item_;
    int     expect_ = 1;
};

// assert-media-browser-menu — the row menu as a user sees it, one item a line
// (SMediaBrowserPanel::describeRowMenu: `id:enabled:label`, a submenu's items
// as `submenu/id`). `name` opens the row's menu first (as media-browser-menu
// does, nothing triggered); without it the menu open now is read.
//   contains, absent   substrings; at least one is required
class SAssertMediaBrowserMenuAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-media-browser-menu" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override;

private:
    QString row_;
    QString contains_;
    QString absent_;
};

#endif
