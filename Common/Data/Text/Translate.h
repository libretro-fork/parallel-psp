/* The texts for the player in their language, for C. I18n.h has them for C++. */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Of the category for errors. text itself if there is no other. Good until the language changes. */
const char *translate_error(const char *text);
/* The same for a text that has a name. */
const char *translate_error_named(const char *name, const char *text);
/* The dialogs a game opens. text may be NULL if it's the name. */
const char *translate_dialog(const char *name, const char *text);
/* About the core itself */
const char *translate_system(const char *text);

#ifdef __cplusplus
}
#endif
