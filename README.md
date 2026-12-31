# FileBrowser

A listbrowser.gadget subclass for AmigaOS 4 that can also show its list
as icons, like a Workbench drawer window. You add it to your program as
source. FileBrowser is an [OpenAmiga.org project](http://openamiga.org/?function=gitproject&name=FileBrowser).

In the default details mode the gadget *is* a ListBrowser: every method
goes to listbrowser.gadget, so you can replace a ListBrowser with a
FileBrowser and nothing changes. One attribute switches to the icon view:

    SetGadgetAttrs(gad, win, NULL, FILEBROWSER_ViewMode, FBVM_ICONS, TAG_DONE);

The list, the column info and your event handling stay as they are, in
both views. In the icon view each node is a cell (image or icon on top,
column texts below), with click, Shift-click, double-click, a selection
box, the mouse wheel and dragging.

Built on listbrowser.gadget, scroller.gadget and the AmigaOS interfaces
only (no C library).

Download: [FileBrowser on OS4Depot](https://os4depot.net/?function=showfile&file=development/library/gui/filebrowser.lha)
(developer release: source, Autodoc, ready-built demo).

## Layout

- `src/`            the class (`FileBrowser.c`, `FileBrowser.h`), the demo
                    (`FileBrowserDemo.c`: lists a drawer, a button switches
                    views) and its `makefile`
- `documentation/`  `FileBrowser.doc`: the Autodoc for every attribute
- `package/`        the release readme (`FileBrowser.readme`: description,
                    how to use the class, version history) and the icons
                    for the archive
- `tools/`          `make_lha.sh` (release archive), `os4depot_submit.py`,
                    `update_readme.py` (the changelog below, from the
                    readme)

## Using it

Add `src/FileBrowser.c` and `src/FileBrowser.h` to your program's build,
open the interfaces the class uses (IExec, IIntuition, IGraphics,
ILayers, IUtility, IIcon, IListBrowser), make the class with
`MakeFileBrowserClass()`, make gadgets with `NewObject(cl, NULL, ...)`
and free the class with `FreeFileBrowserClass()` when the windows are
gone. The class is private: objects are made with the class pointer, not
by name.

## Building

    cd src && make                 # FileBrowserDemo with ppc-amigaos-gcc
                                   # (make CC=gcc with an SDK that has only gcc)
    tools/make_lha.sh              # release archive -> ~/build/filebrowser/FileBrowser.lha
    tools/os4depot_submit.py       # what would go to OS4Depot; --send sends it
                                   # (Replace file form, OS4DEPOT_EMAIL set)

`make_lha.sh` cross-builds the demo in the walkero AmigaOS 4 GCC docker
image (`walkero/amigagccondocker:os4-gcc15-3.7.0`), checks that the
readme's version matches `FILEBROWSER_VERSION`/`FILEBROWSER_REVISION` in
`FileBrowser.h`, sets the Amiga protection bits with arcedit and updates
the changelog here.

## Design notes

- Details mode: every method goes to listbrowser.gadget. After OM_SET the
  class asks it to redraw (BOOPSI classes render after OM_SET only when
  they are the object's own class, so a ListBrowser would not redraw
  itself as a superclass).
- Details mode, scrolling: a ListBrowser draws its fast scroll steps only
  when it is the object's own class, so for a message that only scrolls
  the class makes it that for the one call, holding the window's layer and
  `FILEBROWSER_Lock`. Meanwhile the gadget doesn't answer `FILEBROWSER_*`
  attributes, so programs get `FILEBROWSER_Lock` once and keep it.
- Icon mode: GM_RENDER, GM_HITTEST, GM_GOACTIVE, GM_HANDLEINPUT,
  GM_HANDLESCROLL and GM_GOINACTIVE are handled by the class, and OM_GET
  answers the selection attributes (Selected, SelectedNode, NumSelected,
  RelEvent, Top, TotalNodes) itself. OM_SET still reaches the ListBrowser,
  without a GadgetInfo so it cannot draw, which keeps its state current.
  Back in details mode the labels are attached again, so the ListBrowser
  counts the selection made in icon mode.
- Cells are drawn into an offscreen bitmap (a friend of the window's,
  with one row of room above and below for partly shown rows) and copied
  in one blit, so scrolling does not flicker. Without memory for it the
  cells are drawn directly, clipped to the cell area.
- Everything icon mode draws is clipped (a layers clip region) to the
  gadget and to the inside of the window's borders. The thin gaps between
  the frame, the cells and the scroll bar are painted too, so nothing of
  the list view shows through after switching.
- The scroll bar is a scroller.gadget, as in the list view; input on it is
  passed on with the mouse position moved to the scroller's box.
- `FILEBROWSER_Lock` is a semaphore the gadget holds while it handles
  input or draws (also from input.device), so a program can free nodes
  and icons without the gadget drawing them at the same time.
- Icon mode also answers GM_HELPTEST, GM_KEYTEST and GM_QUERY itself (the
  ListBrowser would answer them from its hidden list layout), and a click
  sends OM_NOTIFY with the selection, as in details mode.
- Icons come from your `FILEBROWSER_IconHook` (a `struct DiskObject` you
  own; it may be called from input.device, so no DOS I/O in it), drawn
  with `DrawIconState()` bottom aligned like Workbench. With
  `FILEBROWSER_IconSize` larger icons are scaled down to the box, keeping
  their aspect ratio (icon.library caches the scaled imagery). Without an
  icon the node's `LBNCA_Image` is drawn.

## Changelog

<!-- changelog start: made by tools/update_readme.py from package/FileBrowser.readme -->
- **1.5** (2026-12-31):
  - Details mode now scrolls as fast as a plain ListBrowser (mouse wheel, arrow keys and scroll bar): each step drew every row before, now only the rows that come into view.
  - Going back from the icon view to details mode no longer leaves a few pixels of the icon view's scroll bar beside the column titles.
  - Get `FILEBROWSER_Lock` once, right after making the gadget, and keep the pointer: during a scroll step in details mode `GetAttr()` may not answer the `FILEBROWSER_` attributes (see the Autodoc).
- **1.4** (2026-12-11):
  - Input handling takes the window's layer before `FILEBROWSER_Lock`, the same order as a redraw from `RefreshGList()`: the two could lock each other up before.
  - A new list is attached under `FILEBROWSER_Lock` (the input handling reads it more than once).
  - Detaching the list (`LISTBROWSER_Labels` ~0) forgets the last click: a new node that got a freed node's address no longer turns a single click into a double-click.
- **1.3** (2026-12-09):
  - New `FILEBROWSER_Lock`: a semaphore the gadget holds while it handles input or draws, also from input.device. Obtain it around freeing nodes, images and icons the gadget may be drawing (see the Autodoc); before, a list freed at the wrong moment could be drawn after it was gone.
  - Going back to details mode passed the attributes in the wrong place of the OM_SET message.
  - Icon view: icons larger than their cell are kept inside it, the scroll bar sits at its real width, a disabled gadget looks ghosted, and the offscreen buffer is freed in details mode.
  - Icon view: a click sends OM_NOTIFY with the selection, as in details mode; help, key and hint questions are no longer answered from the hidden list layout.
  - A selection box keeps scrolling while the pointer rests past the top or bottom; an aborted one is erased; a double-click survives the list being attached again; a click right after the list changed no longer reads a node that isn't there; OM_UPDATE keeps its flags.
  - The hand-drawn scroll bar for a missing scroller.gadget is gone (scroller.gadget is part of the OS).
- **1.2** (2026-11-16):
  - Icon view uses a scroller.gadget for its scroll bar, so it looks and works like the one in details mode (arrows, knob, GUI settings). The class opens `gadgets/scroller.gadget`; without it the old bar is drawn.
  - Everything icon view draws is clipped to the gadget and to the inside of the window's borders: a scroll bar piece was once left on a window's status bar and border.
- **1.1** (2026-11-15):
  - Dragging a selection box past the top or bottom of the view (which scrolls it) no longer draws lines of the box outside the view. The box's corner stays inside the view while it scrolls, so the box is always seen.
  - The mouse wheel also scrolls while a selection box is dragged.
  - Icon view paints the thin gaps around the cells and the scroll bar; bits of the list view showed through there after switching views.
- **1.0** (2026-11-15): First release.
<!-- changelog end -->

## History

The project was created on OpenAmiga.org in 2009. FileBrowser was written
in November 2026 for Filer and released as 1.0, 1.1 and 1.2 from the
OpenAmiga.org Subversion repository. It moved to GitHub in November 2026
with its full commit history.

Public domain, see `LICENSE` (The Unlicense).
