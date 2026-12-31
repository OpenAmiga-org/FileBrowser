/*
** File:        FileBrowser.h
** Description: FileBrowser gadget class: a listbrowser.gadget subclass that
**              adds an icon (cell) view mode. In the default details mode it
**              is the listbrowser, unchanged.
**
** OpenAmiga.org
** This file is part of the OpenAmiga "FileBrowser" project.
**
** For more information look at:
** http://openamiga.org/?function=gitproject&name=FileBrowser
**
** Public domain: see LICENSE in the release archive.
**
** Change history:
**  2026-11-14 orgin, created
**  2026-11-14 orgin, FILEBROWSER_IconSize
**  2026-11-14 orgin, FILEBROWSER_IconSize sets a fixed image box
**  2026-11-15 orgin, 1.0: FILEBROWSER_VERSION/REVISION, public domain
**  2026-11-15 orgin, 1.1
**  2026-11-16 orgin, 1.2: scroller.gadget in icon mode, drawing clipped
**  2026-12-09 orgin, 1.3: FILEBROWSER_Lock, ghosted look, OM_NOTIFY, fixes
**  2026-12-11 orgin, 1.4: lock order, a detach forgets the last click
**  2026-12-31 orgin, 1.5: fast scrolling in details mode
*/

#ifndef FILEBROWSER_H
#define FILEBROWSER_H

#include <intuition/classes.h>

/* The release this header belongs to (1.5) */
#define FILEBROWSER_VERSION  1
#define FILEBROWSER_REVISION 5

#define FILEBROWSER_Dummy        (TAG_USER + 0x46420000) /* 'FB' */

/* (uint32, ISG) FBVM_DETAILS (default, plain listbrowser) or FBVM_ICONS */
#define FILEBROWSER_ViewMode     (FILEBROWSER_Dummy + 1)

/* (uint32, ISG) Cell width in characters of the font in icon mode (default 14).
   Longer texts are cropped as "Long str..." */
#define FILEBROWSER_CellChars    (FILEBROWSER_Dummy + 2)

/* (uint32, ISG) Bit mask of list columns that are not shown in icon mode
   (bit n = column n). Default 0: every column is shown. */
#define FILEBROWSER_HiddenColumns (FILEBROWSER_Dummy + 3)

/* (int32, ISG) Pen used to fill the background in icon mode. Default -1: the
   background pen of the first node (custom pens) or BACKGROUNDPEN. */
#define FILEBROWSER_BackgroundPen (FILEBROWSER_Dummy + 4)

/* (struct Hook *, ISG) Icon mode: hook returning a full size icon for a node,
   drawn at its original size instead of the node's LBNCA_Image. Called as
   CallHookPkt(hook, gadget, node) and must return a struct DiskObject * that
   stays valid (owned by the application) or NULL to use the node's image.
   It may be called from input.device: no DOS I/O in the hook. */
#define FILEBROWSER_IconHook     (FILEBROWSER_Dummy + 5)

/* (uint32, ISG) Icon mode: size in pixels of the image box of every cell.
   Icons from FILEBROWSER_IconHook that are larger are drawn scaled down,
   keeping their aspect ratio; smaller ones are drawn at their original size,
   bottom aligned. The cells keep their size while icons load or change.
   Default 0: no fixed box, every icon at its original size and the box as
   large as the largest one shown. */
#define FILEBROWSER_IconSize     (FILEBROWSER_Dummy + 6)

/* (struct SignalSemaphore *, G) Held by the gadget while it handles input
   or renders (also from input.device). The application obtains it around
   freeing what the gadget may be drawing (nodes, icons from
   FILEBROWSER_IconHook) and calls nothing else while it holds it: no
   gadget, layer or Intuition calls. Detach the list (LISTBROWSER_Labels ~0)
   before freeing it, outside the semaphore. The gadget takes the window's
   layer before the semaphore. A detach forgets the last click, so a
   double-click never spans rows that were freed in between (1.4).
   Get it once, right after making the gadget, and keep it: while the gadget
   scrolls in details mode GetAttr() may not answer it (1.5). */
#define FILEBROWSER_Lock         (FILEBROWSER_Dummy + 7)

enum
{
 FBVM_DETAILS = 0,
 FBVM_ICONS   = 1
};

/*
** Create/free the class. It is private: create objects with
** NewObject(cl, NULL, ...) using the class pointer that
** MakeFileBrowserClass() returns. Every LISTBROWSER_* attribute works as
** with listbrowser.gadget.
*/
struct IClass *MakeFileBrowserClass(void);
void FreeFileBrowserClass(struct IClass *cl);

#endif /* FILEBROWSER_H */
