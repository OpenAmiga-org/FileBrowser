/*
** File:        FileBrowser.c
** Description: FileBrowser gadget class, a subclass of listbrowser.gadget
**              with an icon (cell) view mode.
**
** OpenAmiga.org
** This file is part of the OpenAmiga "FileBrowser" project.
**
** For more information look at:
** http://openamiga.org/?function=gitproject&name=FileBrowser
**
** Public domain: see LICENSE in the release archive.
**
**  FBVM_DETAILS (default): every method goes to listbrowser.gadget, so the
**  gadget looks and behaves exactly like a ListBrowser.
**
**  FBVM_ICONS: each list node is drawn as a cell (image on top, one line per
**  text column below), cells flow left to right like text and the view
**  scrolls vertically. Rendering, hit testing and input are handled here; the
**  attributes an application reads or sets on a ListBrowser (Labels,
**  Selected, SelectedNode, NumSelected, RelEvent, Top, MakeVisible,
**  Position, MultiSelect, PersistSelect) keep working, so switching modes
**  needs no other changes in the application. OM_SET/OM_UPDATE still reach
**  the listbrowser in icon mode (with no GadgetInfo, so it can't draw), which
**  keeps its state current for switching back.
**
**  The class uses the global interface pointers of the application:
**  IExec, IIntuition, IGraphics, ILayers, IUtility, IIcon and IListBrowser
**  must be open before MakeFileBrowserClass() is called.
**
** Change history:
**  2026-11-14 orgin, created
**  2026-11-14 orgin, FILEBROWSER_IconSize
**  2026-11-14 orgin, FILEBROWSER_IconSize sets a fixed image box
**  2026-11-15 orgin, the selection box follows the pointer below the last row
**  2026-11-15 orgin, 1.0 (public domain)
**  2026-11-15 orgin, 1.1: the lasso is drawn only inside the view (scrolling
**             with the wheel while dragging one left lines outside it); the
**             wheel keeps the scroll position in range and moves the
**             lasso's corner with the pointer, also while the gadget is
**             active (IECLASS_MOUSEWHEEL in GM_HANDLEINPUT); the corner
**             stays inside the view while it scrolls past the top or bottom;
**             icon mode paints the gaps around the cells and the scroll bar
**             (the list view showed through there)
**  2026-11-16 orgin, 1.2: icon mode uses scroller.gadget for its scroll bar,
**             like the list view (own bar only if the class can't be
**             opened); everything icon mode draws is clipped to the gadget
**             and to the inside of the window's borders
**  2026-12-09 orgin, 1.3: FILEBROWSER_Lock (a semaphore held while the
**             gadget handles input or renders, so the application can free
**             nodes and icons safely); back to details mode with proper
**             OM_SET messages; icons clamped to their cell; the scroller
**             placed by its real width; a disabled gadget looks ghosted;
**             OM_NOTIFY with the selection on release; GM_HELPTEST,
**             GM_KEYTEST and GM_QUERY (hint) not answered from the list
**             layout in icon mode; the lasso scrolls on while the pointer
**             rests past the edge; a double-click survives the list being
**             attached again; an aborted lasso is erased; no stale node
**             on a click; OM_UPDATE's flags kept; the offscreen buffer is
**             freed in details mode; the hand-drawn fallback scroll bar is
**             gone (scroller.gadget is required)
**  2026-12-11 orgin, 1.4: input handling takes the window's layer before
**             the semaphore (the same order as a render from RefreshGList:
**             no deadlock); a new list is attached under the semaphore; a
**             detached list forgets the last click (a new row at a freed
**             row's address no longer counts as its double-click)
**  2026-12-31 orgin, 1.5: scrolling in details mode is as fast as in a plain
**             listbrowser again: it draws its own scroll steps (FastScroll);
**             going back to details mode leaves no bits of the icon view
**             beside the column titles (EraseBox)
*/

#include <exec/types.h>
#include <intuition/classes.h>
#include <intuition/gadgetclass.h>
#include <intuition/imageclass.h>
#include <intuition/gui.h>
#include <intuition/cghooks.h>
#include <intuition/screens.h>
#include <graphics/gfxmacros.h>
#include <graphics/regions.h>
#include <workbench/icon.h>
#include <gadgets/listbrowser.h>
#include <gadgets/scroller.h>

#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/layers.h>
#include <proto/utility.h>
#include <proto/icon.h>
#include <proto/listbrowser.h>

#include "FileBrowser.h"

#define FB_MAXCOLS   16
#define FB_PAD        3   /* space around cell contents */
#define FB_SBWIDTH   16   /* own scroll bar in icon mode, without scroller.gadget */
#define FB_SBMAX  30000   /* scroller.gadget values are WORDs */
#define FB_MAXIMAGE 256   /* taller images are clipped */

struct FBData
{
 uint32 mode;
 struct List *labels;
 uint32 cellChars;
 uint32 hiddenColumns;
 int32  bgPen;
 struct Hook *iconHook;
 uint32 iconSize;                 /* FILEBROWSER_IconSize, 0 = original size */
 BOOL   multiSelect;
 BOOL   persistSelect;

 /* icon mode layout, recalculated before each render */
 struct IBox box, area, sb;
 int32  slotW, cellW, cellH, lineH, imgH;
 int32  cols, rows, total, contentH, topY;
 int32  textCols[FB_MAXCOLS], numTextCols;

 /* icon mode selection / events */
 int32  relEvent;
 int32  selIndex;
 struct Node *selNode;
 struct Node *lastClickNode;
 uint32 lastSecs, lastMics;
 BOOL   moved, collapseOnRelease;
 Object *scroller;                /* scroller.gadget in icon mode (NULL: own bar) */
 BOOL   sbChild;                  /* the scroller is the active part */
 int32  sbUnit;                   /* pixels per scroller unit */
 int32  sbW;                      /* the scroller's width, 0 = not asked yet */
 BOOL   lasso, lassoAdd;          /* rubber band selection from empty space */
 struct BitMap *buf;              /* offscreen buffer for the cell area */
 int32  bufW, bufH;
 int32  lx0, ly0, lx1, ly1;       /* lasso corners, content coordinates */
 struct SignalSemaphore lock;     /* FILEBROWSER_Lock: held while handling input and rendering (1.3) */
};

static struct Library *ScrollerClassBase; /* keeps the scroller.gadget class loaded */

/****************************************************************************/
/* helpers                                                                  */
/****************************************************************************/

/*
** Limit drawing in rp to the rectangle (and to what was allowed before).
**
** Returns the clip region to give to PopClip(), which puts the old one back.
*/
static struct Region *PushClip(struct RastPort *rp, struct Rectangle *r, struct Region **old)
{
 struct Region *region;
 struct Layer *layer = rp->Layer;
 *old = NULL;
 if(layer == NULL || r->MaxX < r->MinX || r->MaxY < r->MinY) return NULL;
 if((region = IGraphics->NewRegion()) == NULL) return NULL;
 IGraphics->OrRectRegion(region, r);
 *old = ILayers->InstallClipRegion(layer, NULL);
 if(*old) IGraphics->AndRegionRegion(*old, region);
 ILayers->InstallClipRegion(layer, region);
 return region;
}

static void PopClip(struct RastPort *rp, struct Region *region, struct Region *old)
{
 if(region == NULL) return;
 ILayers->InstallClipRegion(rp->Layer, old);
 IGraphics->DisposeRegion(region);
}

/*
** The gadget's box inside the window's borders: icon mode never draws
** outside it.
*/
static void GadgetClip(struct FBData *d, struct GadgetInfo *gi, struct Rectangle *r)
{
 struct Window *win = gi ? gi->gi_Window : NULL;
 r->MinX = d->box.Left;
 r->MinY = d->box.Top;
 r->MaxX = d->box.Left + d->box.Width - 1;
 r->MaxY = d->box.Top + d->box.Height - 1;
 if(win && !(win->Flags & WFLG_GIMMEZEROZERO))
 {
  if(r->MinX < win->BorderLeft) r->MinX = win->BorderLeft;
  if(r->MinY < win->BorderTop) r->MinY = win->BorderTop;
  if(r->MaxX > win->Width - win->BorderRight - 1) r->MaxX = win->Width - win->BorderRight - 1;
  if(r->MaxY > win->Height - win->BorderBottom - 1) r->MaxY = win->Height - win->BorderBottom - 1;
 }
}

/*
** Give the gadget's box the window's background again (1.5). Back in details
** mode the listbrowser doesn't paint the gap between its column titles and
** its scroll bar: bits of the icon view's scroll bar stayed there.
**
** The background can be a pattern (GUI settings), which layout.gadget draws:
** the window's layer doesn't know it, so EraseRect() alone gives a plain one.
** It is the gadget's GA_BackFill, or else the one of windows.
*/
static void EraseBox(Class *cl, struct FBData *d, Object *o, struct GadgetInfo *gi, struct RastPort *rp)
{
 struct Gadget *g = (struct Gadget *)o;
 struct Rectangle r;
 struct Hook *hook = NULL, *winhook = NULL;

 d->box.Left = g->LeftEdge;
 d->box.Top = g->TopEdge;
 d->box.Width = g->Width;
 d->box.Height = g->Height;
 GadgetClip(d, gi, &r);
 if(r.MaxX < r.MinX || r.MaxY < r.MinY) return;

 IIntuition->IDoSuperMethod(cl, o, OM_GET, GA_BackFill, &hook);
 if(hook == NULL && gi->gi_DrInfo)
 {
  hook = winhook = IIntuition->ObtainIBackFill(gi->gi_DrInfo, BT_WINDOWBG, IDS_NORMAL, 0);
 }
 if(hook)
 {
  ILayers->DoHookClipRects(hook, rp, &r);
  if(winhook) IIntuition->ReleaseIBackFill(winhook);
 }
 else
 {
  IGraphics->EraseRect(rp, r.MinX, r.MinY, r.MaxX, r.MaxY);
 }
}

/*
** Node at position index (0 = first) of list.
**
** Returns NULL if the list is shorter.
*/
static struct Node *NodeAt(struct List *list, int32 index)
{
 struct Node *n;
 int32 i = 0;
 if(list==NULL || index<0) return NULL;
 for(n = list->lh_Head; n->ln_Succ; n = n->ln_Succ, i++)
 {
  if(i==index) return n;
 }
 return NULL;
}

/*
** Number of nodes in list. NULL or ~0 lists count as empty.
*/
static int32 CountNodes(struct List *list)
{
 struct Node *n;
 int32 i = 0;
 if(list==NULL) return 0;
 for(n = list->lh_Head; n->ln_Succ; n = n->ln_Succ) i++;
 return i;
}

/*
** TRUE if the listbrowser node is selected.
*/
static BOOL IsSelected(struct Node *node)
{
 uint32 sel = 0;
 IListBrowser->GetListBrowserNodeAttrs(node, LBNA_Selected, &sel, TAG_DONE);
 return sel ? TRUE : FALSE;
}

/*
** Select or deselect a listbrowser node (no redraw).
*/
static void SetSelected(struct Node *node, BOOL sel)
{
 IListBrowser->SetListBrowserNodeAttrs(node, LBNA_Selected, sel, TAG_DONE);
}

/*
** Deselect every node of the gadget's list (no redraw).
*/
static void SelectNone(struct FBData *d)
{
 struct Node *n;
 if(d->labels==NULL) return;
 for(n = d->labels->lh_Head; n->ln_Succ; n = n->ln_Succ)
 {
  if(IsSelected(n)) SetSelected(n, FALSE);
 }
}

/*
** Number of selected nodes in the gadget's list.
*/
static int32 CountSelected(struct FBData *d)
{
 struct Node *n;
 int32 cnt = 0;
 if(d->labels==NULL) return 0;
 for(n = d->labels->lh_Head; n->ln_Succ; n = n->ln_Succ)
 {
  if(IsSelected(n)) cnt++;
 }
 return cnt;
}

/*
** Image of a node: the first column that has one, or NULL.
*/
static struct Image *NodeImage(struct Node *node)
{
 uint32 numcols = 0, c;
 Object *image = NULL;
 IListBrowser->GetListBrowserNodeAttrs(node, LBNA_NumColumns, &numcols, TAG_DONE);
 for(c = 0; c < numcols && c < FB_MAXCOLS; c++)
 {
  image = NULL;
  IListBrowser->GetListBrowserNodeAttrs(node, LBNA_Column, c, LBNCA_Image, &image, TAG_DONE);
  if(image) return (struct Image *)image;
 }
 return NULL;
}

/*
** Full size icon for a node from the application's
** FILEBROWSER_IconHook, or NULL when there is no hook or no icon.
**
** The icon is owned by the application.
*/
static struct DiskObject *NodeIcon(struct FBData *d, Object *o, struct Node *node)
{
 if(d->iconHook == NULL) return NULL;
 return (struct DiskObject *)IUtility->CallHookPkt(d->iconHook, o, node);
}

/*
** Size of what is drawn for a node: its icon (at original size, or scaled
** down to fit FILEBROWSER_IconSize), else its image. Returns 0x0 for a node
** with neither.
**
** Returns TRUE if the icon must be drawn scaled to w x h.
*/
static BOOL NodeVisualSize(struct FBData *d, Object *o, struct RastPort *rp, struct Node *node, int32 *w, int32 *h)
{
 struct DiskObject *dobj = NodeIcon(d, o, node);
 *w = *h = 0;
 if(dobj)
 {
  struct Rectangle r;
  if(IIcon->GetIconRectangle(rp, dobj, NULL, &r, ICONDRAWA_Borderless, TRUE, TAG_DONE))
  {
   int32 max = (int32)d->iconSize;

   *w = r.MaxX - r.MinX + 1;
   *h = r.MaxY - r.MinY + 1;
   /* larger icons are scaled down, keeping the aspect ratio; smaller ones
      are never scaled up */
   if(max > 0 && (*w > max || *h > max))
   {
    if(*w >= *h)
    {
     *h = *h * max / *w;
     *w = max;
    }
    else
    {
     *w = *w * max / *h;
     *h = max;
    }
    if(*w < 1) *w = 1;
    if(*h < 1) *h = 1;
    return TRUE;
   }
   return FALSE;
  }
 }
 {
  struct Image *image = NodeImage(node);
  if(image)
  {
   *w = image->Width;
   *h = image->Height;
  }
 }
 return FALSE;
}

/****************************************************************************/
/* layout                                                                   */
/****************************************************************************/

/* how far one wheel click scrolls: half a cell, at least 8 pixels */
static int32 WheelStep(struct FBData *d)
{
 return d->cellH / 2 > 8 ? d->cellH / 2 : 8;
}

/*
** Recalculate the icon mode layout from the gadget box, font and list:
** cell size, columns, rows, scroll bar and the visible text columns.
**
** Must be called before rendering or hit testing in icon mode.
*/
static void Layout(struct FBData *d, Object *o, struct GadgetInfo *gi, struct RastPort *rp)
{
 struct Gadget *g = (struct Gadget *)o;
 struct TextFont *font = rp->Font;
 struct Node *n;
 int32 avg, areaH, maxTop;
 uint32 numcols = 0, c;

 d->box.Left = g->LeftEdge;
 d->box.Top = g->TopEdge;
 d->box.Width = g->Width;
 d->box.Height = g->Height;

 /* the system scroller's own width, as in the list view */
 if(d->scroller && d->sbW == 0 && gi)
 {
  struct gpDomain gpd;
  gpd.MethodID = GM_DOMAIN;
  gpd.gpd_GInfo = gi;
  gpd.gpd_RPort = rp;
  gpd.gpd_Which = GDOMAIN_NOMINAL;
  gpd.gpd_Domain.Left = gpd.gpd_Domain.Top = gpd.gpd_Domain.Width = gpd.gpd_Domain.Height = 0;
  gpd.gpd_Attrs = NULL;
  IIntuition->IDoMethodA(d->scroller, (Msg)&gpd);
  d->sbW = gpd.gpd_Domain.Width > 4 && gpd.gpd_Domain.Width < 64 ? gpd.gpd_Domain.Width : FB_SBWIDTH;
 }
 d->sb.Width = d->scroller && d->sbW ? d->sbW : FB_SBWIDTH;
 d->sb.Height = d->box.Height - 4;
 d->sb.Left = d->box.Left + d->box.Width - 2 - d->sb.Width; /* the width it has, not the fallback (1.3) */
 d->sb.Top = d->box.Top + 2;

 d->area.Left = d->box.Left + 2;
 d->area.Top = d->box.Top + 2;
 d->area.Width = d->sb.Left - d->area.Left - 1;
 d->area.Height = d->box.Height - 4;
 if(d->area.Width < 1) d->area.Width = 1;
 if(d->area.Height < 1) d->area.Height = 1;

 d->lineH = font->tf_YSize + 1;
 avg = IGraphics->TextLength(rp, "abcdefghijklmnopqrstuvwxyz", 26) / 26;
 if(avg < 1) avg = font->tf_XSize ? font->tf_XSize : 8;
 d->cellW = avg * d->cellChars + 2 * FB_PAD;

 /* text columns (from the first node) and the tallest image */
 d->numTextCols = 0;
 d->imgH = 0;
 d->total = 0;
 if(d->labels)
 {
  n = d->labels->lh_Head;
  if(n->ln_Succ)
  {
   IListBrowser->GetListBrowserNodeAttrs(n, LBNA_NumColumns, &numcols, TAG_DONE);
   for(c = 0; c < numcols && c < FB_MAXCOLS; c++)
   {
    STRPTR text = NULL;
    IListBrowser->GetListBrowserNodeAttrs(n, LBNA_Column, c, LBNCA_Text, &text, TAG_DONE);
    if(text != NULL && !(d->hiddenColumns & (1UL << c)))
    {
     d->textCols[d->numTextCols++] = c;
    }
   }
  }
  if(d->iconSize > 0)
  {
   /* fixed image box: the cells keep their size while icons load or change */
   d->imgH = d->iconSize;
   if(d->iconSize + 2 * FB_PAD > (uint32)d->cellW) d->cellW = d->iconSize + 2 * FB_PAD;
   d->total = CountNodes(d->labels);
  }
  else
  {
   /* image box from the largest image or icon shown */
   for(n = d->labels->lh_Head; n->ln_Succ; n = n->ln_Succ)
   {
    int32 w, h;
    NodeVisualSize(d, o, rp, n, &w, &h);
    if(h > d->imgH) d->imgH = h;
    if(w + 2 * FB_PAD > d->cellW) d->cellW = w + 2 * FB_PAD; /* wide icons widen all cells */
    d->total++;
   }
  }
 }
 if(d->imgH > FB_MAXIMAGE) d->imgH = FB_MAXIMAGE;

 d->cellH = 2 * FB_PAD + d->imgH + (d->imgH ? FB_PAD : 0) + d->numTextCols * d->lineH;

 d->cols = d->area.Width / d->cellW;
 if(d->cols < 1) d->cols = 1;
 d->slotW = d->area.Width / d->cols;
 d->rows = (d->total + d->cols - 1) / d->cols;
 d->contentH = d->rows * d->cellH;

 areaH = d->area.Height;
 maxTop = d->contentH - areaH;
 if(maxTop < 0) maxTop = 0;
 if(d->topY > maxTop) d->topY = maxTop;
 if(d->topY < 0) d->topY = 0;

 if(d->scroller && !d->sbChild) /* while it is used it keeps its own position */
 {
  int32 delta;
  d->sbUnit = d->contentH / FB_SBMAX + 1;
  delta = WheelStep(d) / d->sbUnit;
  IIntuition->SetAttrs(d->scroller,
   GA_Left, d->sb.Left, GA_Top, d->sb.Top, GA_Width, d->sb.Width, GA_Height, d->sb.Height,
   SCROLLER_Total, d->contentH / d->sbUnit,
   SCROLLER_Visible, areaH / d->sbUnit,
   SCROLLER_Top, d->topY / d->sbUnit,
   SCROLLER_ArrowDelta, delta > 0 ? delta : 1,
   TAG_DONE);
 }
}

/*
** Take the scroll position from the scroller (while it is used).
**
** Returns TRUE if it changed.
*/
static BOOL TopFromScroller(struct FBData *d)
{
 uint32 top = 0, total = 0, visible = 0;
 int32 maxTop = d->contentH - d->area.Height, y;
 if(d->scroller == NULL) return FALSE;
 IIntuition->GetAttrs(d->scroller, SCROLLER_Top, &top, SCROLLER_Total, &total, SCROLLER_Visible, &visible, TAG_DONE);
 if(maxTop < 0) maxTop = 0;
 y = (int32)top * d->sbUnit;
 if(top + visible >= total || y > maxTop) y = maxTop; /* the last unit reaches the exact bottom */
 if(y < 0) y = 0;
 if(y == d->topY) return FALSE;
 d->topY = y;
 return TRUE;
}

/*
** Highest valid scroll position (in pixels) of the icon view.
*/
static int32 MaxTop(struct FBData *d)
{
 int32 m = d->contentH - d->area.Height;
 return m < 0 ? 0 : m;
}

/* the scroll position inside 0 .. MaxTop() (1.3) */
static void ClampTop(struct FBData *d)
{
 if(d->topY > MaxTop(d)) d->topY = MaxTop(d);
 if(d->topY < 0) d->topY = 0;
}



/*
** Box of cell index in content coordinates (not scrolled).
*/
static void CellBox(struct FBData *d, int32 index, struct IBox *b)
{
 int32 col = index % d->cols, row = index / d->cols;
 b->Left = d->area.Left + col * d->slotW + (d->slotW - d->cellW) / 2;
 b->Top = d->area.Top + row * d->cellH - d->topY;
 b->Width = d->cellW;
 b->Height = d->cellH;
}

/*
** Cell index at gadget relative position x/y, or -1 for empty space.
*/
static int32 IndexAt(struct FBData *d, int32 x, int32 y)
{
 int32 col, row, index;
 struct IBox b;
 if(x < d->area.Left || x >= d->area.Left + d->area.Width ||
    y < d->area.Top || y >= d->area.Top + d->area.Height) return -1;
 col = (x - d->area.Left) / d->slotW;
 row = (y - d->area.Top + d->topY) / d->cellH;
 if(col >= d->cols) return -1;
 index = row * d->cols + col;
 if(index < 0 || index >= d->total) return -1;
 CellBox(d, index, &b);
 if(x < b.Left || x >= b.Left + b.Width) return -1;
 return index;
}

/*
** Scroll the icon view so that cell index is fully visible.
*/
static void MakeVisible(struct FBData *d, int32 index)
{
 int32 y;
 if(index < 0 || d->cols < 1) return;
 y = (index / d->cols) * d->cellH;
 if(y < d->topY) d->topY = y;
 else if(y + d->cellH > d->topY + d->area.Height) d->topY = y + d->cellH - d->area.Height;
 ClampTop(d);
}

/****************************************************************************/
/* rendering                                                                */
/****************************************************************************/

/*
** Draw text at left/top, cropped to width pixels as "Long str...".
*/
static void DrawText(struct RastPort *rp, CONST_STRPTR text, int32 left, int32 top, int32 width)
{
 struct TextExtent te;
 int32 len = IUtility->Strlen(text), fit, w;
 char buf[256];

 if(len == 0) return;
 if(len > 250) len = 250;
 w = IGraphics->TextLength(rp, text, len);
 if(w > width)
 {
  int32 dots = IGraphics->TextLength(rp, "...", 3);
  fit = IGraphics->TextFit(rp, text, len, &te, NULL, 1, width > dots ? width - dots : 0, 32767);
  IExec->CopyMem(text, buf, fit);
  IExec->CopyMem("...", buf + fit, 3);
  len = fit + 3;
  text = buf;
  w = IGraphics->TextLength(rp, text, len);
 }
 IGraphics->Move(rp, left + (width - w) / 2, top + rp->Font->tf_Baseline);
 IGraphics->Text(rp, text, len);
}

/*
** Draw a raised or recessed bevel around box b.
*/
static void Bevel(struct RastPort *rp, struct DrawInfo *dri, struct IBox *b, BOOL recessed)
{
 uint16 tl = dri->dri_Pens[recessed ? SHADOWPEN : SHINEPEN];
 uint16 br = dri->dri_Pens[recessed ? SHINEPEN : SHADOWPEN];
 int32 x0 = b->Left, y0 = b->Top, x1 = b->Left + b->Width - 1, y1 = b->Top + b->Height - 1;
 IGraphics->SetAPen(rp, tl);
 IGraphics->Move(rp, x0, y1); IGraphics->Draw(rp, x0, y0); IGraphics->Draw(rp, x1, y0);
 IGraphics->SetAPen(rp, br);
 IGraphics->Move(rp, x1, y0 + 1); IGraphics->Draw(rp, x1, y1); IGraphics->Draw(rp, x0 + 1, y1);
}

/*
** Draw the icon mode scroll bar: scroller.gadget, which is part of the OS;
** while it is being used it draws itself. (The hand-drawn fallback bar for
** a missing scroller.gadget is gone, 1.3.)
*/
static void RenderScrollBar(struct FBData *d, struct GadgetInfo *gi, struct RastPort *rp)
{
 if(d->scroller && !d->sbChild)
 {
  IIntuition->IDoMethod(d->scroller, GM_RENDER, gi, rp, GREDRAW_REDRAW);
 }
}

/*
** Fill (x0,y0)-(x1,y1) with the background and draw the visible cells,
** shifted by (-ox,-oy) from window coordinates.
**
** Used for both the offscreen buffer and the direct (unbuffered) path.
*/
static void DrawCells(struct FBData *d, Object *o, struct DrawInfo *dri, struct RastPort *rp, uint16 bg,
                      int32 ox, int32 oy, int32 x0, int32 y0, int32 x1, int32 y1)
{
 struct Node *n;
 int32 index, first, last;

 IGraphics->SetDrMd(rp, JAM1);
 IGraphics->SetAPen(rp, bg);
 IGraphics->RectFill(rp, x0, y0, x1, y1);

 first = (d->topY / d->cellH) * d->cols;
 last = ((d->topY + d->area.Height) / d->cellH + 1) * d->cols - 1;

 for(index = 0, n = d->labels ? d->labels->lh_Head : NULL; n && n->ln_Succ && index <= last; n = n->ln_Succ, index++)
 {
  struct IBox b;
  struct Image *image;
  BOOL sel;
  uint32 flags = 0;
  int32 y, i;

  if(index < first) continue;

  CellBox(d, index, &b);
  b.Left -= ox;
  b.Top -= oy;
  sel = IsSelected(n);
  IListBrowser->GetListBrowserNodeAttrs(n, LBNA_Flags, &flags, TAG_DONE);

  if(sel)
  {
   IGraphics->SetAPen(rp, dri->dri_Pens[FILLPEN]);
   IGraphics->RectFill(rp, b.Left, b.Top, b.Left + b.Width - 1, b.Top + b.Height - 1);
  }

  y = b.Top + FB_PAD;
  {
   struct DiskObject *dobj = NodeIcon(d, o, n);
   int32 w, h;
   BOOL scaled = NodeVisualSize(d, o, rp, n, &w, &h);
   {
    /* never larger than the cell's image box: drawn into the offscreen
       buffer (a rastport without clipping), anything bigger would be
       drawn outside its bitmap (1.3) */
    int32 maxw = b.Width - 2 * FB_PAD, maxh = d->imgH;
    if(dobj && w > 0 && maxw > 0 && maxh > 0 && (w > maxw || h > maxh))
    {
     if(w * maxh > h * maxw) { h = h * maxw / w; w = maxw; }
     else { w = w * maxh / h; h = maxh; }
     if(w < 1) w = 1;
     if(h < 1) h = 1;
     scaled = TRUE;
    }
   }
   if(dobj && w > 0)
   {
    /* with its own alpha; bottom aligned like Workbench. icon.library
       caches the scaled imagery in the icon. */
    IIcon->DrawIconState(rp, dobj, NULL, b.Left + (b.Width - w) / 2, y + d->imgH - h,
                         sel ? IDS_SELECTED : IDS_NORMAL,
                         ICONDRAWA_Borderless, TRUE, ICONDRAWA_EraseBackground, FALSE,
                         scaled ? ICONDRAWA_Width : TAG_IGNORE, w,
                         scaled ? ICONDRAWA_Height : TAG_IGNORE, h,
                         TAG_DONE);
   }
   else if((image = NodeImage(n)) && image->Width <= b.Width && image->Height <= d->imgH) /* fits the cell (1.3) */
   {
    /* bottom aligned like the icons, so nothing moves when an icon replaces it */
    IIntuition->DrawImageState(rp, image, b.Left + (b.Width - image->Width) / 2,
                               y + d->imgH - image->Height, sel ? IDS_SELECTED : IDS_NORMAL, dri);
   }
  }
  if(d->imgH) y += d->imgH + FB_PAD;

  for(i = 0; i < d->numTextCols; i++)
  {
   STRPTR text = NULL;
   uint32 fg = 0;
   IListBrowser->GetListBrowserNodeAttrs(n, LBNA_Column, d->textCols[i], LBNCA_Text, &text, LBNCA_FGPen, &fg, TAG_DONE);
   if(text && text[0])
   {
    if(sel) IGraphics->SetAPen(rp, dri->dri_Pens[FILLTEXTPEN]);
    else IGraphics->SetAPen(rp, (flags & LBFLG_CUSTOMPENS) ? fg : dri->dri_Pens[TEXTPEN]);
    DrawText(rp, text, b.Left + FB_PAD, y, b.Width - 2 * FB_PAD);
   }
   y += d->lineH;
  }
 }
}

/*
** Make sure the offscreen buffer is at least w x h pixels, a friend
** of the rastport's bitmap.
**
** Returns FALSE if it could not be allocated (render unbuffered then).
*/
static BOOL EnsureBuffer(struct FBData *d, struct RastPort *rp, int32 w, int32 h)
{
 if(d->buf && d->bufW >= w && d->bufH >= h) return TRUE;
 if(d->buf)
 {
  IGraphics->FreeBitMap(d->buf);
  d->buf = NULL;
 }
 /* round up so resizing a window doesn't reallocate on every step */
 d->bufW = (w + 63) & ~63;
 d->bufH = (h + 63) & ~63;
 d->buf = IGraphics->AllocBitMap(d->bufW, d->bufH, IGraphics->GetBitMapAttr(rp->BitMap, BMA_DEPTH),
                                 BMF_MINPLANES, rp->BitMap);
 return d->buf != NULL;
}

/*
** Fill the pixels between the outer bevel, the cell area and the scroll
** bar, which nothing else in icon mode draws: without this the list view's
** frame and scroller showed through there after switching views.
*/
static void FillGaps(struct FBData *d, struct RastPort *rp, uint16 bg)
{
 int32 x0 = d->box.Left + 1, y0 = d->box.Top + 1;
 int32 x1 = d->box.Left + d->box.Width - 2, y1 = d->box.Top + d->box.Height - 2;
 int32 areaR = d->area.Left + d->area.Width;   /* first column right of the cells */
 int32 sbR = d->sb.Left + d->sb.Width;          /* first column right of the scroll bar */
 if(x1 < x0 || y1 < y0) return;
 IGraphics->SetAPen(rp, bg);
 IGraphics->RectFill(rp, x0, y0, x1, y0);                        /* top */
 IGraphics->RectFill(rp, x0, y1, x1, y1);                        /* bottom */
 IGraphics->RectFill(rp, x0, y0, x0, y1);                        /* left */
 if(areaR <= d->sb.Left - 1) IGraphics->RectFill(rp, areaR, y0, d->sb.Left - 1, y1); /* cells | bar */
 if(sbR <= x1) IGraphics->RectFill(rp, sbR, y0, x1, y1);         /* right of the bar */
}

/*
** Render the icon view: cells into the offscreen buffer, then blitted
** to the window in one go so scrolling does not flicker. Falls back to
** drawing directly into a clip region without a buffer.
*/
static void RenderIcons(struct FBData *d, Object *o, struct GadgetInfo *gi, struct RastPort *rp)
{
 struct DrawInfo *dri = gi ? gi->gi_DrInfo : NULL;
 uint16 bg;
 int32 bufH;

 struct Rectangle clip;
 struct Region *region, *old;

 if(dri == NULL) return;

 Layout(d, o, gi, rp);

 /* nothing is drawn outside the gadget or over the window's border */
 GadgetClip(d, gi, &clip);
 region = PushClip(rp, &clip, &old);

 /* background pen: given, or the first node's custom background */
 bg = dri->dri_Pens[BACKGROUNDPEN];
 if(d->bgPen >= 0)
 {
  bg = d->bgPen;
 }
 else if(d->labels && d->labels->lh_Head->ln_Succ)
 {
  uint32 flags = 0, pen = 0;
  IListBrowser->GetListBrowserNodeAttrs(d->labels->lh_Head, LBNA_Flags, &flags, LBNA_Column, 0, LBNCA_BGPen, &pen, TAG_DONE);
  if(flags & LBFLG_CUSTOMPENS) bg = pen;
 }

 /* outer bevel like a listbrowser frame, and the pixels between it, the
    cells and the scroll bar */
 Bevel(rp, dri, &d->box, TRUE);
 FillGaps(d, rp, bg);

 /* Double buffered: draw the cells offscreen and copy them in one blit, so
    scrolling doesn't flicker. The buffer has one cell height of room above
    and below the visible area for partly visible rows. */
 bufH = d->area.Height + 2 * d->cellH;
 if(EnsureBuffer(d, rp, d->area.Width, bufH))
 {
  struct RastPort brp;
  IGraphics->InitRastPort(&brp);
  brp.BitMap = d->buf;
  IGraphics->SetFont(&brp, rp->Font);
  DrawCells(d, o, dri, &brp, bg, d->area.Left, d->area.Top - d->cellH, 0, 0, d->area.Width - 1, bufH - 1);
  IGraphics->BltBitMapRastPort(d->buf, 0, d->cellH, rp, d->area.Left, d->area.Top,
                               d->area.Width, d->area.Height, 0xC0);
 }
 else
 {
  /* no memory for a buffer: draw directly, clipped to the cell area */
  struct Rectangle r;
  struct Region *cregion, *cold;
  r.MinX = d->area.Left;
  r.MinY = d->area.Top;
  r.MaxX = d->area.Left + d->area.Width - 1;
  r.MaxY = d->area.Top + d->area.Height - 1;
  cregion = PushClip(rp, &r, &cold);
  DrawCells(d, o, dri, rp, bg, 0, 0, d->area.Left, d->area.Top,
            d->area.Left + d->area.Width - 1, d->area.Top + d->area.Height - 1);
  PopClip(rp, cregion, cold);
 }

 RenderScrollBar(d, gi, rp);

 /* disabled: the usual ghosting pattern over everything (1.3) */
 if(((struct Gadget *)o)->Flags & GFLG_DISABLED)
 {
  static uint16 ghost[] = { 0x2222, 0x8888 };
  SetAfPt(rp, ghost, 1);
  IGraphics->SetDrMd(rp, JAM1);
  IGraphics->SetAPen(rp, dri->dri_Pens[SHADOWPEN]);
  IGraphics->RectFill(rp, d->box.Left, d->box.Top, d->box.Left + d->box.Width - 1, d->box.Top + d->box.Height - 1);
  SetAfPt(rp, NULL, 0);
 }
 PopClip(rp, region, old);
}

/*
** Redraw the icon view through the GadgetInfo (from input handling),
** including the lasso rectangle while one is active.
*/
static void Redraw(struct FBData *d, Object *o, struct GadgetInfo *gi)
{
 struct RastPort *rp;
 if(gi == NULL) return;
 if((rp = IIntuition->ObtainGIRPort(gi)))
 {
  RenderIcons(d, o, gi, rp);
  if(d->lasso && gi->gi_DrInfo)
  {
   struct Rectangle clip;
   struct Region *region, *old;
   int32 x0 = d->lx0 < d->lx1 ? d->lx0 : d->lx1, x1 = d->lx0 < d->lx1 ? d->lx1 : d->lx0;
   int32 y0 = (d->ly0 < d->ly1 ? d->ly0 : d->ly1) - d->topY + d->area.Top;
   int32 y1 = (d->ly0 < d->ly1 ? d->ly1 : d->ly0) - d->topY + d->area.Top;
   int32 top = d->area.Top, bottom = d->area.Top + d->area.Height - 1;
   /* only the part inside the view: an edge scrolled out of it is not
      drawn, the sides end at the view's border */
   if(y1 >= top && y0 <= bottom)
   {
    BOOL topEdge = y0 >= top, bottomEdge = y1 <= bottom;
    if(y0 < top) y0 = top;
    if(y1 > bottom) y1 = bottom;
    GadgetClip(d, gi, &clip);
    region = PushClip(rp, &clip, &old);
    IGraphics->SetAPen(rp, gi->gi_DrInfo->dri_Pens[TEXTPEN]);
    if(topEdge) { IGraphics->Move(rp, x0, y0); IGraphics->Draw(rp, x1, y0); }
    if(bottomEdge) { IGraphics->Move(rp, x0, y1); IGraphics->Draw(rp, x1, y1); }
    IGraphics->Move(rp, x0, y0); IGraphics->Draw(rp, x0, y1);
    IGraphics->Move(rp, x1, y0); IGraphics->Draw(rp, x1, y1);
    PopClip(rp, region, old);
   }
  }
  IIntuition->ReleaseGIRPort(rp);
 }
}

/****************************************************************************/
/* attributes                                                               */
/****************************************************************************/

/*
** Handle the attributes shared by both modes.
**
** modeChanged is set to TRUE if FILEBROWSER_ViewMode changed.
** Returns TRUE if the icon view must be redrawn.
*/
static BOOL SetAttrs(struct FBData *d, struct TagItem *tags, BOOL *modeChanged)
{
 struct TagItem *tstate = tags, *tag;
 BOOL redraw = FALSE;
 BOOL iconMode = d->mode == FBVM_ICONS;

 while((tag = IUtility->NextTagItem(&tstate)))
 {
  switch(tag->ti_Tag)
  {
   case FILEBROWSER_ViewMode:
    if(tag->ti_Data != d->mode)
    {
     d->mode = tag->ti_Data == FBVM_ICONS ? FBVM_ICONS : FBVM_DETAILS;
     if(modeChanged) *modeChanged = TRUE;
     redraw = TRUE;
    }
    break;
   case FILEBROWSER_CellChars:
    d->cellChars = tag->ti_Data < 4 ? 4 : tag->ti_Data;
    redraw = TRUE;
    break;
   case FILEBROWSER_HiddenColumns:
    d->hiddenColumns = tag->ti_Data;
    redraw = TRUE;
    break;
   case FILEBROWSER_BackgroundPen:
    d->bgPen = (int32)tag->ti_Data;
    redraw = TRUE;
    break;
   case FILEBROWSER_IconHook:
    d->iconHook = (struct Hook *)tag->ti_Data;
    redraw = TRUE;
    break;
   case FILEBROWSER_IconSize:
    d->iconSize = tag->ti_Data;
    redraw = TRUE;
    break;
   case LISTBROWSER_Labels:
    /* under the lock: input handling reads d->labels more than once (1.4) */
    IExec->ObtainSemaphore(&d->lock);
    d->labels = (tag->ti_Data == (uint32)~0) ? NULL : (struct List *)tag->ti_Data;
    d->selIndex = -1;
    d->selNode = NULL;
    /* a detach (~0) means the rows may be freed: a new row can get the
       same address, so the last click is forgotten (1.4). The same rows
       attached again (a thumbnail came in): a double-click across it
       still counts; a row that is gone doesn't (1.3) */
    if(d->labels == NULL)
    {
     d->lastClickNode = NULL;
    }
    if(d->lastClickNode != NULL)
    {
     struct Node *n = NULL;
     if(d->labels != NULL)
     {
      for(n = d->labels->lh_Head; n->ln_Succ != NULL && n != d->lastClickNode; n = n->ln_Succ);
      if(n->ln_Succ == NULL) n = NULL;
     }
     d->lastClickNode = n;
    }
    IExec->ReleaseSemaphore(&d->lock);
    redraw = TRUE;
    break;
   case LISTBROWSER_MultiSelect:
    d->multiSelect = tag->ti_Data ? TRUE : FALSE;
    break;
   case GA_Disabled:
    redraw = TRUE; /* the ghosted look comes and goes (1.3) */
    break;
   case LISTBROWSER_PersistSelect:
    d->persistSelect = tag->ti_Data ? TRUE : FALSE;
    break;
   case LISTBROWSER_Selected:
    if(iconMode)
    {
     int32 idx = (int32)tag->ti_Data;
     struct Node *n = NodeAt(d->labels, idx);
     if(!d->multiSelect || idx < 0) SelectNone(d);
     if(n) SetSelected(n, TRUE);
     d->selIndex = n ? idx : -1;
     d->selNode = n;
     redraw = TRUE;
    }
    break;
   case LISTBROWSER_MakeVisible:
    if(iconMode)
    {
     MakeVisible(d, (int32)tag->ti_Data);
     redraw = TRUE;
    }
    break;
   case LISTBROWSER_Top:
    if(iconMode && d->cols > 0)
    {
     d->topY = ((int32)tag->ti_Data / d->cols) * d->cellH;
     redraw = TRUE;
    }
    break;
   case LISTBROWSER_Position:
    if(iconMode)
    {
     switch(tag->ti_Data)
     {
      case LBP_TOP:      d->topY = 0; break;
      case LBP_BOTTOM:   d->topY = 0x7fffffff / 2; break;
      case LBP_LINEUP:   d->topY -= d->cellH; break;
      case LBP_LINEDOWN: d->topY += d->cellH; break;
      case LBP_PAGEUP:   d->topY -= d->area.Height; break;
      case LBP_PAGEDOWN: d->topY += d->area.Height; break;
      default: break;
     }
     redraw = TRUE; /* Layout() clamps topY */
    }
    break;
   default:
    break;
  }
 }
 return redraw;
}

/****************************************************************************/
/* input (icon mode)                                                        */
/****************************************************************************/

/*
** Select the cells inside the lasso rectangle. Cells outside it are
** deselected unless the lasso was started with Shift (adds to the
** selection).
*/
static void LassoSelect(struct FBData *d)
{
 struct Node *n;
 int32 i = 0;
 int32 x0 = d->lx0 < d->lx1 ? d->lx0 : d->lx1, x1 = d->lx0 < d->lx1 ? d->lx1 : d->lx0;
 int32 y0 = d->ly0 < d->ly1 ? d->ly0 : d->ly1, y1 = d->ly0 < d->ly1 ? d->ly1 : d->ly0;
 if(d->labels == NULL) return;
 for(n = d->labels->lh_Head; n->ln_Succ; n = n->ln_Succ, i++)
 {
  struct IBox b;
  int32 cy;
  BOOL inside;
  CellBox(d, i, &b);
  cy = b.Top - d->area.Top + d->topY; /* content coordinates */
  inside = !(b.Left + b.Width <= x0 || b.Left > x1 || cy + b.Height <= y0 || cy > y1);
  if(inside && !IsSelected(n)) SetSelected(n, TRUE);
  else if(!inside && !d->lassoAdd && IsSelected(n)) SetSelected(n, FALSE);
 }
}

/*
** Pass GM_GOACTIVE / GM_HANDLEINPUT on to the scroller, with the pointer
** relative to the scroller's box, and follow its scroll position.
**
** Returns the GMR_* result for Intuition: the scroller's own release is not
** reported as a click in the view (no GMR_VERIFY).
*/
static uint32 ScrollerInput(struct FBData *d, Object *o, struct gpInput *gpi)
{
 struct gpInput copy = *gpi;
 uint32 r;
 copy.gpi_Mouse.X = gpi->gpi_Mouse.X - (d->sb.Left - d->box.Left);
 copy.gpi_Mouse.Y = gpi->gpi_Mouse.Y - (d->sb.Top - d->box.Top);
 r = IIntuition->IDoMethodA(d->scroller, (Msg)&copy);
 if(TopFromScroller(d)) Redraw(d, o, gpi->gpi_GInfo);
 if((r & (GMR_NOREUSE | GMR_REUSE)) == 0) return GMR_MEACTIVE; /* GMR_MEACTIVE is 0 */
 return r & ~GMR_VERIFY;
}

/*
** GM_GOACTIVE in icon mode: click on a cell (select, double-click,
** Shift toggles), the scroll bar, or empty space (starts a lasso).
**
** Returns the GMR_* result for Intuition.
*/
static uint32 GoActive(Class *cl, Object *o, struct gpInput *gpi)
{
 struct FBData *d = INST_DATA(cl, o);
 struct InputEvent *ie = gpi->gpi_IEvent;
 int32 x, y, idx;

 if(ie == NULL) return GMR_NOREUSE;

 /* like the listbrowser: GFLG_SELECTED while active (an application's drag & drop
    handler clears it when a drag starts) */
 ((struct Gadget *)o)->Flags |= GFLG_SELECTED;

 x = d->box.Left + gpi->gpi_Mouse.X;
 y = d->box.Top + gpi->gpi_Mouse.Y;

 d->moved = FALSE;
 d->collapseOnRelease = FALSE;

 /* scroll bar */
 if(x >= d->sb.Left && x < d->sb.Left + d->sb.Width && y >= d->sb.Top && y < d->sb.Top + d->sb.Height)
 {
  if(d->scroller)
  {
   uint32 r;
   d->sbChild = TRUE;
   r = ScrollerInput(d, o, gpi);
   if(r != GMR_MEACTIVE)
   {
    struct gpGoInactive gpgi = { GM_GOINACTIVE, gpi->gpi_GInfo, FALSE };
    IIntuition->IDoMethodA(d->scroller, (Msg)&gpgi);
    d->sbChild = FALSE;
    /* not active after all: no GM_GOINACTIVE follows to clear it (1.3) */
    ((struct Gadget *)o)->Flags &= ~GFLG_SELECTED;
   }
   return r;
  }
  ((struct Gadget *)o)->Flags &= ~GFLG_SELECTED;
  return GMR_NOREUSE; /* no scroller.gadget: nothing to use here */
 }

 idx = IndexAt(d, x, y);
 if(idx < 0)
 {
  /* click on empty space: deselect, like the listbrowser; dragging from
     here draws a selection rectangle (Workbench-like) */
  BOOL shift = (ie->ie_Qualifier & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT)) ? TRUE : FALSE;
  if(!d->persistSelect && !shift)
  {
   SelectNone(d);
  }
  if(d->multiSelect && x >= d->area.Left && x < d->area.Left + d->area.Width)
  {
   d->lasso = TRUE;
   d->lassoAdd = shift || d->persistSelect;
   d->lx0 = d->lx1 = x;
   d->ly0 = d->ly1 = y - d->area.Top + d->topY;
  }
  d->selIndex = -1;
  d->selNode = NULL;
  d->relEvent = LBRE_NORMAL;
  d->lastClickNode = NULL;
  Redraw(d, o, gpi->gpi_GInfo);
  return GMR_MEACTIVE;
 }
 else
 {
  struct Node *node = NodeAt(d->labels, idx);
  BOOL shift, dbl;
  if(node == NULL)
  {
   /* the layout is older than the list (labels changed, not drawn yet):
      the click hits nothing (1.3) */
   ((struct Gadget *)o)->Flags &= ~GFLG_SELECTED;
   return GMR_NOREUSE;
  }
  shift = (ie->ie_Qualifier & (IEQUALIFIER_LSHIFT | IEQUALIFIER_RSHIFT)) ? TRUE : FALSE;
  dbl = (node == d->lastClickNode) &&
             IIntuition->DoubleClick(d->lastSecs, d->lastMics, ie->ie_TimeStamp.Seconds, ie->ie_TimeStamp.Microseconds);

  if(dbl)
  {
   SetSelected(node, TRUE);
   d->relEvent = LBRE_DOUBLECLICK;
   d->lastClickNode = NULL;
  }
  else
  {
   if(!d->multiSelect)
   {
    SelectNone(d);
    SetSelected(node, TRUE);
   }
   else if(d->persistSelect || shift)
   {
    SetSelected(node, !IsSelected(node));
   }
   else if(IsSelected(node) && CountSelected(d) > 1)
   {
    /* Workbench-like: keep a multi selection so it can be dragged;
       a plain click narrows it to this node on release */
    d->collapseOnRelease = TRUE;
   }
   else
   {
    SelectNone(d);
    SetSelected(node, TRUE);
   }
   d->relEvent = LBRE_NORMAL;
   d->lastClickNode = node;
   d->lastSecs = ie->ie_TimeStamp.Seconds;
   d->lastMics = ie->ie_TimeStamp.Microseconds;
  }

  d->selIndex = idx;
  d->selNode = node;
  /* dragging from a cell is the application's drag & drop, not a selection */
  Redraw(d, o, gpi->gpi_GInfo);
  return GMR_MEACTIVE;
 }
}

/*
** Move the lasso's free corner to the pointer (window coordinates x, y),
** keeping the scroll position valid, and select the cells inside.
*/
static void LassoToPointer(struct FBData *d, int32 x, int32 y)
{
 int32 ny;
 ClampTop(d);
 /* the corner stays inside the view (it scrolls while the pointer is
    past the top or bottom), so the box is always seen */
 if(x < d->area.Left) x = d->area.Left;
 if(x >= d->area.Left + d->area.Width) x = d->area.Left + d->area.Width - 1;
 if(y < d->area.Top) y = d->area.Top;
 if(y >= d->area.Top + d->area.Height) y = d->area.Top + d->area.Height - 1;
 ny = y - d->area.Top + d->topY;
 if(ny < 0) ny = 0;
 /* the box follows the pointer down to the bottom of the view, also
    in the empty space below the last row of cells */
 {
  int32 bottom = d->topY + d->area.Height - 1;
  if(bottom < d->contentH) bottom = d->contentH;
  if(ny > bottom) ny = bottom;
 }
 d->lx1 = x;
 d->ly1 = ny;
 LassoSelect(d);
}

/*
** Tell the gadget's ICA target (and window.class) about the selection, as
** the listbrowser does in list mode: GA_ID, LISTBROWSER_Selected and
** LISTBROWSER_SelectedNode (1.3). interim: OPUF_INTERIM while dragging.
*/
static void NotifySelection(struct FBData *d, Object *o, struct GadgetInfo *gi, BOOL interim)
{
 struct TagItem tags[] =
 {
  { GA_ID, ((struct Gadget *)o)->GadgetID },
  { LISTBROWSER_Selected, (uint32)d->selIndex },
  { LISTBROWSER_SelectedNode, (uint32)d->selNode },
  { TAG_DONE, 0 }
 };
 IIntuition->IDoMethod(o, OM_NOTIFY, tags, gi, interim ? OPUF_INTERIM : 0);
}

/*
** GM_HANDLEINPUT in icon mode: mouse moves while active (scroll bar
** drag, lasso, drag detection) and the button release.
**
** Returns the GMR_* result for Intuition.
*/
static uint32 HandleInput(Class *cl, Object *o, struct gpInput *gpi)
{
 struct FBData *d = INST_DATA(cl, o);
 struct InputEvent *ie = gpi->gpi_IEvent;
 int32 x = d->box.Left + gpi->gpi_Mouse.X;
 int32 y = d->box.Top + gpi->gpi_Mouse.Y;

 if(ie == NULL) return GMR_MEACTIVE;

 /* the scroller is being used: it gets everything until it is done
    (GM_GOINACTIVE reaches it from the dispatcher) */
 if(d->sbChild) return ScrollerInput(d, o, gpi);

 /* the wheel while the gadget is active (dragging a lasso): scroll, and
    the lasso's corner stays at the pointer */
 if(ie->ie_Class == IECLASS_MOUSEWHEEL && ie->ie_Y != 0)
 {
  d->topY += ie->ie_Y * WheelStep(d);
  ClampTop(d);
  if(d->lasso) LassoToPointer(d, x, y);
  Redraw(d, o, gpi->gpi_GInfo);
  return GMR_MEACTIVE;
 }

 if(ie->ie_Class == IECLASS_RAWMOUSE)
 {
  switch(ie->ie_Code)
  {
   case IECODE_LBUTTON | IECODE_UP_PREFIX:
    if(d->lasso)
    {
     d->lasso = FALSE;
     Redraw(d, o, gpi->gpi_GInfo); /* remove the rectangle */
    }
    if(d->collapseOnRelease && !d->moved && d->selNode)
    {
     SelectNone(d);
     SetSelected(d->selNode, TRUE);
     Redraw(d, o, gpi->gpi_GInfo);
    }
    *gpi->gpi_Termination = d->selIndex;
    NotifySelection(d, o, gpi->gpi_GInfo, FALSE);
    return GMR_NOREUSE | GMR_VERIFY;

   case IECODE_RBUTTON:
    if(d->lasso)
    {
     d->lasso = FALSE;
     Redraw(d, o, gpi->gpi_GInfo);
    }
    return GMR_REUSE;

   case IECODE_NOBUTTON:
    {
     /* An application's drag & drop handler clears GFLG_SELECTED when a drag starts:
        then the selection must stay as it is (no narrowing on release) */
     BOOL active = (((struct Gadget *)o)->Flags & GFLG_SELECTED) != 0;
     if(!active || x < d->area.Left || x >= d->area.Left + d->area.Width ||
        y < d->area.Top || y >= d->area.Top + d->area.Height)
     {
      d->moved = TRUE;
     }
     if(d->lasso && active)
     {
      /* scroll when dragging past the top or bottom */
      if(y < d->area.Top) d->topY -= d->lineH;
      else if(y >= d->area.Top + d->area.Height) d->topY += d->lineH;
      LassoToPointer(d, x, y);
      Redraw(d, o, gpi->gpi_GInfo);
     }
    }
    break;

   default:
    break;
  }
 }
 else if(ie->ie_Class == IECLASS_TIMER && d->lasso &&
         (((struct Gadget *)o)->Flags & GFLG_SELECTED) &&
         (y < d->area.Top || y >= d->area.Top + d->area.Height))
 {
  /* the pointer stands still past the top or bottom: keep scrolling
     (Intuition's timer events, about 10 a second) (1.3) */
  int32 before = d->topY;
  d->topY += y < d->area.Top ? -d->lineH : d->lineH;
  LassoToPointer(d, x, y);
  if(d->topY != before) Redraw(d, o, gpi->gpi_GInfo);
 }
 return GMR_MEACTIVE;
}

/*
** GM_HANDLESCROLL in icon mode: mouse wheel scrolling.
*/
static uint32 HandleScroll(Class *cl, Object *o, struct gpInput *gpi)
{
 struct FBData *d = INST_DATA(cl, o);
 struct InputEvent *ie = gpi->gpi_IEvent;
 if(ie && ie->ie_Class == IECLASS_MOUSEWHEEL && ie->ie_Y != 0)
 {
  struct Window *win = gpi->gpi_GInfo ? gpi->gpi_GInfo->gi_Window : NULL;
  d->topY += ie->ie_Y * WheelStep(d);
  ClampTop(d);
  /* scrolling while a lasso is dragged: its free corner stays at the
     pointer, so the box grows or shrinks with the content */
  if(d->lasso && win) LassoToPointer(d, win->MouseX, win->MouseY);
  Redraw(d, o, gpi->gpi_GInfo);
 }
 return GMR_NOREUSE;
}

/****************************************************************************/
/* dispatcher                                                               */
/****************************************************************************/

/*
** Class dispatcher. In details mode everything goes to the superclass;
** in icon mode rendering, hit testing, input and the selection related
** attributes are handled here.
*/
static uint32 DispatchMethod(Class *cl, Object *o, Msg msg);

/*
** TRUE if an OM_SET / OM_UPDATE only scrolls the list or moves its cursor.
*/
static BOOL OnlyScrolls(struct TagItem *tags)
{
 struct TagItem *tstate = tags, *tag;
 BOOL scrolls = FALSE;

 while((tag = IUtility->NextTagItem(&tstate)))
 {
  switch(tag->ti_Tag)
  {
   case LISTBROWSER_Top:
   case LISTBROWSER_Left:
   case LISTBROWSER_Position:
   case LISTBROWSER_MakeVisible:
   case LISTBROWSER_VPropTop:
   case LISTBROWSER_HPropTop:
    scrolls = TRUE;
    break;
   case LISTBROWSER_Selected: /* the cursor keys: with MakeVisible */
   case GA_ID:                /* comes with a notification */
    break;
   default:
    return FALSE;
  }
 }
 return scrolls;
}

/*
** Details mode: let the listbrowser draw a scroll step itself (1.5).
**
** It moves the rows that stay in view and draws only the new ones, but only
** when it is the object's true class; for a subclass it leaves the drawing
** to GM_RENDER, which draws all rows (4 times slower). So it is the true
** class during this one call. The layer and the semaphore are held (in the
** order of Dispatch()), so nothing else draws the gadget meanwhile. Not for
** a subclass of this class: it draws itself.
*/
static uint32 FastScroll(Class *cl, Object *o, struct opSet *ops)
{
 struct FBData *d = INST_DATA(cl, o);
 struct RastPort *rp = IIntuition->ObtainGIRPort(ops->ops_GInfo);
 uint32 result;

 IExec->ObtainSemaphore(&d->lock);
 OCLASS(o) = cl->cl_Super;
 result = IIntuition->IDoMethodA(o, (Msg)ops);
 OCLASS(o) = cl;
 IExec->ReleaseSemaphore(&d->lock);
 if(rp) IIntuition->ReleaseGIRPort(rp);
 return result;
}

/*
** Input handling and rendering (input.device or the application) hold the
** FILEBROWSER_Lock semaphore, so the application can't free nodes or icons
** while they are drawn (1.3). OM_SET/OM_UPDATE don't: they may render with
** the application's task while it holds layer locks, and the application
** never holds the semaphore over gadget calls. The order is always the
** layer, then the semaphore (1.4).
*/
static uint32 Dispatch(Class *cl, Object *o, Msg msg)
{
 switch(msg->MethodID)
 {
  case GM_RENDER:
  {
   struct FBData *d = INST_DATA(cl, o);
   uint32 result;
   IExec->ObtainSemaphore(&d->lock);
   result = DispatchMethod(cl, o, msg);
   IExec->ReleaseSemaphore(&d->lock);
   return result;
  }
  case GM_GOACTIVE:
  case GM_HANDLEINPUT:
  case GM_HANDLESCROLL:
  case GM_GOINACTIVE:
  {
   /* The layer lock first, then the semaphore: a GM_RENDER from
      RefreshGList() comes with the layer locked and then takes the
      semaphore, so input handling that held the semaphore and then locked
      the layer for drawing (ObtainGIRPort) could deadlock with it. The
      nested ObtainGIRPort() calls inside are by the same task. */
   struct FBData *d = INST_DATA(cl, o);
   struct GadgetInfo *gi = ((struct gpInput *)msg)->gpi_GInfo;
   struct RastPort *rp = gi ? IIntuition->ObtainGIRPort(gi) : NULL;
   uint32 result;
   IExec->ObtainSemaphore(&d->lock);
   result = DispatchMethod(cl, o, msg);
   IExec->ReleaseSemaphore(&d->lock);
   if(rp) IIntuition->ReleaseGIRPort(rp);
   return result;
  }
  default:
   return DispatchMethod(cl, o, msg);
 }
}

static uint32 DispatchMethod(Class *cl, Object *o, Msg msg)
{
 struct FBData *d;
 uint32 result;

 switch(msg->MethodID)
 {
  case OM_NEW:
   result = IIntuition->IDoSuperMethodA(cl, o, msg);
   if(result)
   {
    d = INST_DATA(cl, (Object *)result);
    IUtility->ClearMem(d, sizeof(*d));
    IExec->InitSemaphore(&d->lock);
    d->mode = FBVM_DETAILS;
    d->cellChars = 14;
    d->bgPen = -1;
    d->selIndex = -1;
    /* the scroll bar of the icon view: the system's, as in the list view */
    d->scroller = IIntuition->NewObject(NULL, "scroller.gadget",
     SCROLLER_Orientation, SORIENT_VERT,
     SCROLLER_Arrows, TRUE,
     TAG_DONE);
    SetAttrs(d, ((struct opSet *)msg)->ops_AttrList, NULL);
   }
   return result;

  case OM_SET:
  case OM_UPDATE:
  {
   struct opSet *ops = (struct opSet *)msg;
   BOOL modeChanged = FALSE, redraw;
   d = INST_DATA(cl, o);

   if(d->mode == FBVM_DETAILS && OCLASS(o) == cl && ops->ops_GInfo && OnlyScrolls(ops->ops_AttrList))
   {
    return FastScroll(cl, o, ops);
   }

   if(d->mode == FBVM_ICONS)
   {
    /* keep the listbrowser's state current, but don't let it draw */
    /* as an opUpdate: OM_UPDATE's opu_Flags (OPUF_INTERIM) are kept (1.3) */
    struct opUpdate copy;
    copy.MethodID = msg->MethodID;
    copy.opu_AttrList = ops->ops_AttrList;
    copy.opu_GInfo = NULL;
    copy.opu_Flags = msg->MethodID == OM_UPDATE ? ((struct opUpdate *)msg)->opu_Flags : 0;
    result = IIntuition->IDoSuperMethodA(cl, o, (Msg)&copy);
   }
   else
   {
    result = IIntuition->IDoSuperMethodA(cl, o, msg);
   }

   redraw = SetAttrs(d, ops->ops_AttrList, &modeChanged);

   if(modeChanged && d->mode == FBVM_DETAILS && d->buf)
   {
    /* the icon view's offscreen buffer (several MB) isn't kept for
       details mode; a render still using it holds the lock (1.3) */
    IExec->ObtainSemaphore(&d->lock);
    IGraphics->FreeBitMap(d->buf);
    d->buf = NULL;
    d->bufW = d->bufH = 0;
    IExec->ReleaseSemaphore(&d->lock);
   }

   if(ops->ops_GInfo)
   {
    if(d->mode == FBVM_DETAILS && !modeChanged && result != 0)
    {
     /* BOOPSI rule: a class only renders after OM_SET when it is the
        object's true class (OCLASS(o) == cl), so for a subclass the
        listbrowser doesn't redraw itself here. Do it for it. */
     struct RastPort *rp;
     if((rp = IIntuition->ObtainGIRPort(ops->ops_GInfo)))
     {
      IIntuition->IDoSuperMethod(cl, o, GM_RENDER, ops->ops_GInfo, rp, GREDRAW_UPDATE);
      IIntuition->ReleaseGIRPort(rp);
     }
    }
    else if(d->mode == FBVM_ICONS && (redraw || modeChanged))
    {
     Redraw(d, o, ops->ops_GInfo);
    }
    else if(modeChanged) /* back to details: let the listbrowser redraw */
    {
     struct RastPort *rp;
     struct List *labels = d->labels;
     /* reattach so the listbrowser recounts the selection made in icon mode:
        detach (~0), then attach again; an opSet each (the tags are its
        ops_AttrList, there is no GadgetInfo here) (1.3) */
     {
      struct TagItem detach[] = { { LISTBROWSER_Labels, (uint32)~0 }, { TAG_DONE, 0 } };
      struct opSet unset = { OM_SET, detach, NULL };
      IIntuition->IDoSuperMethodA(cl, o, (Msg)&unset);
     }
     {
      struct TagItem tags[] = { { LISTBROWSER_Labels, (uint32)labels }, { TAG_DONE, 0 } };
      struct opSet set = { OM_SET, tags, NULL };
      IIntuition->IDoSuperMethodA(cl, o, (Msg)&set);
     }
     d->labels = labels;
     if((rp = IIntuition->ObtainGIRPort(ops->ops_GInfo)))
     {
      EraseBox(cl, d, o, ops->ops_GInfo, rp);
      IIntuition->IDoSuperMethod(cl, o, GM_RENDER, ops->ops_GInfo, rp, GREDRAW_REDRAW);
      IIntuition->ReleaseGIRPort(rp);
     }
    }
   }
   return result;
  }

  case OM_GET:
  {
   struct opGet *opg = (struct opGet *)msg;
   d = INST_DATA(cl, o);
   switch(opg->opg_AttrID)
   {
    case FILEBROWSER_ViewMode:      *opg->opg_Storage = d->mode; return TRUE;
    case FILEBROWSER_CellChars:     *opg->opg_Storage = d->cellChars; return TRUE;
    case FILEBROWSER_HiddenColumns: *opg->opg_Storage = d->hiddenColumns; return TRUE;
    case FILEBROWSER_BackgroundPen: *opg->opg_Storage = (uint32)d->bgPen; return TRUE;
    case FILEBROWSER_IconHook:      *opg->opg_Storage = (uint32)d->iconHook; return TRUE;
    case FILEBROWSER_Lock:          *opg->opg_Storage = (uint32)&d->lock; return TRUE;
    case FILEBROWSER_IconSize:      *opg->opg_Storage = d->iconSize; return TRUE;
   }
   if(d->mode == FBVM_ICONS)
   {
    switch(opg->opg_AttrID)
    {
     case LISTBROWSER_RelEvent:     *opg->opg_Storage = d->relEvent; return TRUE;
     case LISTBROWSER_Selected:     *opg->opg_Storage = (uint32)d->selIndex; return TRUE;
     case LISTBROWSER_SelectedNode: *opg->opg_Storage = (uint32)d->selNode; return TRUE;
     case LISTBROWSER_NumSelected:  *opg->opg_Storage = CountSelected(d); return TRUE;
     case LISTBROWSER_TotalNodes:   *opg->opg_Storage = CountNodes(d->labels); return TRUE;
     case LISTBROWSER_Top:
      *opg->opg_Storage = d->cellH > 0 ? (d->topY / d->cellH) * d->cols : 0;
      return TRUE;
    }
   }
   return IIntuition->IDoSuperMethodA(cl, o, msg);
  }

  case OM_DISPOSE:
   d = INST_DATA(cl, o);
   if(d->scroller)
   {
    IIntuition->DisposeObject(d->scroller);
    d->scroller = NULL;
   }
   if(d->buf)
   {
    IGraphics->FreeBitMap(d->buf);
    d->buf = NULL;
   }
   break;

  case GM_RENDER:
   d = INST_DATA(cl, o);
   if(d->mode == FBVM_ICONS)
   {
    struct gpRender *gpr = (struct gpRender *)msg;
    RenderIcons(d, o, gpr->gpr_GInfo, gpr->gpr_RPort);
    return TRUE;
   }
   break;

  case GM_HITTEST:
   d = INST_DATA(cl, o);
   if(d->mode == FBVM_ICONS) return GMR_GADGETHIT;
   break;

  /* the listbrowser would answer these from its list layout, which isn't
     on screen in icon mode (1.3) */
  case GM_HELPTEST:
   d = INST_DATA(cl, o);
   if(d->mode == FBVM_ICONS) return GMR_HELPHIT;
   break;

  case GM_KEYTEST:
   d = INST_DATA(cl, o);
   if(d->mode == FBVM_ICONS) return FALSE; /* its keys move the list's selection; the application handles its own keys */
   break;

  case GM_QUERY:
   d = INST_DATA(cl, o);
   if(d->mode == FBVM_ICONS && ((struct gpQuery *)msg)->gpq_Type == GMQ_HINTINFO) return 0; /* no per-column hint */
   break;

  case GM_GOACTIVE:
   d = INST_DATA(cl, o);
   if(d->mode == FBVM_ICONS) return GoActive(cl, o, (struct gpInput *)msg);
   break;

  case GM_HANDLEINPUT:
   d = INST_DATA(cl, o);
   if(d->mode == FBVM_ICONS) return HandleInput(cl, o, (struct gpInput *)msg);
   break;

  case GM_HANDLESCROLL:
   d = INST_DATA(cl, o);
   if(d->mode == FBVM_ICONS) return HandleScroll(cl, o, (struct gpInput *)msg);
   break;

  case GM_GOINACTIVE:
   d = INST_DATA(cl, o);
   if(d->mode == FBVM_ICONS)
   {
    if(d->sbChild)
    {
     IIntuition->IDoMethodA(d->scroller, msg);
     d->sbChild = FALSE;
     TopFromScroller(d);
     Redraw(d, o, ((struct gpGoInactive *)msg)->gpgi_GInfo); /* the scroller's released look */
    }
    if(d->lasso)
    {
     /* aborted (another window, a requester): its rectangle goes (1.3) */
     d->lasso = FALSE;
     Redraw(d, o, ((struct gpGoInactive *)msg)->gpgi_GInfo);
    }
    ((struct Gadget *)o)->Flags &= ~GFLG_SELECTED;
    return 0;
   }
   break;

  default:
   break;
 }
 return IIntuition->IDoSuperMethodA(cl, o, msg);
}

/*
** Create the FileBrowser class, a private subclass of
** listbrowser.gadget.
**
** The interfaces listed in the file header must be open.
** Returns the class for NewObject(cl, NULL, ...) or NULL on failure.
** Free it with FreeFileBrowserClass() after all objects are disposed.
*/
struct IClass *MakeFileBrowserClass(void)
{
 struct IClass *cl;
 /* the icon view's scroll bar; without it the class draws its own */
 if(ScrollerClassBase == NULL) ScrollerClassBase = IExec->OpenLibrary("gadgets/scroller.gadget", 53);
 cl = IIntuition->MakeClass(NULL, NULL, IListBrowser->LISTBROWSER_GetClass(), sizeof(struct FBData), 0);
 if(cl)
 {
  cl->cl_Dispatcher.h_Entry = (HOOKFUNC)Dispatch;
 }
 return cl;
}

/*
** Free a class from MakeFileBrowserClass(). NULL is allowed.
*/
void FreeFileBrowserClass(struct IClass *cl)
{
 if(cl)
 {
  IIntuition->FreeClass(cl);
 }
 if(ScrollerClassBase)
 {
  IExec->CloseLibrary(ScrollerClassBase);
  ScrollerClassBase = NULL;
 }
}
