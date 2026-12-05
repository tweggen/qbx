#ifndef SVAULTBROWSERMENU_H
#define SVAULTBROWSERMENU_H

class SMediaBrowserPanel;

// THE VAULT TRASH, IN THE MEDIA BROWSER'S VAULT VIEW (plan 59 §3.12/§3.14,
// QBX-370; shell CONTRACT inv. 88).
//
// The Vault source's rows get their context-menu items here, through the
// panel's generic provider hook (mediabrowser CONTRACT item 13), so the dock
// learns no vault verb:
//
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
// user (and a --test-case run answers NO).
namespace svaultbrowsermenu {

void install( SMediaBrowserPanel *panel );

}  // namespace svaultbrowsermenu

#endif // SVAULTBROWSERMENU_H
