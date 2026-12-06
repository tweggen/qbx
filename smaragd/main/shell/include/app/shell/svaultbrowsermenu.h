#ifndef SVAULTBROWSERMENU_H
#define SVAULTBROWSERMENU_H

#include <QStringList>

class QString;
class SMediaBrowserPanel;

// THE VAULT TRASH, IN THE MEDIA BROWSER'S VAULT VIEW (plan 59 §3.12/§3.14,
// QBX-370; shell CONTRACT inv. 88).
//
// The Vault source's rows get their context-menu items here, through the
// panel's generic provider hook (mediabrowser CONTRACT item 13), so the dock
// learns no vault verb:
//
//   an item of the vault        "Edit tags…"            a small dialog with
//                               the item's tags as a comma-separated list;
//                               OK writes parseTagList() of it through the
//                               source's setTags() (one sidecar, its note
//                               kept) and re-lists, so the row's tooltip
//                               shows the new tags (QBX-372, inv. 86)
//   an item of the vault        "Move to vault trash…"  SVaultTrashDialog::
//                               deleteItem(): the known-users warning, then
//                               trash-vault-item's move on a yes
//   the Trash folder (.trash)   "Empty trash…"          SVaultTrashDialog::
//                               emptyTrash(): its own confirmation, then
//                               empty-vault-trash's removal; greyed when the
//                               trash is empty
//   an item in the Trash        "Restore"               SVaultTrashDialog::
//                               restoreEntry(): restore-vault-item's move;
//                               a refusal is shown with its reason
//
// A vault folder and a trash date folder get nothing. Every act that changed
// the vault re-lists the dock (reload(), keeping what was expanded); a
// declined question changes nothing, the listing included. A confirmation
// takes the panel's scriptedAnswer() when a seam supplied one, else asks the
// user (and a --test-case run answers NO). The tags dialog takes the panel's
// scriptedText() as typed-then-OK, a scripted "no" as Cancel, and headless
// with neither is cancelled without opening.
namespace svaultbrowsermenu {

void install( SMediaBrowserPanel *panel );

// The tags a comma-separated list names: each trimmed, empty ones dropped,
// duplicates removed CASE-INSENSITIVELY with the first spelling KEPT (its
// case as typed), in the order typed. "Edit tags…" writes exactly these.
QStringList parseTagList( const QString &text );

}  // namespace svaultbrowsermenu

#endif // SVAULTBROWSERMENU_H
