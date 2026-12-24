/*
  Basic UTF-8 manipulation routines
  by Jeff Bezanson
  placed in the public domain Fall 2005

  This code is designed to provide the utilities you need to manipulate
  UTF-8 as an internal string encoding. These functions do not perform the
  error checking normally needed when handling UTF-8 data, so if you happen
  to be from the Unicode Consortium you will want to flay me alive.
  I do this because error checking can be performed at the boundaries (I/O),
  with these routines reserved for higher performance on data known to be
  valid.
*/

#include "Common/Data/Encoding/Utf8Char.h"

/* is start of UTF sequence */
#define IS_UTF(c) (((c) & 0xC0) != 0x80)

int u8_wc_toutf8(char *dest, uint32_t ch)
{
	if (ch < 0x80)
	{
		dest[0] = (char)ch;
		return 1;
	}
	if (ch < 0x800)
	{
		dest[0] = (char)((ch >> 6) | 0xC0);
		dest[1] = (char)((ch & 0x3F) | 0x80);
		return 2;
	}
	if (ch < 0x10000)
	{
		dest[0] = (char)((ch >> 12) | 0xE0);
		dest[1] = (char)(((ch >> 6) & 0x3F) | 0x80);
		dest[2] = (char)((ch & 0x3F) | 0x80);
		return 3;
	}
	if (ch < 0x110000)
	{
		dest[0] = (char)((ch >> 18) | 0xF0);
		dest[1] = (char)(((ch >> 12) & 0x3F) | 0x80);
		dest[2] = (char)(((ch >> 6) & 0x3F) | 0x80);
		dest[3] = (char)((ch & 0x3F) | 0x80);
		return 4;
	}
	return 0;
}

uint32_t u8_nextchar(const char *s, int *index, size_t size)
{
	static const uint32_t offsets[6] = {
		0x00000000, 0x00003080, 0x000E2080, 0x03C82080, 0xFA082080, 0x82082080
	};
	uint32_t ch = 0;
	int length  = 0;
	int i       = *index;

	/* Max valid UTF-8 is 4 bytes, offsets has 6. */
	do
	{
		ch = (ch << 6) + (unsigned char)s[i++];
		length++;
	} while (length < 6 && (size_t)i < size && s[i] && !IS_UTF(s[i]));
	*index = i;
	return ch - offsets[length - 1];
}

void u8_inc(const char *s, int *i)
{
	int n;

	for (n = 0; n < 4; n++)
	{
		(*i)++;
		if (n < 3 && IS_UTF(s[*i]))
			break;
	}
}

void u8_dec(const char *s, int *i)
{
	int n;

	for (n = 0; n < 4; n++)
	{
		(*i)--;
		if (n < 3 && IS_UTF(s[*i]))
			break;
	}
}
