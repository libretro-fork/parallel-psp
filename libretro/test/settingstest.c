/* What the core is set to and says: the options, the log, compat.ini, the languages, the texture shaders and the
 * memory stick's directories. With the assets' directory, and one to write in. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <signal.h>
#endif

#include <streams/file_stream.h>

#include "Common/Data/Format/IniRead.h"
#include "Common/Data/Text/Translate.h"
#include "Common/ExceptionHandler.h"
#include "Common/File/HostFile.h"
#include "Common/File/VFS/AssetC.h"
#include "Common/LogC.h"
#include "Common/System/OSD.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "Core/Util/PathC.h"
#include "GPU/Common/TextureShaderInfo.h"

static int failures;
#define CHECK(what) \
   do { if (!(what)) { printf("settingstest: line %d: %s\n", __LINE__, #what); failures++; } } while (0)

CoreParameter g_CoreParameter;
const char *PPSSPP_GIT_VERSION = "test";
bool system_can_jit(void) { return false; }

static char logged[4096];
static int logged_level;

static void on_log(int level, const char *channel, const char *text)
{
   logged_level = level;
   snprintf(logged, sizeof(logged), "%s:%s", channel, text);
}

static void test_log(void)
{
   char text[3001];

   ERROR_LOG(LOG_sceNet, "nobody hears this");
   CHECK(!logged[0]);
   log_set_output(on_log);
   WARN_LOG(LOG_sceNet, "%d of %s", 3, "them");
   CHECK(!strcmp(logged, "sceNet:3 of them\n") && logged_level == WARNING_LEVEL);
   DEBUG_LOG(LOG_sceNet, "%s", "details");
   CHECK(!strcmp(logged, "sceNet:3 of them\n"));
   /* Longer than its buffer */
   memset(text, 'x', sizeof(text));
   text[3000] = '\0';
   INFO_LOG(LOG_System, "%s!", text);
   CHECK(strlen(logged) == 7 + 3000 + 2 && !strcmp(logged + 7 + 2999, "x!\n"));
   log_set_output(NULL);
   logged[0] = '\0';
   ERROR_LOG(LOG_sceNet, "nor this");
   CHECK(!logged[0]);
   log_set_output(on_log);
}

static void test_ini(void)
{
   static const char text[] = "\xEF\xBB\xBFkey = before\r\n[One] ; more\r\n a = 1 # x\r\nb=\"2 # y\"\n;c=3\n#d=4\n=5\ne\\#f = g\\#h\n[Two]\n[Three]\nlast=line";
   static const char *const expected[][3] =
   {
      { "", "key", "before" }, { "One", "a", "1" }, { "One", "b", "2 # y" }, { "One", "e#f", "g#h" }, { "Three", "last", "line" }
   };
   ini_reader_t ini;
   char value[16];
   int i;

   ini_start(&ini, text);
   for (i = 0; i < 5; i++)
   {
      CHECK(ini_next(&ini));
      CHECK(!strcmp(ini.section, expected[i][0]) && !strcmp(ini.key, expected[i][1]) && !strcmp(ini.value, expected[i][2]));
      CHECK(ini_get(text, expected[i][0], expected[i][1], value, sizeof(value)) && !strcmp(value, expected[i][2]));
   }
   CHECK(!ini_next(&ini) && !ini_next(&ini));
}

static void test_compat(void)
{
   static const char text[] =
      "[VertexDepthRounding]\nULUS1 = true\nULUS2 = 1\n[unknown]\nULUS1 = true\n"
      "[hideisofiles]\nulus1 = True\nULUS1 = false\n[NullPageValid]\nALL = true\nULUS1 = false\n"
      "[SpriteBorderFix]\nULUS1 = 0.25\nULUS3 = much\nALL = true\n";
   const CompatFlags *flags = psp_compat_flags();
   char path[HOST_PATH_SIZE];

   compat_flags_load("NOGAME");
   CHECK(!flags->VertexDepthRounding && !flags->NullPageValid && flags->SpriteBorderFix == 0.0f);
   compat_flags_read(text, "ULUS1");
   CHECK(flags->VertexDepthRounding && flags->HideISOFiles && flags->NullPageValid && flags->SpriteBorderFix == 0.25f && !flags->PixelDepthRounding);
   compat_flags_load("NOGAME");
   compat_flags_read(text, "ULUS3");
   CHECK(!flags->VertexDepthRounding && !flags->HideISOFiles && flags->NullPageValid && flags->SpriteBorderFix == 0.0f);

   /* One that is in the assets, with the player's file on top */
   compat_flags_load("ULUS10511");
   CHECK(!flags->VertexDepthRounding);
   CHECK(psp_directory("SYSTEM", path, sizeof(path)));
   host_make_dir(path);
   CHECK(psp_directory("SYSTEM/compat.ini", path, sizeof(path)) && filestream_write_file(path, text, sizeof(text) - 1));
   compat_flags_load("ULUS2");
   CHECK(flags->VertexDepthRounding && !flags->HideISOFiles);
   host_delete_file(path);
   compat_flags_load("ULUS2");
   CHECK(!flags->VertexDepthRounding);
}

static void test_languages(void)
{
   const char *german;

   CHECK(!strcmp(translate_dialog("Yes", NULL), "Yes") && !strcmp(translate_dialog("MsgErrorCode", "Error code:"), "Error code:"));
   translate_load("de_DE");
   german = translate_dialog("Yes", NULL);
   CHECK(!strcmp(german, "Ja") && !strcmp(translate_dialog("not there", NULL), "not there"));
   CHECK(!strcmp(translate_dialog("not there", "text"), "text"));
   /* A new line is "\n" in the file. */
   CHECK(strchr(translate_dialog("ObtainingIP", NULL), '\n') && !strstr(translate_dialog("ObtainingIP", NULL), "\\n"));
   translate_load("ja_JP");
   CHECK(!strcmp(translate_dialog("Yes", NULL), "\xE3\x81\xAF\xE3\x81\x84") && !strcmp(german, "Ja"));
   translate_load("xx_XX");
   CHECK(!strcmp(translate_dialog("Yes", NULL), "\xE3\x81\xAF\xE3\x81\x84"));
   osd_message_translated("text", "detail");
   CHECK(!strcmp(logged, "UI:OSD: text (detail)\n"));
   translate_unload();
   CHECK(!strcmp(translate_dialog("Yes", NULL), "Yes"));
}

static void test_directories(const char *root)
{
   char path[HOST_PATH_SIZE], expected[HOST_PATH_SIZE];

   snprintf(path, sizeof(path), "%s/", root);
   memstick_set_directory(path);
   snprintf(expected, sizeof(expected), "%s/PSP/SAVEDATA", root);
   CHECK(psp_directory("SAVEDATA", path, sizeof(path)) && !strcmp(path, expected));
   CHECK(!psp_directory("SAVEDATA", path, strlen(expected)) && psp_directory("SAVEDATA", path, strlen(expected) + 1));
   memstick_set_directory("/a/Psp");
   CHECK(psp_directory("SAVEDATA", path, sizeof(path)) && !strcmp(path, "/a/Psp/SAVEDATA"));
   CHECK(psp_directory("", path, sizeof(path)) && !strcmp(path, "/a/Psp"));
   CHECK(memstick_directory("EXDATA", path, sizeof(path)) && !strcmp(path, "/a/Psp/EXDATA"));
   memstick_set_directory("/");
   CHECK(psp_directory("GAME", path, sizeof(path)) && !strcmp(path, "/PSP/GAME"));
   memstick_set_directory(root);
}

static void test_shaders(void)
{
   static const char own[] = "[TexMMPX]\nType=texture\nCompute=mine.csh\nScale=3\n[Bad]\nType=texture\nCompute=a\nScale=9\n[Render]\nCompute=a\nScale=2\n";
   texture_shader_t shader;
   char path[HOST_PATH_SIZE];
   size_t size;
   u8 *text;
   int i;

   CHECK(texture_shader_find("Tex2xBRZ", &shader) && shader.scale == 2 && shader.pass_count == 1 && !shader.constants[0]);
   CHECK(texture_shader_find("TexNNEDI3NNS16_4x", &shader) && shader.scale == 4 && shader.pass_count == 4);
   for (i = 0; i < shader.pass_count; i++)
   {
      text = asset_read(shader.passes[i], &size);
      CHECK(text && size && size == strlen((const char *)text));
      asset_free(text);
   }
   CHECK(texture_shader_find("TexSmiley", &shader) && strstr(shader.constants, "/smiley_16x16_rgba.bin"));
   CHECK(!texture_shader_find("Off", &shader) && !texture_shader_find("FXAA", &shader));

   CHECK(psp_directory("SHADERS", path, sizeof(path)));
   host_make_dir(path);
   CHECK(psp_directory("SHADERS/own.ini", path, sizeof(path)) && filestream_write_file(path, own, sizeof(own) - 1));
   CHECK(texture_shader_find("TexMMPX", &shader) && shader.scale == 3 && strstr(shader.passes[0], "/SHADERS/mine.csh"));
   CHECK(!texture_shader_find("Bad", &shader) && !texture_shader_find("Render", &shader) && texture_shader_find("Tex4xBRZ", &shader));
   CHECK(psp_directory("SHADERS", path, sizeof(path)) && host_delete_dir(path, sizeof(path)));
}

static void test_config(void)
{
   char one[18], other[18];
   int i;

   config_defaults();
   CHECK(g_Config.iCpuCore == CPU_CORE_IR_INTERPRETER && !g_Config.bVertexDecoderJit && g_Config.iInflightFrames == 2);
   CHECK(!strcmp(config_nickname(), "PPSSPP") && !strcmp(config_language_code(), "en_US") && config_language() == -1);
   config_random_mac(one);
   CHECK(strlen(one) == 17 && !strcmp(config_mac_address() + 17, "") && strcmp(one, config_mac_address()) != 0);
   for (i = 0; i < 100; i++)
   {
      unsigned first;

      config_random_mac(other);
      CHECK(strcmp(one, other) != 0 && sscanf(other, "%2x:", &first) == 1 && !(first & 0xC0 & ~0xFC) && !(first & 3));
   }
   g_CoreParameter.pixelHeight       = 1080;
   g_CoreParameter.renderScaleFactor = 2;
   CHECK(config_render_zoom() == 2 && !config_software_rendering());
   g_CoreParameter.gpuCore = GPUCORE_SOFTWARE;
   CHECK(config_software_rendering());
}

static bool on_fault(uintptr_t address, void *context)
{
   (void)address;
   (void)context;
   return false;
}

/* The stack that a frontend's thread has for its signals stays, and so does what it does with them. */
static void test_signals(void)
{
#if !defined(_WIN32) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
   static char stack[65536];
   struct sigaction before, after;
   stack_t own, now;

   memset(&own, 0, sizeof(own));
   own.ss_sp   = stack;
   own.ss_size = sizeof(stack);
   CHECK(!sigaltstack(&own, NULL) && !sigaction(SIGSEGV, NULL, &before));
   exception_handler_install(on_fault);
   CHECK(!sigaltstack(NULL, &now) && now.ss_sp == stack && !(now.ss_flags & SS_DISABLE));
   CHECK(!sigaction(SIGSEGV, NULL, &after) && after.sa_sigaction != before.sa_sigaction);
   exception_handler_uninstall();
   CHECK(!sigaltstack(NULL, &now) && now.ss_sp == stack && !(now.ss_flags & SS_DISABLE));
   CHECK(!sigaction(SIGSEGV, NULL, &after) && after.sa_handler == before.sa_handler);
#else
   exception_handler_install(on_fault);
   exception_handler_uninstall();
#endif
}

int main(int argc, char **argv)
{
   if (argc < 3)
      return 1;
   asset_set_directory(argv[1]);
   test_log();
   test_ini();
   test_config();
   test_directories(argv[2]);
   test_compat();
   test_languages();
   test_shaders();
   test_signals();
   printf("settingstest: %d failures\n", failures);
   return failures != 0;
}
