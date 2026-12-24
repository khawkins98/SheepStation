/*
 * pict.h - convert an image to PICT.
 *
 * Currently creates a bitmap PICT resource; vector graphics are not preserved.
 *
 * By Charles Srstka.
 *
 * Public Domain. Do with it as you wish.
 *
 */

#ifdef __cplusplus
extern "C" {
#endif

/*
 * ConvertRGBAToPICT
 *
 * Converts image data, in 32-bit RGBA format, to PICT.
 * Calling it first with NULL for the buffer will cause it to return a suggested buffer size.
 * Returns the number of bytes actually written, or negative if something went wrong.
 * However, this usually just means the buffer wasn't large enough.
 * Also negative for an empty image or one larger than PICT_MAX_WIDTH x PICT_MAX_HEIGHT.
 */

/*
 * Largest image ConvertRGBAToPICT accepts.  These are format limits, not
 * policy: a PixMap's rowBytes field has 14 usable bits (the top two are
 * flags), so 4 bytes per pixel allows at most 4095 pixels per row, and
 * QuickDraw rectangle coordinates are signed 16-bit.  Anything larger cannot
 * be described by the header and is refused with a negative return.
 */
#define PICT_MAX_WIDTH	4095
#define PICT_MAX_HEIGHT	32767

ssize_t ConvertRGBAToPICT(uint8_t *buf, unsigned long bufSize, uint8_t *rgbaPixels, uint16_t width, uint16_t height);

#ifdef __cplusplus
}
#endif
