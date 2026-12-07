/*
 *	clip_font_map.h - Host-side Mac font family <-> ID and script mapping for
 *	                  the clipboard bridge (no guest Toolbox calls)
 *
 *	This program is free software; you can redistribute it and/or modify
 *	it under the terms of the GNU General Public License as published by
 *	the Free Software Foundation; either version 2 of the License, or
 *	(at your option) any later version.
 *
 *	This program is distributed in the hope that it will be useful,
 *	but WITHOUT ANY WARRANTY; without even the implied warranty of
 *	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *	GNU General Public License for more details.
 *
 *	You should have received a copy of the GNU General Public License
 *	along with this program; if not, write to the Free Software
 *	Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef CLIP_FONT_MAP_H
#define CLIP_FONT_MAP_H

#include <cstdint>
#include <strings.h>

/*
 * WHY this exists (#3741): the clipboard bridge runs inside the GetScrap and
 * PutScrap EmulOps, so every guest call it makes is a nested Execute68k at
 * execute depth 2, where the NewWorld interrupt path defers DEC and external
 * interrupts until the EmulOp returns. A guest service that has to wait for
 * an interrupt therefore never finishes. Measured on Mac OS 9.2.2 (v02.28,
 * Coherent Memory, guest VM on, apps-922 clone): the Font Manager's GetFNum
 * ($A900), reached from the RTF -> 'styl' import, parked the blue task with
 * the NanoKernel in its power-idle loop (0x00f19df8), DEC and EXT pending and
 * deferred by depth, and never returned (4 of 4 boots); with guest VM off the
 * same call returned 6 of 6 times in one boot. The old code also enumerated 'FOND'
 * resources and called GetFontName ($A8FF) and FontToScript, which are in the
 * same class: they can need a page-in or a resource read.
 *
 * The clipboard path now resolves fonts here instead, from the fixed family
 * IDs Apple assigned to the classic Macintosh fonts (Inside Macintosh: Text,
 * Font Manager; the kFontID* constants of the Universal Interfaces), and the
 * documented font-ID script ranges. What this does NOT do: name fonts outside
 * that fixed set (their IDs are assigned per system, so only the guest's Font
 * Manager knows them). Those map to the caller's fallback (application font,
 * or Monaco for fixed pitch) on import, and to the host's user font on export.
 * It also does not make nested guest calls safe in general: it removes the
 * font lookups from this path. The bridge's own ZeroScrap/PutScrap calls are
 * still nested, and a large PutScrap was measured to hang the same way
 * (clip_macosx64.mm, WriteDataToMacClipboard; #3741 stays open for it).
 */

namespace clip_font_map {

struct FamilyId {
	int16_t id;
	const char *family;
};

/* Fixed classic family IDs (kFontID* in the Universal Interfaces' Fonts.h).
 * systemFont (0) and applFont (1) are deliberately absent: they are aliases
 * the guest resolves, and the export path handles them before any lookup. */
static const FamilyId kFixedFamilies[] = {
	{2, "New York"},
	{3, "Geneva"},
	{4, "Monaco"},
	{5, "Venice"},
	{6, "London"},
	{7, "Athens"},
	{8, "San Francisco"},
	{9, "Toronto"},
	{11, "Cairo"},
	{12, "Los Angeles"},
	{20, "Times"},
	{21, "Helvetica"},
	{22, "Courier"},
	{23, "Symbol"},
	{24, "Mobile"},
};

/* Host family name -> fixed guest family ID, or -1 when the family has no
 * fixed ID (the caller chooses a fallback). Case-insensitive exact match. */
inline int16_t family_to_id(const char *family)
{
	if (!family)
		return -1;
	for (const FamilyId &f : kFixedFamilies)
		if (strcasecmp(f.family, family) == 0)
			return f.id;
	return -1;
}

/* Guest family ID -> host family name, or nullptr when the ID is not one of
 * the fixed classic families. */
inline const char *id_to_family(int16_t id)
{
	for (const FamilyId &f : kFixedFamilies)
		if (f.id == id)
			return f.family;
	return nullptr;
}

/* Script code of a font family ID from the documented ranges: 0..16383 are
 * Roman (script 0), and 16384 + 512 * (script - 1) starts each non-Roman
 * script's block. systemFont (0) and applFont (1) follow the system script.
 * Negative IDs (32768..65535 unsigned) have no script block; treat them as
 * Roman, which is what a Roman-only 9.2.2 system would render. */
inline int script_for_id(int16_t id, int system_script)
{
	if (id == 0 || id == 1)
		return system_script;
	if (id < 0x4000)
		return 0;
	return ((id - 0x4000) >> 9) + 1;
}

} // namespace clip_font_map

#endif // CLIP_FONT_MAP_H
