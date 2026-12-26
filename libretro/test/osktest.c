/* The text of the on-screen keyboard: what keys do to it, and what is left when they are taken back. */

#include <stdio.h>
#include <string.h>

#include "Core/Dialog/OskText.h"

static int failures;
static u16 text[64];
static size_t length;
static size_t max_length;
static osk_syllable_t syllable;
static bool accepted;

static void check(bool ok, const char *what)
{
   if (ok)
      return;
   printf("FAIL: %s\n", what);
   failures++;
}

static void clear(size_t max)
{
   length     = 0;
   max_length = max;
   memset(&syllable, 0, sizeof(syllable));
}

static bool has_key(osk_keyboard_t keyboard, u16 key)
{
   int i;
   for (i = 0; i < osk_rows(keyboard) * osk_columns(keyboard); i++)
      if (osk_key(keyboard, i / osk_columns(keyboard), i % osk_columns(keyboard)) == key)
         return true;
   return false;
}

static void type(osk_keyboard_t keyboard, u16 key)
{
   osk_edit_t edit;
   int i;

   check(has_key(keyboard, key), "a key that is typed is there");
   osk_type(&edit, keyboard, key, length ? text[length - 1] : 0, length, max_length, &syllable);
   accepted = edit.accepted;
   if (edit.replaces)
      length--;
   for (i = 0; i < edit.count; i++)
      text[length++] = edit.text[i];
   syllable = edit.syllable;
   check(length <= max_length, "no more than fits");
}

static void take_back(void)
{
   const u16 left = osk_remove_part(&syllable);
   if (left)
      text[length - 1] = left;
   else
      length--;
}

/* The keys of a syllable: every one there is comes out right, and goes the way it came. */
static const u16 initials[] = { 0x3131, 0x3132, 0x3134, 0x3137, 0x3138, 0x3139, 0x3141, 0x3142, 0x3143, 0x3145, 0x3146, 0x3147, 0x3148, 0x3149, 0x314A, 0x314B, 0x314C, 0x314D, 0x314E };
static const u16 vowels[][2] = {
   { 0x314F }, { 0x3150 }, { 0x3151 }, { 0 }, { 0x3153 }, { 0x3154 }, { 0x3155 }, { 0 }, { 0x3157 }, { 0x3157, 0x314F },
   { 0x3157, 0x3150 }, { 0x3157, 0x3163 }, { 0x315B }, { 0x315C }, { 0x315C, 0x3153 }, { 0x315C, 0x3154 }, { 0x315C, 0x3163 },
   { 0x3160 }, { 0x3161 }, { 0x3161, 0x3163 }, { 0x3163 }
};
static const u16 finals[][2] = {
   { 0 }, { 0x3131 }, { 0x3132 }, { 0x3131, 0x3145 }, { 0x3134 }, { 0x3134, 0x3148 }, { 0x3134, 0x314E }, { 0x3137 }, { 0x3139 },
   { 0x3139, 0x3131 }, { 0x3139, 0x3141 }, { 0x3139, 0x3142 }, { 0x3139, 0x3145 }, { 0x3139, 0x314C }, { 0x3139, 0x314D },
   { 0x3139, 0x314E }, { 0x3141 }, { 0x3142 }, { 0x3142, 0x3145 }, { 0x3145 }, { 0x3146 }, { 0x3147 }, { 0x3148 }, { 0x314A },
   { 0x314B }, { 0x314C }, { 0x314D }, { 0x314E }
};

static void check_syllables(void)
{
   int i, v, f;

   for (i = 0; i < 19; i++)
      for (v = 0; v < 21; v++)
         for (f = 0; f < 28; f++)
         {
            u16 seen[8];
            int count = 0;
            u16 keys[5];
            int num_keys = 0;
            int k;
            char what[80];
            const u16 whole = (u16)(0xAC00 + (i * 21 + v) * 28 + f);

            if (!vowels[v][0])
               continue;
            keys[num_keys++] = initials[i];
            keys[num_keys++] = vowels[v][0];
            if (vowels[v][1])
               keys[num_keys++] = vowels[v][1];
            if (finals[f][0])
               keys[num_keys++] = finals[f][0];
            if (finals[f][1])
               keys[num_keys++] = finals[f][1];

            clear(8);
            for (k = 0; k < num_keys; k++)
            {
               type(OSK_KEYBOARD_KOREAN, keys[k]);
               seen[count++] = text[0];
            }
            sprintf(what, "syllable %04X is typed, not %04X", whole, text[0]);
            check(length == 1 && text[0] == whole, what);
            while (length == 1 && count > 1)
            {
               take_back();
               count--;
               sprintf(what, "syllable %04X is taken back in parts", whole);
               check(length == 1 && text[0] == seen[count - 1], what);
            }
            take_back();
            check(length == 0, "the last part goes");

            /* A vowel after it takes the last consonant along. */
            if (f)
            {
               const u16 last = finals[f][1] ? finals[f][1] : finals[f][0];
               int first      = 0;
               int next       = 0;

               for (k = 0; k < num_keys; k++)
                  type(OSK_KEYBOARD_KOREAN, keys[k]);
               type(OSK_KEYBOARD_KOREAN, 0x314F);
               while (initials[next] != last)
                  next++;
               if (finals[f][1])
                  while (finals[first][0] != finals[f][0] || finals[first][1])
                     first++;
               sprintf(what, "syllable %04X is followed by a vowel", whole);
               check(length == 2 && text[0] == whole - f + first && text[1] == 0xAC00 + next * 21 * 28, what);
            }
         }
}

int main(void)
{
   osk_syllable_t bad;
   int k;

   check_syllables();

   /* No room for a second character: the vowel isn't taken, and nothing changes. */
   clear(1);
   type(OSK_KEYBOARD_KOREAN, 0x3131);
   type(OSK_KEYBOARD_KOREAN, 0x314F);
   type(OSK_KEYBOARD_KOREAN, 0x3142);
   type(OSK_KEYBOARD_KOREAN, 0x3145);
   check(length == 1 && text[0] == 0xAC12, "a syllable of four keys in a field of one");
   type(OSK_KEYBOARD_KOREAN, 0x314F);
   check(!accepted && length == 1 && text[0] == 0xAC12, "a full field");

   /* Japanese marks */
   clear(8);
   type(OSK_KEYBOARD_HIRAGANA, 0x309B);
   check(!accepted && length == 0, "a mark on nothing");
   type(OSK_KEYBOARD_HIRAGANA, 0x306F);
   type(OSK_KEYBOARD_HIRAGANA, 0x309B);
   check(accepted && length == 1 && text[0] == 0x3070, "a voiced mark");
   type(OSK_KEYBOARD_HIRAGANA, 0x309C);
   check(accepted && length == 1 && text[0] == 0x3071, "a semi-voiced mark");
   type(OSK_KEYBOARD_HIRAGANA, 0x3042);
   type(OSK_KEYBOARD_HIRAGANA, 0x309B);
   check(!accepted && length == 2 && text[1] == 0x3042, "a mark that doesn't go there");

   /* Where there is no key, nothing is typed. */
   clear(8);
   for (k = 0; k < OSK_KEYBOARD_COUNT; k++)
      type((osk_keyboard_t)k, osk_key((osk_keyboard_t)k, osk_rows((osk_keyboard_t)k) - 1, osk_columns((osk_keyboard_t)k) - 1));
   for (k = 0; k < (int)length; k++)
      check(text[k] != 0, "no terminator in the text");

   /* A state may have anything. */
   memset(&bad, 0, sizeof(bad));
   bad.level    = 3;
   bad.value[2] = 27;
   osk_check_syllable(&bad);
   check(bad.level == 0, "a syllable that can't be");

   if (!failures)
      printf("ok: osktest\n");
   return failures != 0;
}
