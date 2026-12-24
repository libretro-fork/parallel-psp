#pragma once

#include <string_view>

// What the core has to say to the player goes to the frontend's log.
enum class OSDType {
	MESSAGE_INFO,
	MESSAGE_SUCCESS,
	MESSAGE_WARNING,
	MESSAGE_ERROR,
	MESSAGE_ERROR_DUMP,
	MESSAGE_FILE_LINK,
	MESSAGE_CENTERED_WARNING,
	MESSAGE_CENTERED_ERROR,
	STATUS_ICON,
};

void OSDMessage(OSDType type, std::string_view text, std::string_view text2 = std::string_view());
