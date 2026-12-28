/* The texts for the player in their language. */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* "en_US": the assets have a file for each. The texts of before stay good until translate_unload(). If there is no
 * file for it they stay in use too. */
void translate_load(const char *language);
/* No other thread uses any then. */
void translate_unload(void);

/* Of the category for errors. text itself if there is no other. */
const char *translate_error(const char *text);
/* The same for a text that has a name. */
const char *translate_error_named(const char *name, const char *text);
/* The dialogs a game opens. text may be NULL if it's the name. */
const char *translate_dialog(const char *name, const char *text);
/* About the core itself */
const char *translate_system(const char *text);
/* The two of these have a name, and text may be NULL as well. */
const char *translate_graphics(const char *name, const char *text);
const char *translate_screen(const char *name, const char *text);

#ifdef __cplusplus
}
#endif
