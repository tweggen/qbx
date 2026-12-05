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
namespace svaultentrybrowsermenu {

void install( SMediaBrowserPanel *panel );

}  // namespace svaultentrybrowsermenu

#endif
