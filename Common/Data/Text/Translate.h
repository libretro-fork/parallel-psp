/* The texts for the player in their language, for C. I18n.h has them for C++. */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Of the category for errors. text itself if there is no other. Good until the language changes. */
const char *translate_error(const char *text);

#ifdef __cplusplus
}
#endif
