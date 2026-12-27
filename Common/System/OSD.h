/* What the core has to say to the player goes to the frontend's log. */

#pragma once

#ifdef __cplusplus
#include <string_view>
extern "C" {
#endif

/* detail can be "". */
void osd_message(const char *text, const char *detail);
/* The text has %1 where that goes. */
void osd_message_about(const char *text, const char *what);
void osd_message_n(const char *text, int len, const char *detail, int detail_len);
/* One of those about the network, in the player's language. detail can be "". */
void osd_message_translated(const char *text, const char *detail);

#ifdef __cplusplus
}

enum class OSDType {
	MESSAGE_INFO,
	MESSAGE_SUCCESS,
	MESSAGE_WARNING,
	MESSAGE_ERROR,
};

inline void OSDMessage(OSDType type, std::string_view text, std::string_view text2 = std::string_view()) {
	osd_message_n(text.data(), (int)text.size(), text2.data(), (int)text2.size());
}
#endif
