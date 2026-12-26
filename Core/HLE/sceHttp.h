/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Based on https://docs.vitasdk.org/group__SceHttpUser.html,
 * https://uofw.github.io/uofw/lib__http_8h_source.html, https://uofw.github.io/uofw/lib__https_8h_source.html and
 * https://github.com/vitasdk/vita-headers/blob/master/include/psp2/net/http.h
 * If http isn't loaded (seems unlikely), most functions should return SCE_KERNEL_ERROR_LIBRARY_NOTFOUND */
#define SCE_HTTP_ERROR_BEFORE_INIT                    0x80431001u
#define SCE_HTTP_ERROR_NOT_SUPPORTED                  0x80431004u
#define SCE_HTTP_ERROR_ALREADY_INITED                 0x80431020u
#define SCE_HTTP_ERROR_BUSY                           0x80431021u
#define SCE_HTTP_ERROR_OUT_OF_MEMORY                  0x80431022u
#define SCE_HTTP_ERROR_NOT_FOUND                      0x80431025u
#define SCE_HTTP_ERROR_UNKNOWN_SCHEME                 0x80431061u
#define SCE_HTTP_ERROR_NETWORK                        0x80431063u
#define SCE_HTTP_ERROR_BAD_RESPONSE                   0x80431064u
#define SCE_HTTP_ERROR_BEFORE_SEND                    0x80431065u
#define SCE_HTTP_ERROR_AFTER_SEND                     0x80431066u
#define SCE_HTTP_ERROR_TIMEOUT                        0x80431068u
#define SCE_HTTP_ERROR_UNKOWN_AUTH_TYPE               0x80431069u
#define SCE_HTTP_ERROR_INVALID_VERSION                0x8043106Au
#define SCE_HTTP_ERROR_UNKNOWN_METHOD                 0x8043106Bu
#define SCE_HTTP_ERROR_READ_BY_HEAD_METHOD            0x8043106Fu
#define SCE_HTTP_ERROR_NOT_IN_COM                     0x80431070u
#define SCE_HTTP_ERROR_NO_CONTENT_LENGTH              0x80431071u
#define SCE_HTTP_ERROR_CHUNK_ENC                      0x80431072u
#define SCE_HTTP_ERROR_TOO_LARGE_RESPONSE_HEADER      0x80431073u
#define SCE_HTTP_ERROR_SSL                            0x80431075u
#define SCE_HTTP_ERROR_INSUFFICIENT_HEAPSIZE          0x80431077u
#define SCE_HTTP_ERROR_BEFORE_COOKIE_LOAD             0x80431078u
#define SCE_HTTP_ERROR_ABORTED                        0x80431080u
#define SCE_HTTP_ERROR_UNKNOWN                        0x80431081u
#define SCE_HTTP_ERROR_INVALID_ID                     0x80431100u
#define SCE_HTTP_ERROR_OUT_OF_SIZE                    0x80431104u
#define SCE_HTTP_ERROR_INVALID_VALUE                  0x804311FEu
#define SCE_HTTP_ERROR_PARSE_HTTP_NOT_FOUND           0x80432025u
#define SCE_HTTP_ERROR_PARSE_HTTP_INVALID_RESPONSE    0x80432060u
#define SCE_HTTP_ERROR_PARSE_HTTP_INVALID_VALUE       0x804321FEu
#define SCE_HTTP_ERROR_INVALID_URL                    0x80433060u
#define SCE_HTTP_ERROR_RESOLVER_EPACKET               0x80436001u
#define SCE_HTTP_ERROR_RESOLVER_ENODNS                0x80436002u
#define SCE_HTTP_ERROR_RESOLVER_ETIMEDOUT             0x80436003u
#define SCE_HTTP_ERROR_RESOLVER_ENOSUPPORT            0x80436004u
#define SCE_HTTP_ERROR_RESOLVER_EFORMAT               0x80436005u
#define SCE_HTTP_ERROR_RESOLVER_ESERVERFAILURE        0x80436006u
#define SCE_HTTP_ERROR_RESOLVER_ENOHOST               0x80436007u
#define SCE_HTTP_ERROR_RESOLVER_ENOTIMPLEMENTED       0x80436008u
#define SCE_HTTP_ERROR_RESOLVER_ESERVERREFUSED        0x80436009u
#define SCE_HTTP_ERROR_RESOLVER_ENORECORD             0x8043600Au
#define SCE_HTTPS_ERROR_OUT_OF_MEMORY                 0x80435022u
#define SCE_HTTPS_ERROR_CERT                          0x80435060u
#define SCE_HTTPS_ERROR_HANDSHAKE                     0x80435061u
#define SCE_HTTPS_ERROR_IO                            0x80435062u
#define SCE_HTTPS_ERROR_INTERNAL                      0x80435063u
#define SCE_HTTPS_ERROR_PROXY                         0x80435064u

void __HttpShutdown(void);

void Register_sceHttp(void);

#ifdef __cplusplus
}
#endif
