#include <retro_posix_source.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <compat/msvc.h>

#include "Common/LogC.h"

static int log_impl(const char *format, ...)
{
	char text[2048];
	va_list args;

	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	/* The client ends its lines, and the log does that too. */
	text[strcspn(text, "\n")] = '\0';
	if (text[0])
		ERROR_LOG(LOG_sceNet, "%s", text);
	return 0;
}

int (*log_func)(const char *format, ...) = log_impl;
