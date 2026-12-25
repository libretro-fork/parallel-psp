/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef COMMON_SWITCH_HEADER_H
#define COMMON_SWITCH_HEADER_H

/* The Nintendo Switch's system library (libnx, libounce), for everything of the
 * core that needs it: with its names that the core has for other things out of
 * the way. C89. */
#ifdef __SWITCH__
#define Event _Event
#define Framebuffer _Framebuffer
#define Waitable _Waitable
#define Thread _Thread
#define ThreadContext _ThreadContext
#define decode_utf8 _nx_decode_utf8
#define encode_utf8 _nx_encode_utf8
#define decode_utf16 _nx_decode_utf16
#define encode_utf16 _nx_encode_utf16
#include <switch.h>
#undef Event
#undef Framebuffer
#undef Waitable
#undef Thread
#undef ThreadContext
#undef decode_utf8
#undef encode_utf8
#undef decode_utf16
#undef encode_utf16
#undef BIT
#endif

#endif
