#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include "Common/LogC.h"
#include "Common/System/OSD.h"

void osd_message(const char *text, const char *detail)
{
	osd_message_n(text, (int)strlen(text), detail, (int)strlen(detail));
}

void osd_message_about(const char *text, const char *what)
{
	const char *place = strstr(text, "%1");
	char message[512];

	if (place)
		snprintf(message, sizeof(message), "%.*s%s%s", (int)(place - text), text, what, place + 2);
	osd_message(place ? message : text, "");
}

void osd_message_n(const char *text, int len, const char *detail, int detail_len)
{
	if (len > 0)
		INFO_LOG(LOG_UI, "OSD: %.*s (%.*s)", len, text, detail_len, detail);
}
