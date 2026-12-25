#include <string.h>

#include "Common/LogC.h"
#include "Common/System/OSD.h"

void osd_message(const char *text, const char *detail)
{
	osd_message_n(text, (int)strlen(text), detail, (int)strlen(detail));
}

void osd_message_n(const char *text, int len, const char *detail, int detail_len)
{
	if (len > 0)
		INFO_LOG(LOG_UI, "OSD: %.*s (%.*s)", len, text, detail_len, detail);
}
