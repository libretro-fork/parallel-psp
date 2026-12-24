#include "Common/Common.h"
#include "Common/Log.h"
#include "Common/System/OSD.h"

void OSDMessage(OSDType type, std::string_view text, std::string_view text2) {
	if (text.empty())
		return;
	INFO_LOG(Log::UI, "OSD: %.*s (%.*s)", STR_VIEW(text), STR_VIEW(text2));
}
