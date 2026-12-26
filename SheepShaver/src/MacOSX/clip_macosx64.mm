/*
 *	clip_macosx64.mm - Clipboard handling, MacOS X (Pasteboard Manager) implementation
 *
 *	(C) 2012 Jean-Pierre Stierlin
 *	(C) 2012 Alexei Svitkine
 *	(C) 2012 Charles Srstka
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

#include "sysdeps.h"
#include <algorithm>
#include <ctype.h>
#include <vector>
#define _UINT64
#import <Cocoa/Cocoa.h>
#include <ApplicationServices/ApplicationServices.h>

#include "clip.h"
#include "main.h"
#include "cpu_emulation.h"
#include "emul_op.h"
#include "autorelease.h"
#include "clip_utxt_conv.h"
#include "pict.h"
#include "clip_font_map.h"
#include "clip_import_queue.h"
#include "prefs.h"

#define DEBUG 0
#include "debug.h"

#ifndef FOURCC
#define FOURCC(a,b,c,d) (((uint32)(a) << 24) | ((uint32)(b) << 16) | ((uint32)(c) << 8) | (uint32)(d))
#endif

#define TYPE_PICT FOURCC('P','I','C','T')
#define TYPE_TEXT FOURCC('T','E','X','T')
#define TYPE_STYL FOURCC('s','t','y','l')
#define TYPE_UTXT FOURCC('u','t','x','t')
#define TYPE_UT16 FOURCC('u','t','1','6')
#define TYPE_USTL FOURCC('u','s','t','l')
#define TYPE_MOOV FOURCC('m','o','o','v')
#define TYPE_SND  FOURCC('s','n','d',' ')
#define TYPE_ICNS FOURCC('i','c','n','s')

static NSPasteboard *g_pboard;
static NSInteger g_pb_change_count = 0;

static bool should_clear = false;

/* #3741: the staged host -> guest import. The GetScrap ROM stub replays it as
 * depth-1 guest calls (scrap_import_stub_bytes.hpp); the queue's single-shot
 * (type, length) expectation is the echo guard that keeps the replay's own
 * PutScrap from being exported back to the host (clip_import_queue.h). It
 * replaces the old `we_put_this_data` flag. */
static clip_import::Queue g_import;
static NSInteger g_import_change_count = 0;	// changeCount being imported (STAGE..FINISH)
static bool g_import_pending = false;		// STAGE saw a change; CONVERT not yet run
static bool g_import_active = false;		// CONVERT..FINISH
static clip_import::Owner g_import_owner;	// guest CurrentA5, A7 and Ticks at STAGE (stale-replay check)
static unsigned long g_import_bytes[4];		// text, styl, utxt, pict offered (receipt)
static unsigned g_import_other = 0;

/* #3741 INVARIANT: while converting for the import (inside OP_GET_SCRAP) no
 * guest code may run: a nested Execute68k there runs at depth 2 with DEC and
 * external interrupts deferred, and any wait that needs one of them never
 * returns (measured with guest VM on and off). The stub fetches the two Script Manager values the conversion
 * needs and passes them in; the nested-call helper below checks this flag
 * and refuses (bounded log) instead of calling the guest. */
static bool g_clip_staging = false;
static int32_t g_stage_sys_script = 0, g_stage_region = 0;

static bool ClipNestedCallRefused(const char *what)
{
	if (!g_clip_staging)
		return false;
	static unsigned refused = 0;
	if (++refused <= 8)
		fprintf(stderr, "[CLIPBOARD] REFUSED nested guest call during import staging: %s\n", what);
	return true;
}

static NSMutableDictionary *g_macScrap;

// font face types

enum {
	FONT_FACE_PLAIN = 0,
	FONT_FACE_BOLD = 1,
	FONT_FACE_ITALIC = 2,
	FONT_FACE_UNDERLINE = 4,
	FONT_FACE_OUTLINE = 8,
	FONT_FACE_SHADOW = 16,
	FONT_FACE_CONDENSED = 32,
	FONT_FACE_EXTENDED = 64
};

// Script Manager constants

#define smRoman 			0
#define smMacSysScript		18
#define smMacRegionCode		40

static NSString *UTIForFlavor(uint32_t type)
{
	switch (type) {
		case TYPE_MOOV:
			return (NSString *)kUTTypeQuickTimeMovie;
		case TYPE_SND:
			return (NSString *)kUTTypeAudio;
		case TYPE_ICNS:
			return (NSString *)kUTTypeAppleICNS;
		default: {
			CFStringRef typeString = UTCreateStringForOSType(type);
			NSString *uti = (NSString *)UTTypeCreatePreferredIdentifierForTag(kUTTagClassOSType, typeString, NULL);

			CFRelease(typeString);

			if (uti == nil || [uti hasPrefix:@"dyn."]) {
				// The docs threaten that this may stop working at some unspecified point in the future.
				// However, it seems to work on Lion and Mountain Lion, and there's no other way to do this
				// that I can see. Most likely, whichever release eventually breaks this will probably also
				// drop support for the 32-bit applications which typically use these 32-bit scrap types anyway,
				// making it irrelevant. When this happens, we should include a version check for the version of
				// OS X that dropped this support, and leave uti alone in that case.

				[uti release];
				uti = [[NSString alloc] initWithFormat:@"CorePasteboardFlavorType 0x%08x", type];
			}

			return [uti autorelease];
		}
	}
}

static uint32_t FlavorForUTI(NSString *uti)
{
	CFStringRef typeTag = UTTypeCopyPreferredTagWithClass((CFStringRef)uti, kUTTagClassOSType);

	if (!typeTag)
		return 0;

	uint32_t type = UTGetOSTypeFromString(typeTag);

	CFRelease(typeTag);

	return type;
}

/*
 *	Get current system script encoding on Mac
 */

static int GetMacScriptManagerVariable(uint16_t varID)
{
	/* #3741: during import staging the GetScrap stub has already fetched the
	 * only two variables this file asks for, as depth-1 guest calls. */
	if (g_clip_staging) {
		if (varID == smMacSysScript)
			return g_stage_sys_script;
		if (varID == smMacRegionCode)
			return g_stage_region;
		ClipNestedCallRefused("GetScriptManagerVariable");
		return -1;
	}
	int ret = -1;
	M68kRegisters r;
	static uint8_t proc[] = {
		0x59, 0x4f,							// subq.w	 #4,sp
		0x3f, 0x3c, 0x00, 0x00,				// move.w	 #varID,-(sp)
		0x2f, 0x3c, 0x84, 0x02, 0x00, 0x08, // move.l	 #-2080243704,-(sp)
		0xa8, 0xb5,							// ScriptUtil()
		0x20, 0x1f,							// move.l	 (a7)+,d0
		M68K_RTS >> 8, M68K_RTS & 0xff
	};
	r.d[0] = sizeof(proc);
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	uint32_t proc_area = r.a[0];
	if (proc_area) {
		Host2Mac_memcpy(proc_area, proc, sizeof(proc));
		WriteMacInt16(proc_area + 4, varID);
		Execute68k(proc_area, &r);
		ret = r.d[0];
		r.a[0] = proc_area;
		Execute68kTrap(0xa01f, &r); // DisposePtr
	}
	return ret;
}

/*
 *  Script of a Mac font family ID.
 *
 *  #3741: computed from the documented font-ID ranges (clip_font_map.h)
 *  instead of the guest's FontToScript, so the clipboard bridge makes no
 *  Font Manager call from inside a nested Execute68k.
 */

static ScriptCode ScriptNumberForFontID(int16_t fontID)
{
	if (fontID == 0 || fontID == 1)
		return (ScriptCode)clip_font_map::script_for_id(fontID, GetMacScriptManagerVariable(smMacSysScript));
	return (ScriptCode)clip_font_map::script_for_id(fontID, 0);
}

/*
 *  Get Mac's default text encoding
 */

static TextEncoding MacDefaultTextEncoding()
{
	int script = GetMacScriptManagerVariable(smMacSysScript);
	int region = GetMacScriptManagerVariable(smMacRegionCode);
	TextEncoding encoding;

	if (UpgradeScriptInfoToTextEncoding(script, kTextLanguageDontCare, region, NULL, &encoding))
		encoding = kTextEncodingMacRoman;

	return encoding;
}

static NSData *ConvertToMacTextEncoding(NSAttributedString *aStr, NSArray **styleAndScriptRuns)
{
	static constexpr NSUInteger kMaxConvertChars = 1024 * 1024;
	NSUInteger length = [aStr length];

	if (length == 0) {
		if (styleAndScriptRuns)
			*styleAndScriptRuns = [NSArray array];
		return [NSData data];
	}
	if (length > kMaxConvertChars) {
		aStr = [aStr attributedSubstringFromRange:NSMakeRange(0, kMaxConvertChars)];
		length = kMaxConvertChars;
	}

	NSMutableArray *styleRuns = [NSMutableArray array];

	for (NSUInteger index = 0; index < length;) {
		NSRange attrRange;
		NSDictionary *attrs = [aStr attributesAtIndex:index effectiveRange:&attrRange];

		[styleRuns addObject:[NSDictionary dictionaryWithObjectsAndKeys:
							  [NSNumber numberWithUnsignedInteger:index], @"offset",
							  attrs, @"attributes", nil]];

		index = NSMaxRange(attrRange);
	}

	UnicodeToTextRunInfo info = NULL;

	OSStatus err = CreateUnicodeToTextRunInfoByScriptCode(0, NULL, &info);

	if (err != noErr) {
		if (styleAndScriptRuns)
			*styleAndScriptRuns = styleRuns;

		return [[aStr string] dataUsingEncoding:CFStringConvertEncodingToNSStringEncoding(MacDefaultTextEncoding())];
	}

	std::vector<unichar> chars(length);

	[[aStr string] getCharacters:chars.data() range:NSMakeRange(0, length)];

	const ByteCount unicodeLength = length * sizeof(unichar);
	ByteCount bufLen = unicodeLength * 2;
	std::vector<uint8_t> buf(bufLen);
	ByteCount bytesRead = 0;

	ItemCount scriptRunCount = 1601; // max number of allowed style changes
	std::vector<ScriptCodeRun> scriptRuns(scriptRunCount);

	const ItemCount inOffsetCount = [styleRuns count];
	std::vector<ByteOffset> inOffsets(inOffsetCount);

	for (NSUInteger i = 0; i < inOffsetCount; i++) {
		NSDictionary *eachRun = [styleRuns objectAtIndex:i];

		inOffsets[i] = [[eachRun objectForKey:@"offset"] unsignedLongValue] * 2;
	}

	ItemCount offsetCount = 0;
	std::vector<ByteOffset> offsets(inOffsetCount);

	err = ConvertFromUnicodeToScriptCodeRun(info, unicodeLength, chars.data(),
											kUnicodeTextRunMask | kUnicodeUseFallbacksMask | kUnicodeLooseMappingsMask,
											inOffsetCount, inOffsetCount ? inOffsets.data() : NULL,
											&offsetCount, inOffsetCount ? offsets.data() : NULL,
											bufLen, &bytesRead, &bufLen, buf.data(),
											scriptRunCount, &scriptRunCount, scriptRuns.data());

	DisposeUnicodeToTextRunInfo(&info);

	if (err != noErr) {
		if (styleAndScriptRuns)
			*styleAndScriptRuns = styleRuns;

		return [[aStr string] dataUsingEncoding:CFStringConvertEncodingToNSStringEncoding(MacDefaultTextEncoding())];
	}

	if (bufLen > buf.size())
		bufLen = buf.size();

	if (styleAndScriptRuns) {
		NSMutableArray *runs = [NSMutableArray array];
		const NSUInteger usableStyleCount = std::min<NSUInteger>(offsetCount, [styleRuns count]);
		const NSUInteger usableScriptCount = std::min<NSUInteger>(scriptRunCount, scriptRuns.size());
		NSUInteger currentStyleRun = 0;
		NSUInteger currentScriptRun = 0;

		for (NSUInteger currentOffset = 0;
		     currentOffset < bufLen &&
		     currentStyleRun < usableStyleCount &&
		     currentScriptRun < usableScriptCount;) {
			ScriptCodeRun scriptRun = scriptRuns[currentScriptRun];
			NSDictionary *attrs = [[styleRuns objectAtIndex:currentStyleRun] objectForKey:@"attributes"];

			NSUInteger nextStyleOffset = (currentStyleRun + 1 < usableStyleCount) ? offsets[currentStyleRun + 1] : bufLen;
			NSUInteger nextScriptOffset = (currentScriptRun + 1 < usableScriptCount) ? scriptRuns[currentScriptRun + 1].offset : bufLen;
			if (nextStyleOffset > bufLen)
				nextStyleOffset = bufLen;
			if (nextScriptOffset > bufLen)
				nextScriptOffset = bufLen;

			[runs addObject:[NSDictionary dictionaryWithObjectsAndKeys:
							 [NSNumber numberWithUnsignedInteger:currentOffset], @"offset",
							 [NSNumber numberWithShort:scriptRun.script], @"script",
							 attrs, @"attributes", nil]];

			NSUInteger nextOffset;
			if (nextStyleOffset == nextScriptOffset) {
				currentStyleRun++;
				currentScriptRun++;
				nextOffset = nextStyleOffset;
			} else if (nextStyleOffset < nextScriptOffset) {
				currentStyleRun++;
				nextOffset = nextStyleOffset;
			} else {
				currentScriptRun++;
				nextOffset = nextScriptOffset;
			}
			if (nextOffset <= currentOffset)
				break;
			currentOffset = nextOffset;
		}

		*styleAndScriptRuns = runs;
	}

	return [NSData dataWithBytes:buf.data() length:bufLen];
}

/*
 *  Convert Mac font ID to font name, and font name to Mac font ID.
 *
 *  WHY host-side (#3741): GetScrap and PutScrap run this bridge inside their
 *  EmulOps, so any guest call is a nested Execute68k at execute depth 2, where
 *  DEC and external interrupts are deferred until the EmulOp returns. With
 *  guest VM on (Mac OS 9.2.2, v02.28, Coherent Memory) the Font Manager's
 *  GetFNum ($A900) waited on that deferred work and never returned: the RTF
 *  import froze the Mac (4 of 4 boots), while the same calls returned with VM
 *  off. GetFontName ($A8FF), FontToScript and the 'FOND' resource walk the
 *  old code also used are in the same class. Only the fixed classic family
 *  IDs are named here; other fonts fall back (see clip_font_map.h). This does
 *  not make other nested guest calls safe; it removes the font lookups that
 *  measurably were not.
 */

static NSString *FontNameFromFontID(int16_t fontID)
{
	const char *family = clip_font_map::id_to_family(fontID);
	return family ? [NSString stringWithUTF8String:family] : nil;
}

/*
 *  Get font ID in desired script if possible; otherwise 0 (the caller then
 *  uses the application font, or Monaco for fixed pitch).
 */

static int16_t FontIDFromFontNameAndScript(NSString *fontName, ScriptCode script)
{
	const int16_t fontID = clip_font_map::family_to_id([fontName UTF8String]);

	if (fontID >= 0 && ScriptNumberForFontID(fontID) == script)
		return fontID;

	// #3741: no fallback through the guest's Script Manager (GetScriptVariable
	// would be another nested Execute68k at GetScrap depth, where DEC/external
	// interrupts are deferred and a VM-on page-in can never complete). Return 0
	// so the caller keeps its own fallback. Bound: on a Roman-only 9.2.2 guest
	// this loses nothing; a non-Roman script system would no longer receive its
	// preferred application font for unmapped host fonts (unmeasured).
	return 0;
}

/*
 *  Convert Mac TEXT/styl to attributed string
 */

static NSAttributedString *AttributedStringFromMacTEXTAndStyl(NSData *textData, NSData *stylData)
{
	NSMutableAttributedString *aStr = [[[NSMutableAttributedString alloc] init] autorelease];

	if (aStr == nil)
		return nil;

	const uint8_t *bytes = (const uint8_t *)[stylData bytes];
	NSUInteger length = [stylData length];

	if (length < 2)
		return nil;

	uint16_t elements = CFSwapInt16BigToHost(*(uint16_t *)bytes);
	const NSUInteger elementSize = 20;

	if (elements == 0 || length < 2 + (NSUInteger)elements * elementSize)
		return nil;

	NSUInteger cursor = 2;

	for (NSUInteger i = 0; i < elements; i++) AUTORELEASE_POOL {
		int32_t startChar = CFSwapInt32BigToHost(*(int32_t *)(bytes + cursor)); cursor += 4;
		int16_t height __attribute__((unused)) = CFSwapInt16BigToHost(*(int16_t *)&bytes[cursor]); cursor += 2;
		int16_t ascent __attribute__((unused)) = CFSwapInt16BigToHost(*(int16_t *)&bytes[cursor]); cursor += 2;
		int16_t fontID = CFSwapInt16BigToHost(*(int16_t *)&bytes[cursor]); cursor += 2;
		uint8_t face = bytes[cursor]; cursor += 2;
		int16_t size = CFSwapInt16BigToHost(*(int16_t *)&bytes[cursor]); cursor += 2;
		uint16_t red = CFSwapInt16BigToHost(*(int16_t *)&bytes[cursor]); cursor += 2;
		uint16_t green = CFSwapInt16BigToHost(*(int16_t *)&bytes[cursor]); cursor += 2;
		uint16_t blue = CFSwapInt16BigToHost(*(int16_t *)&bytes[cursor]); cursor += 2;

		int32_t nextChar;

		if (i + 1 == elements)
			nextChar = [textData length];
		else
			nextChar = CFSwapInt32BigToHost(*(int32_t *)(bytes + cursor));

		NSMutableDictionary *attrs = [[NSMutableDictionary alloc] init];
		NSColor *color = [NSColor colorWithDeviceRed:(CGFloat)red / 65535.0 green:(CGFloat)green / 65535.0 blue:(CGFloat)blue / 65535.0 alpha:1.0];
		NSFont *font;
		TextEncoding encoding;

		if (fontID == 0) {			// System font
			CGFloat fontSize = (size == 0) ? [NSFont systemFontSize] : (CGFloat)size;
			font = [NSFont systemFontOfSize:fontSize];
		} else if (fontID == 1) {	// Application font
			font = [NSFont userFontOfSize:(CGFloat)size];
		} else {
			NSString *fontName = FontNameFromFontID(fontID);
			font = fontName ? [NSFont fontWithName:fontName size:(CGFloat)size] : nil;
			// The old "Helvetica CE" -> "Helvetica" whitespace strip is gone: names now
			// come from the fixed classic map (clip_font_map.h), where stripping could
			// only turn "New York" into "New".  Unmapped fonts fall to the user font below.
		}

		if (font == nil)
			font = [NSFont userFontOfSize:(CGFloat)size];

		if (UpgradeScriptInfoToTextEncoding(ScriptNumberForFontID(fontID), kTextLanguageDontCare, kTextRegionDontCare, NULL, &encoding))
			encoding = MacDefaultTextEncoding();

		NSFontManager *fm = [NSFontManager sharedFontManager];

		if (face & FONT_FACE_BOLD)
			font = [fm convertFont:font toHaveTrait:NSBoldFontMask];

		if (face & FONT_FACE_ITALIC)
			font = [fm convertFont:font toHaveTrait:NSItalicFontMask];

		if (face & FONT_FACE_CONDENSED)
			font = [fm convertFont:font toHaveTrait:NSCondensedFontMask];

		if (face & FONT_FACE_EXTENDED)
			font = [fm convertFont:font toHaveTrait:NSExpandedFontMask];

		[attrs setObject:font forKey:NSFontAttributeName];

		if (face & FONT_FACE_UNDERLINE)
			[attrs setObject:[NSNumber numberWithInteger:NSUnderlineStyleSingle] forKey:NSUnderlineStyleAttributeName];

		if (face & FONT_FACE_OUTLINE) {
			[attrs setObject:color forKey:NSStrokeColorAttributeName];
			[attrs setObject:[NSNumber numberWithInteger:3] forKey:NSStrokeWidthAttributeName];
		}

		if (face & FONT_FACE_SHADOW) {
			NSShadow *shadow = [[NSShadow alloc] init];
			NSColor *shadowColor = [NSColor colorWithDeviceRed:(CGFloat)red / 65535.0 green:(CGFloat)green / 65535.0 blue:(CGFloat)blue / 65535.0 alpha:0.5];

			[shadow setShadowColor:shadowColor];
			[shadow setShadowOffset:NSMakeSize(2, -2.0)];

			[attrs setObject:shadow forKey:NSShadowAttributeName];

			[shadow release];
		}

		[attrs setObject:color forKey:NSForegroundColorAttributeName];

		if (startChar < 0 || nextChar < startChar || (NSUInteger)nextChar > [textData length]) {
			[attrs release];
			return nil;
		}

		NSData *partialData = [textData subdataWithRange:NSMakeRange(startChar, nextChar - startChar)];
		NSString *partialString = [[NSString alloc] initWithData:partialData encoding:CFStringConvertEncodingToNSStringEncoding(encoding)];

		// #3741: script_for_id() infers a run's script from documented font-ID
		// ranges, not the guest's FontToScript. A Roman font renumbered into a
		// non-Roman range (>= 0x4000) would then fail to decode and its text would
		// be dropped from the host copy. Fall back to MacRoman, which decodes any
		// byte sequence, so text is never silently lost (glyphs may be wrong).
		if (!partialString && encoding != kTextEncodingMacRoman)
			partialString = [[NSString alloc] initWithData:partialData encoding:NSMacOSRomanStringEncoding];

		if (partialString) {
			NSAttributedString *partialAttribString = [[NSAttributedString alloc] initWithString:partialString attributes:attrs];

			[aStr appendAttributedString:partialAttribString];

			[partialAttribString release];
		}

		[partialString release];
		[attrs release];
	}

	return aStr;
}

/*
 *  Append styl data for one text run
 */

static void AppendStylRunData(NSMutableData *stylData, NSDictionary *attrs, ScriptCode script)
{
	NSFontManager *fontManager = [NSFontManager sharedFontManager];
	NSLayoutManager *layoutManager = [[NSLayoutManager alloc] init];

	NSFont *font = [attrs objectForKey:NSFontAttributeName];
	NSColor *color = [[attrs objectForKey:NSForegroundColorAttributeName] colorUsingColorSpaceName:NSDeviceRGBColorSpace device:nil];
	NSFontTraitMask traits = [fontManager traitsOfFont:font];
	NSNumber *underlineStyle = [attrs objectForKey:NSUnderlineStyleAttributeName];
	NSNumber *strokeWidth = [attrs objectForKey:NSStrokeWidthAttributeName];
	NSShadow *shadow = [attrs objectForKey:NSShadowAttributeName];

	int16_t hostFontID = FontIDFromFontNameAndScript([font familyName], script);

	if (hostFontID == 0) {
		hostFontID = [font isFixedPitch] ? 4 /* Monaco */ : 1 /* Application font */;
	}

	int16_t height = CFSwapInt16HostToBig((int16_t)rint([layoutManager defaultLineHeightForFont:font]));
	int16_t ascent = CFSwapInt16HostToBig((int16_t)rint([font ascender]));
	int16_t fontID = CFSwapInt16HostToBig(hostFontID);
	uint8_t face = 0;
	int16_t size = CFSwapInt16HostToBig((int16_t)rint([font pointSize]));
	uint16_t red = CFSwapInt16HostToBig((int16_t)rint([color redComponent] * 65535.0));
	uint16_t green = CFSwapInt16HostToBig((int16_t)rint([color greenComponent] * 65535.0));
	uint16_t blue = CFSwapInt16HostToBig((int16_t)rint([color blueComponent] * 65535.0));

	if (traits & NSBoldFontMask) {
		face |= FONT_FACE_BOLD;
	}

	if (traits & NSItalicFontMask) {
		face |= FONT_FACE_ITALIC;
	}

	if (traits & NSCondensedFontMask) {
		face |= FONT_FACE_CONDENSED;
	}

	if (traits & NSExpandedFontMask) {
		face |= FONT_FACE_EXTENDED;
	}

	if (underlineStyle && [underlineStyle integerValue] != NSUnderlineStyleNone) {
		face |= FONT_FACE_UNDERLINE;
	}

	if (strokeWidth && [strokeWidth doubleValue] > 0.0) {
		face |= FONT_FACE_OUTLINE;
	}

	if (shadow) {
		face |= FONT_FACE_SHADOW;
	}

	[stylData appendBytes:&height length:2];
	[stylData appendBytes:&ascent length:2];
	[stylData appendBytes:&fontID length:2];
	[stylData appendBytes:&face length:1];
	[stylData increaseLengthBy:1];
	[stylData appendBytes:&size length:2];
	[stylData appendBytes:&red length:2];
	[stylData appendBytes:&green length:2];
	[stylData appendBytes:&blue length:2];

	[layoutManager release];
}

/*
 *  Convert attributed string to TEXT/styl
 */

static NSData *ConvertToMacTEXTAndStyl(NSAttributedString *aStr, NSData **outStylData)
{
	// Limitations imposed by the Mac TextEdit system.
	const NSUInteger charLimit = 32 * 1024;
	const NSUInteger elementLimit = 1601;

	NSUInteger length = [aStr length];

	if (length > charLimit) {
		aStr = [aStr attributedSubstringFromRange:NSMakeRange(0, charLimit)];
	}

	NSArray *runs = nil;

	NSData *textData = ConvertToMacTextEncoding(aStr, &runs);

	NSMutableData *stylData = [NSMutableData dataWithLength:2]; // number of styles to be filled in at the end

	NSUInteger elements = 0;

	for (NSDictionary *eachRun in runs) {
		if (elements >= elementLimit)
			break;

		NSUInteger offset = [[eachRun objectForKey:@"offset"] unsignedIntegerValue];
		ScriptCode script = [[eachRun objectForKey:@"script"] shortValue];
		NSDictionary *attrs = [eachRun objectForKey:@"attributes"];

		if (![attrs count]) continue;
		
		int32_t startChar = CFSwapInt32HostToBig((int32_t)offset);
		[stylData appendBytes:&startChar length:4];

		AppendStylRunData(stylData, attrs, script);

		elements++;
	}

	uint16_t bigEndianElements = CFSwapInt16HostToBig((uint16_t)elements);

	[stylData replaceBytesInRange:NSMakeRange(0, 2) withBytes:&bigEndianElements length:2];

	if (outStylData)
		*outStylData = stylData;

	return textData;
}

/*
 *  Get data of a particular flavor from the pasteboard
 */

static NSData *DataFromPasteboard(NSPasteboard *pboard, NSString *flavor)
{
	return [pboard dataForType:flavor];
}

/*
 *  Build attributed string from Mac TEXT/styl with \r -> \n normalization
 */

static NSMutableAttributedString *BuildNormalizedMacTEXTAndStyl(NSData *textData, NSData *stylData)
{
	if (!textData)
		return nil;

	NSMutableAttributedString *aStr = nil;
	if (stylData && [stylData length] > 2)
		aStr = [AttributedStringFromMacTEXTAndStyl(textData, stylData) mutableCopy];

	if (!aStr) {
		NSString *string = [[NSString alloc] initWithData:textData encoding:CFStringConvertEncodingToNSStringEncoding(MacDefaultTextEncoding())];

		if (!string)
			return nil;

		aStr = [[NSMutableAttributedString alloc] initWithString:string attributes:nil];

		[string release];
	}

	// fix line endings
	[[aStr mutableString] replaceOccurrencesOfString:@"\r" withString:@"\n" options:NSLiteralSearch range:NSMakeRange(0, [aStr length])];

	return [aStr autorelease];
}

/*
 *  Convert host pasteboard text to big-endian UTF-16 ('utxt', no BOM, \n -> \r)
 */

static NSData *MacUTXTDataFromPasteboard(NSPasteboard *pboard)
{
	NSString *plainStr = nil;
	NSArray *objs = [pboard readObjectsForClasses:[NSArray arrayWithObject:[NSString class]] options:nil];

	if ([objs count]) {
		plainStr = [objs objectAtIndex:0];
	} else {
		objs = [pboard readObjectsForClasses:[NSArray arrayWithObject:[NSAttributedString class]] options:nil];
		if ([objs count])
			plainStr = [(NSAttributedString *)[objs objectAtIndex:0] string];
	}

	if (!plainStr || [plainStr length] == 0)
		return nil;

	NSData *utf8Data = [plainStr dataUsingEncoding:NSUTF8StringEncoding];
	if (!utf8Data || [utf8Data length] == 0)
		return nil;

	const std::string utf8(static_cast<const char *>([utf8Data bytes]), [utf8Data length]);
	const std::vector<uint8_t> utxt = clip_utxt::utf8_to_utxt_be(utf8);
	if (utxt.empty())
		return nil;

	return [NSData dataWithBytes:utxt.data() length:utxt.size()];
}

/*
 *  Convert RTF to Mac TEXT/styl
 */

static NSData *MacTEXTAndStylDataFromPasteboard(NSPasteboard *pboard, NSData **outStylData)
{
	NSMutableAttributedString *aStr;

	NSArray *objs = [pboard readObjectsForClasses:[NSArray arrayWithObject:[NSAttributedString class]] options:nil];

	if ([objs count]) {
		aStr = [[objs objectAtIndex:0] mutableCopy];
	} else {
		objs = [pboard readObjectsForClasses:[NSArray arrayWithObject:[NSString class]] options:nil];

		if (![objs count])
			return nil;

		aStr = [[NSMutableAttributedString alloc] initWithString:[objs objectAtIndex:0]];
	}

	// fix line endings
	[[aStr mutableString] replaceOccurrencesOfString:@"\n" withString:@"\r" options:NSLiteralSearch range:NSMakeRange(0, [[aStr mutableString] length])];

	NSData *stylData = nil;
	NSData *textData = ConvertToMacTEXTAndStyl(aStr, &stylData);

	[aStr release];

	if (outStylData)
		*outStylData = stylData;

	return textData;
}

/*
 *	Initialization
 */

void ClipInit(void)
{
	if (PrefsFindBool("noclipboard")) {
		g_pboard = nil;
		fprintf(stderr, "[CLIPBOARD] host sharing disabled by noclipboard\n");
	} else {
		// #3741: test-only override. The general pasteboard is host-global (the
		// person at the Mac, every agent and every lane share it), so the clipboard
		// lane points the emulator at a private named pasteboard and never touches
		// the user's clipboard. Unset (the product default) keeps generalPasteboard.
		// Bound: the name must be 1..64 chars of [A-Za-z0-9._-]; anything else
		// refuses the override and disables sharing rather than falling back to
		// the general pasteboard a test thought it had avoided.
		const char *name = getenv("NS_CLIPBOARD_PASTEBOARD_NAME");
		if (name && *name) {
			bool ok = strlen(name) <= 64;
			for (const char *c = name; ok && *c; ++c)
				ok = isalnum((unsigned char)*c) || *c == '.' || *c == '_' || *c == '-';
			if (ok) {
				g_pboard = [[NSPasteboard pasteboardWithName:[NSString stringWithUTF8String:name]] retain];
				fprintf(stderr, "[CLIPBOARD] host sharing enabled pasteboard=named:%s (NS_CLIPBOARD_PASTEBOARD_NAME)\n", name);
			} else {
				g_pboard = nil;
				fprintf(stderr, "[CLIPBOARD] host sharing disabled: NS_CLIPBOARD_PASTEBOARD_NAME refused (expected 1..64 of [A-Za-z0-9._-])\n");
			}
		} else {
			g_pboard = [[NSPasteboard generalPasteboard] retain];
			fprintf(stderr, "[CLIPBOARD] host sharing enabled pasteboard=general\n");
		}
		if (!g_pboard) {
			D(bug("could not create Pasteboard\n"));
		}
	}

	g_macScrap = [[NSMutableDictionary alloc] init];
}


/*
 *	Deinitialization
 */

void ClipExit(void)
{
	[g_pboard release];
	g_pboard = nil;

	[g_macScrap release];
	g_macScrap = nil;
}

/*
 *  Convert an NSImage to PICT format.
 */

static NSData *ConvertImageToPICT(NSImage *image) {
	if ([[image representations] count] == 0) {
		return nil;
	}

	NSImageRep *rep = [[image representations] objectAtIndex:0];
	NSUInteger width;
	NSUInteger height;

	if ([rep isKindOfClass:[NSBitmapImageRep class]]) {
		width = [rep pixelsWide];
		height = [rep pixelsHigh];
	} else {
		width = lrint([image size].width);
		height = lrint([image size].height);
	}

	// ConvertRGBAToPICT takes 16-bit dimensions, so a larger image would be
	// silently truncated on the way in and converted from the wrong geometry.
	// Offer no PICT flavour for an image the format cannot describe.
	if (width == 0 || height == 0 || width > PICT_MAX_WIDTH || height > PICT_MAX_HEIGHT)
		return nil;

	// create a new bitmap image rep in our desired format, following the advice here:
	// https://developer.apple.com/library/mac/#releasenotes/Cocoa/AppKitOlderNotes.html#X10_6Notes

	NSBitmapImageRep *bitmap = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
																	   pixelsWide:width
																	   pixelsHigh:height
																	bitsPerSample:8
																  samplesPerPixel:4
																		 hasAlpha:YES
																		 isPlanar:NO
																   colorSpaceName:NSCalibratedRGBColorSpace
																	  bytesPerRow:width * 4
																	 bitsPerPixel:32];

	[NSGraphicsContext saveGraphicsState];
	[NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:bitmap]];
	[rep draw];
	[NSGraphicsContext restoreGraphicsState];

	unsigned char *rgba = [bitmap bitmapData];

	long bufSize = ConvertRGBAToPICT(NULL, 0, rgba, width, height);

	NSData *pictData = nil;

	if (bufSize > 0) {
		uint8_t *buf = (uint8_t *)malloc(bufSize);

		// A large host image can ask for hundreds of MB; with no buffer the
		// converter would write through NULL, so offer no PICT flavour instead.
		if (buf != NULL) {
			long pictSize = ConvertRGBAToPICT(buf, bufSize, rgba, width, height);

			if (pictSize > 0)
				pictData = [NSData dataWithBytes:buf length:pictSize];

			free(buf);
		}
	}

	[bitmap release];

	return pictData;
}

/*
 *  Convert any images that may be on the clipboard to PICT format if possible.
 */

static NSData *MacPICTDataFromPasteboard(NSPasteboard *pboard)
{
	// check if there's any PICT data on the pasteboard
	NSData *pictData = DataFromPasteboard(pboard, (NSString *)kUTTypePICT);

	if (pictData)
		return pictData;

	// now check to see if any images on the pasteboard have PICT representations
	NSArray *objs = [pboard readObjectsForClasses:[NSArray arrayWithObject:[NSImage class]] options:nil];

	for (NSImage *eachImage in objs) {
		for (NSImageRep *eachRep in [eachImage representations]) {

			if ([eachRep isKindOfClass:[NSPICTImageRep class]])
				return [(NSPICTImageRep *)eachRep PICTRepresentation];
		}
	}

	// Give up and perform the conversion ourselves
	if ([objs count])
		return ConvertImageToPICT([objs objectAtIndex:0]);

	// If none of that worked, sorry, we're out of options
	return nil;
}

/*
 *  Stage one flavour for the guest (#3741)
 *
 *  This used to allocate guest memory and call PutScrap as nested Execute68k
 *  calls from inside the GetScrap EmulOp. Now it only records the bytes; the
 *  GetScrap ROM stub copies them into a guest block and calls PutScrap itself
 *  at depth 1 (scrap_import_stub_bytes.hpp).
 */

static bool StageDataForMacClipboard(NSData *pbData, uint32_t type)
{
	if (pbData == nil)
		return false;
	return g_import.add(type, [pbData bytes], [pbData length]);
}

/*
 *  Take all the data on host pasteboard and convert it to something the Mac understands if possible
 */

static void ConvertHostPasteboardToMacScrap()
{
	D(bug("ConvertHostPasteboardToMacScrap\n"));

	NSData *stylData = nil;
	NSData *textData = MacTEXTAndStylDataFromPasteboard(g_pboard, &stylData);

	if (textData) {
		if (stylData && [stylData length] > 2 && StageDataForMacClipboard(stylData, TYPE_STYL))
			g_import_bytes[1] = [stylData length];

		if (StageDataForMacClipboard(textData, TYPE_TEXT))
			g_import_bytes[0] = [textData length];
	}

	// Emit big-endian UTF-16 ('utxt', no BOM) alongside 'TEXT'/'styl' without
	// re-zeroing so Unicode-aware Mac OS 9 apps receive lossless Unicode while
	// MacRoman-only apps (e.g. SimpleText) continue receiving 'TEXT'/'styl'.
	NSData *utxtData = MacUTXTDataFromPasteboard(g_pboard);
	if (utxtData && StageDataForMacClipboard(utxtData, TYPE_UTXT))
		g_import_bytes[2] = [utxtData length];

	NSData *pictData = MacPICTDataFromPasteboard(g_pboard);

	if (pictData && StageDataForMacClipboard(pictData, TYPE_PICT))
		g_import_bytes[3] = [pictData length];

	for (NSString *eachType in [g_pboard types]) {
		if (UTTypeConformsTo((CFStringRef)eachType, kUTTypeText)) {
			// text types are already handled
			continue;
		}

		if (UTTypeConformsTo((CFStringRef)eachType, kUTTypeImage)) {
			// image types are already handled
			continue;
		}

		uint32_t type = FlavorForUTI(eachType);

		// skip text/utxt/ut16/styl/ustl as well; those fall under text, which is handled already
		if (!type || type == TYPE_TEXT || type == TYPE_UTXT || type == TYPE_UT16 || type == TYPE_STYL || type == TYPE_USTL)
			continue;

		if (StageDataForMacClipboard(DataFromPasteboard(g_pboard, eachType), type))
			g_import_other++;
	}
}

/*
 *  Take all the data on the Mac clipbord and convert it to something the host pasteboard understands if possible
 */

static void ConvertMacScrapToHostPasteboard()
{
	D(bug("ConvertMacScrapToHostPasteboard\n"));

	[g_pboard clearContents];

	NSData *utxtData = [g_macScrap objectForKey:[NSNumber numberWithInteger:TYPE_UTXT]];
	if (!utxtData)
		utxtData = [g_macScrap objectForKey:[NSNumber numberWithInteger:TYPE_UT16]];
	NSData *textData = [g_macScrap objectForKey:[NSNumber numberWithInteger:TYPE_TEXT]];
	NSData *stylData = [g_macScrap objectForKey:[NSNumber numberWithInteger:TYPE_STYL]];

	if (utxtData || textData) {
		AUTORELEASE_POOL {
			std::string utxtUtf8;
			if (utxtData && [utxtData length] >= 2) {
				utxtUtf8 = clip_utxt::utxt_be_to_utf8(
					static_cast<const uint8_t *>([utxtData bytes]), [utxtData length]);
			}

			NSMutableAttributedString *macTextAttr = BuildNormalizedMacTEXTAndStyl(textData, stylData);
			std::string textUtf8;
			if (macTextAttr) {
				NSData *textUtf8Data = [[macTextAttr string] dataUsingEncoding:NSUTF8StringEncoding];
				if (textUtf8Data && [textUtf8Data length] > 0) {
					textUtf8.assign(static_cast<const char *>([textUtf8Data bytes]), [textUtf8Data length]);
				}
			}

			const bool hasStyl = (stylData != nil && [stylData length] > 2);
			const clip_utxt::ClipTextSource choice = clip_utxt::choose_clip_text_source(
				utxtData != nil, utxtUtf8, macTextAttr != nil, textUtf8, hasStyl);

			if (choice == clip_utxt::ClipTextSource::TextAndStyl && macTextAttr) {
				[g_pboard writeObjects:[NSArray arrayWithObject:macTextAttr]];
			} else if (choice == clip_utxt::ClipTextSource::Utxt) {
				NSString *utxtStr = [[NSString alloc] initWithBytes:utxtUtf8.data()
															 length:utxtUtf8.size()
														   encoding:NSUTF8StringEncoding];
				if (utxtStr) {
					[g_pboard writeObjects:[NSArray arrayWithObject:utxtStr]];
					[utxtStr release];
				} else if (macTextAttr) {
					[g_pboard writeObjects:[NSArray arrayWithObject:macTextAttr]];
				}
			}
		}
	}

	for (NSNumber *eachTypeNum in g_macScrap) AUTORELEASE_POOL {
		uint32_t eachType = [eachTypeNum integerValue];

		if (eachType == TYPE_TEXT || eachType == TYPE_STYL || eachType == TYPE_UTXT || eachType == TYPE_UT16 || eachType == TYPE_USTL)
			continue;

		NSData *pbData = [g_macScrap objectForKey:eachTypeNum];

		if (pbData) {
			NSString *typeStr = UTIForFlavor(eachType);

			if (!typeStr)
				continue;

			[g_pboard setData:pbData forType:typeStr];
		}
	}
}

/*
 *  Host half of the GetScrap staged-import stub (#3741; clip.h)
 *
 *  Call order per GetScrap, all from OP_GET_SCRAP and all host-only:
 *    STAGE -> [stub: ScriptUtil x2] -> CONVERT -> [stub: ZeroScrap]
 *    -> { NEXT -> [stub: NewPtrSysClear] -> FILL -> [stub: PutScrap] -> DONE
 *         -> [stub: DisposePtr] }* -> NEXT(0) -> FINISH
 *  The guest-visible order is the one the nested version produced: the scrap
 *  is zeroed, then each flavour is put. What changed is who calls: the stub,
 *  at the trap's depth, with interrupts live.
 */

bool ClipImportStage(uint32 guest_a5, uint32 guest_sp, uint32 guest_ticks)
{
	if (!g_pboard)
		return false;
	const clip_import::Owner now = {guest_a5, guest_sp, guest_ticks};
	switch (clip_import::stage_verdict(g_import_active || g_import_pending, g_import_owner, now)) {
	case clip_import::StageVerdict::nested: {
		// GetScrap from inside the replay (not expected: the Scrap Manager does
		// not call GetScrap from ZeroScrap/PutScrap). Never start a second one.
		static unsigned nested = 0;
		if (++nested <= 4)
			fprintf(stderr, "[CLIPBOARD] host import: GetScrap re-entered during a replay; not staged\n");
		return false;
	}
	case clip_import::StageVerdict::stale: {
		// The earlier replay never reached FINISH and its frame is gone (see
		// clip_import_queue.h). Drop it so this and later GetScraps import again.
		// Bound: 8 lines; sizes and counts only.
		static unsigned stale = 0;
		if (++stale <= 8)
			fprintf(stderr, "[CLIPBOARD] host import: earlier replay abandoned before FINISH "
			        "(change_count=%ld, %s, %lu staged); state reset\n",
			        (long)g_import_change_count, g_import_active ? "replaying" : "staged",
			        (unsigned long)g_import.size());
		g_import_active = false;
		g_import_pending = false;
		g_import.clear();
		break;
	}
	case clip_import::StageVerdict::start:
		break;
	}
	AUTORELEASE_POOL {
		const NSInteger cc = [g_pboard changeCount];
		if (cc > g_pb_change_count) {
			g_import_change_count = cc;
			g_import_pending = true;
			g_import_owner = now;
		}
	}
	return g_import_pending;
}

uint32 ClipImportConvert(int32 sys_script, int32 region)
{
	if (!g_pboard || !g_import_pending)
		return 0;
	g_import_pending = false;
	g_import_active = true;
	g_import.clear();
	memset(g_import_bytes, 0, sizeof(g_import_bytes));
	g_import_other = 0;
	// The stub zeroes the guest scrap next, as the nested version did first.
	[g_macScrap removeAllObjects];

	g_stage_sys_script = sys_script;
	g_stage_region = region;
	g_clip_staging = true;
	AUTORELEASE_POOL {
		ConvertHostPasteboardToMacScrap();
	}
	g_clip_staging = false;
	// Mark this change imported now, so a GetScrap during the replay (or a
	// failed one) cannot stage the same change again.
	g_pb_change_count = g_import_change_count;
	return (uint32)g_import.size();
}

uint32 ClipImportNextLength(void)
{
	return g_import_active ? g_import.next_length() : 0;
}

const uint8 *ClipImportCurrent(uint32 *type, uint32 *length)
{
	const clip_import::Item *it = g_import_active ? g_import.current() : NULL;
	*type = it ? it->type : 0;
	*length = it ? (uint32)it->bytes.size() : 0;
	return it ? &it->bytes[0] : NULL;
}

void ClipImportFilled(bool copied, bool allocated)
{
	if (!g_import_active)
		return;
	const clip_import::Item *it = g_import.current();
	if (copied && it) {
		// Keep the export-side view of the scrap in step with what the guest now
		// holds, as WriteDataToMacClipboard did after its nested PutScrap.
		AUTORELEASE_POOL {
			[g_macScrap setObject:[NSData dataWithBytes:&it->bytes[0] length:it->bytes.size()]
			              forKey:[NSNumber numberWithInteger:it->type]];
		}
	}
	g_import.filled(copied, allocated);
}

void ClipImportPutResult(int32 err)
{
	if (g_import_active)
		g_import.put_result(err);
}

void ClipImportFinish(void)
{
	if (!g_import_active)
		return;
	g_import_active = false;
	const clip_import::Stats &s = g_import.stats();
	// #3741: one receipt per completed import (bounded), so a lane can tell an
	// import that returned from one that never did. Sizes and counts only,
	// never contents. The fields after other= are new with the staged replay.
	// Bound: 64 receipts keep a long interactive session from growing boot.log
	// without limit; a lane makes a handful of imports. Past the cap one marker
	// line says receipts stopped, so a missing receipt is not read as a hang.
	static unsigned imports = 0;
	if (++imports <= 64)
		fprintf(stderr, "[CLIPBOARD] host import #%u change_count=%ld text=%lu styl=%lu utxt=%lu pict=%lu other=%u "
		        "staged=%lu put=%u put_err=%u skipped=%u echo_swallowed=%u depth=stub\n",
		        imports, (long)g_import_change_count, g_import_bytes[0], g_import_bytes[1],
		        g_import_bytes[2], g_import_bytes[3], g_import_other, (unsigned long)g_import.size(),
		        s.put_ok, s.put_failed, s.skipped_alloc + s.skipped_fill, s.swallowed);
	else if (imports == 65)
		fprintf(stderr, "[CLIPBOARD] host import receipts suppressed after 64 imports (later imports still run)\n");
	g_import.clear();
}

/*
 *  ZeroScrap() is called before a Mac application writes to the clipboard; clears out the previous contents
 */

void ZeroScrap()
{
	D(bug("ZeroScrap\n"));

	// Defer clearing the host pasteboard until the Mac tries to put something on it.
	// This prevents us from clearing the pasteboard when ZeroScrap() is called during startup.
	// The import replay's own ZeroScrap lands here too and leaves the same state
	// the nested version did (#3741).
	should_clear = true;
}

/*
 *	Mac application wrote to clipboard
 */

void PutScrap(uint32_t type, void *scrap, int32_t length)
{
	D(bug("PutScrap type %4.4s, data %p, length %ld\n", (char *)&type, scrap, (long)length));

	AUTORELEASE_POOL {
		if (!g_pboard)
			return;

		// #3741 echo guard: the import replay's own PutScrap of exactly the item
		// FILL just copied is not exported back to the host (that would bump the
		// changeCount and re-import). Any other PutScrap exports as before.
		if (g_import.consume_put(type, length))
			return;

		if (length <= 0)
			return;

		if (should_clear) {
			[g_macScrap removeAllObjects];
			should_clear = false;
		}

		NSData *pbData = [NSData dataWithBytes:scrap length:length];
		if (!pbData)
			return;

		[g_macScrap setObject:pbData forKey:[NSNumber numberWithInteger:type]];

		ConvertMacScrapToHostPasteboard();

		// So that our PutScrap() patch won't bounce the data we just wrote back to the Mac clipboard
		g_pb_change_count = [g_pboard changeCount];
	}
}
