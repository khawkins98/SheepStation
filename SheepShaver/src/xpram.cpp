/*
 *  xpram.cpp - XPRAM handling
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

/*
 *  SEE ALSO
 *    Inside Macintosh: Operating System Utilities, chapter 7 "Parameter RAM Utilities"
 */

#include <string.h>

#include "sysdeps.h"
#include "xpram.h"


// Extended parameter RAM
uint8 XPRAM[XPRAM_SIZE];


/*
 *  Initialize XPRAM
 */

void XPRAMInit(const char *vmdir)
{
	// Clear XPRAM
	memset(XPRAM, 0, XPRAM_SIZE);

	// Load XPRAM from settings file
	LoadXPRAM(vmdir);
}


/*
 *  Deinitialize XPRAM
 */

void XPRAMExit(void)
{
	// Save XPRAM to settings file
	const bool saved = SaveXPRAM();
	/* ONE observable marker for "PRAM was persisted", emitted on EVERY shutdown path.
	 *
	 * The durability contract is invisible when it breaks: nothing errors, the user's
	 * setting is simply gone next boot. The durability guard (run_pram_roundtrip.py)
	 * checks the written NVRAM file, but this marker also proved its worth -- a save
	 * issued only at the NewWorld Cuda lifecycle event left the OldWorld path (which
	 * persists here, in classic teardown) with no signal at all. Log where the save
	 * actually happens rather than at one caller.
	 *
	 * WORDING (#1126): this runs at atexit on EVERY exit -- including a guest SIGSEGV,
	 * where NO powerdown occurred. The old text ("saved at guest POWERDOWN (clean
	 * teardown)") therefore asserted a clean guest powerdown on crashing runs too, which
	 * masked v02.13 guest crashes as benign "no Shut Down dialog" outcomes. State only
	 * what this actually did -- persist XPRAM at process teardown. The authentic clean
	 * shutdown is signalled separately by "[CUDA] ... POWERDOWN acknowledged; Shutdown
	 * complete." on the real Cuda lifecycle path. */
	/* The marker is evidence, so it is printed only for a save that succeeded.
	 * The failure line must not contain the "PRAM settings preserved" text the
	 * durability guards match on. */
	if (saved)
		fprintf(stderr, "[NVRAM] XPRAM persisted at process teardown "
		        "(PRAM settings preserved)\n");
	else
		fprintf(stderr, "[NVRAM] XPRAM save FAILED at process teardown "
		        "(settings file not updated)\n");
}
