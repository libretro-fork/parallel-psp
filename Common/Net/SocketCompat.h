#pragma once

#include "ppsspp_config.h"

/* The platform's sockets are libretro-common's business; this adds one set of error names, and
 * what only this core needs. */
#if PPSSPP_PLATFORM(WINDOWS)
#ifndef _CRT_NO_POSIX_ERROR_CODES
#define _CRT_NO_POSIX_ERROR_CODES
#endif
#include "Common/CommonWindows.h"
#include <io.h>
#include <time.h>
#endif
#include <net/net_compat.h>
#if !PPSSPP_PLATFORM(WINDOWS)
#include <sys/ioctl.h>
#include <net/if.h>
#if !PPSSPP_PLATFORM(SWITCH)
#include <sys/mman.h>
#include <ifaddrs.h>
#endif
#endif
#include <fcntl.h>
#include <errno.h>

#include <boolean.h>
#include <retro_inline.h>

#if defined(HAVE_LIBNX) || PPSSPP_PLATFORM(SWITCH)
#undef __BSD_VISIBLE
#define __BSD_VISIBLE 1
#define TCP_MAXSEG 2
#include <netdb.h>
#include "Common/SwitchHeader.h"
/* Missing include, *shrugs* */
#ifdef __cplusplus
extern "C"
#endif
struct hostent *gethostbyname(const char *name);
#endif /* defined(HAVE_LIBNX) || PPSSPP_PLATFORM(SWITCH) */

#if PPSSPP_PLATFORM(SWITCH) && !defined(INADDR_NONE)
/* Missing toolchain define */
#define INADDR_NONE 0xFFFFFFFF
#endif

/* TODO: move this to some common set */
#if PPSSPP_PLATFORM(WINDOWS)
#ifdef ESHUTDOWN
#error This should not be defined. _CRT_NO_POSIX_ERROR_CODES not set in your project?
#endif
/* The C library's own numbers. Its headers that have them are included above. */
#undef ESHUTDOWN
#undef ECONNABORTED
#undef ECONNRESET
#undef ECONNREFUSED
#undef ENETUNREACH
#undef ENOTCONN
#undef EBADF
#undef EAGAIN
#undef ENOBUFS
#undef EWOULDBLOCK
#undef EINPROGRESS
#undef EISCONN
#undef EALREADY
#undef ETIMEDOUT
#undef EOPNOTSUPP
#undef ENOTSOCK
#undef EPROTONOSUPPORT
#undef ESOCKTNOSUPPORT
#undef EPFNOSUPPORT
#undef EAFNOSUPPORT
#undef EINTR
#undef EACCES
#undef EFAULT
#undef EINVAL
#undef ENOSPC
#undef EHOSTDOWN
#undef EADDRINUSE
#undef EADDRNOTAVAIL
#undef EHOSTUNREACH
#undef ENETDOWN
#define socket_errno WSAGetLastError()
#define ESHUTDOWN WSAESHUTDOWN
#define ECONNABORTED WSAECONNABORTED
#define ECONNRESET WSAECONNRESET
#define ECONNREFUSED WSAECONNREFUSED
#define ENETUNREACH WSAENETUNREACH
#define ENOTCONN WSAENOTCONN
#define EBADF WSAEBADF
#define EAGAIN WSAEWOULDBLOCK  /* EAGAIN does not match WSAETRY_AGAIN, that's only for DNS. WSAEWOULDBLOCK is the closest match for EAGAIN on Windows. */
#define ENOBUFS WSAENOBUFS
#define EWOULDBLOCK WSAEWOULDBLOCK
#define EINPROGRESS WSAEWOULDBLOCK
#define EISCONN WSAEISCONN
#define EALREADY WSAEALREADY
#define ETIMEDOUT WSAETIMEDOUT
#define EOPNOTSUPP WSAEOPNOTSUPP
#define ENOTSOCK WSAENOTSOCK
#define EPROTONOSUPPORT WSAEPROTONOSUPPORT
#define ESOCKTNOSUPPORT WSAESOCKTNOSUPPORT
#define EPFNOSUPPORT WSAEPFNOSUPPORT
#define EAFNOSUPPORT WSAEAFNOSUPPORT
#define EINTR WSAEINTR
#define EACCES WSAEACCES
#define EFAULT WSAEFAULT
#define EINVAL WSAEINVAL
#define ENOSPC ERROR_INVALID_PARAMETER
#define EHOSTDOWN WSAEHOSTDOWN
#define EADDRINUSE WSAEADDRINUSE
#define EADDRNOTAVAIL WSAEADDRNOTAVAIL
#define EHOSTUNREACH WSAEHOSTUNREACH
#define ENETDOWN WSAENETDOWN
static INLINE bool connectInProgress(int errcode) { return (errcode == WSAEWOULDBLOCK || errcode == WSAEINPROGRESS || errcode == WSAEALREADY || errcode == WSAEINVAL); } /* WSAEINVAL should be treated as WSAEALREADY during connect for backward-compatibility with Winsock 1.1 */
static INLINE bool isDisconnected(int errcode) { return (errcode == WSAECONNRESET || errcode == WSAECONNABORTED || errcode == WSAESHUTDOWN); }
#else
#define socket_errno errno
#define SOCKET int
#define INVALID_SOCKET -1
#define SOCKET_ERROR -1
#define closesocket close
#ifndef ESHUTDOWN
#define ESHUTDOWN ENETDOWN
#endif
static INLINE bool connectInProgress(int errcode) { return (errcode == EAGAIN || errcode == EWOULDBLOCK || errcode == EINPROGRESS || errcode == EALREADY); }
static INLINE bool isDisconnected(int errcode) { return (errcode == EPIPE || errcode == ECONNRESET || errcode == ECONNABORTED || errcode == ESHUTDOWN); }
#endif

#ifndef SD_RECEIVE
#define SD_RECEIVE SHUT_RD /* 0x00 */
#endif

#ifndef SD_BOTH
#define SD_BOTH SHUT_RDWR /* 0x02 */
#endif

#ifndef MSG_NOSIGNAL
/* Default value to 0x00 (do nothing) in systems where it's not supported. */
#define MSG_NOSIGNAL 0x00
#endif

#ifdef ERROR
#undef ERROR
#endif
