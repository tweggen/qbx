#ifndef SVAULTENTRYBROWSERMENU_H
#define SVAULTENTRYBROWSERMENU_H

class SMediaBrowserPanel;

// INTO THE VAULT, FROM THE MEDIA BROWSER (plan 59 V4, QBX-361; shell CONTRACT
// inv. 87). A row context-menu provider on the panel's generic hook
// (mediabrowser CONTRACT item 13, QBX-370), so the dock learns no vault verb.
// On a LOCAL row only -- a source without NeedsFetch and without a payload of
// its own (a Vault row is a vault item already):
//
//   a file row                   "Add to vault…"     svaultentryui::
//                                                    addFileToVault()
//   a folder row, or a .zip row  "Import into vault…" svaultentryui::
//                                                    importIntoVault()
//
// Both ask the user (the vault first, when there is none) and submit the verb
// a script runs (add-to-vault, import-into-vault).
//
// AND A DROP (QBX-373, mediabrowser CONTRACT item 14): a .zip dropped from
// OUTSIDE the product onto the dock while it shows the VAULT source is
// "Import into vault…" of that zip, the same question and the same verb (the
// author's decision of 2026-12-06: the destination follows where the user
// imports to). Every zip of the drop, in order; any other file in it is left
// alone, and a drop holding no zip is not taken. On any other source the
// dock takes no drop: dropping into the local disk's listing has no meaning.
namespace svaultentrybrowsermenu {

void install( SMediaBrowserPanel *panel );

}  // namespace svaultentrybrowsermenu

#endif
