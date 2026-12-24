/*
 *  clip.h - Clipboard handling
 *
 *  Basilisk II (C) 1997-2008 Christian Bauer
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef CLIP_H
#define CLIP_H

extern void ClipInit(void);
extern void ClipExit(void);

extern void ZeroScrap();
extern void PutScrap(uint32 type, void *scrap, int32 length);

/* #3741: host half of the GetScrap staged-import replay stub
 * (SheepShaver/src/include/scrap_import_stub_bytes.hpp), one call per OP_GET_SCRAP
 * step. INVARIANT: none of these runs guest code. The stub makes every guest call
 * (ScriptUtil, ZeroScrap, NewPtrSysClear, PutScrap, DisposePtr) itself, at the
 * GetScrap trap's depth with interrupts live, instead of nesting them here. */
/* STAGE: host pasteboard changed? CurrentA5, A7 and Ticks name the caller so
 * a replay abandoned before FINISH is dropped, not left blocking later imports. */
extern bool ClipImportStage(uint32 guest_a5, uint32 guest_sp, uint32 guest_ticks);
extern uint32 ClipImportConvert(int32 sys_script, int32 region);  // CONVERT: items staged
extern uint32 ClipImportNextLength(void);                       // NEXT: 0 = exhausted
/* FILL: the current item (NULL when exhausted). The pointer is valid until the
 * next ClipImportFilled() call. */
extern const uint8 *ClipImportCurrent(uint32 *type, uint32 *length);
extern void ClipImportFilled(bool copied, bool allocated);     // FILL outcome; advances
extern void ClipImportPutResult(int32 err);                    // DONE
extern void ClipImportFinish(void);                            // FINISH: receipt, clear

#endif
