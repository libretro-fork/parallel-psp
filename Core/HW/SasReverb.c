/* Copyright (c) 2015- PPSSPP Project.

 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.

 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.

 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/

 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <string.h>

#include <retro_inline.h>

#include "Core/HW/SasReverb.h"

/* The Sas reverb really is the PSX SPU reverb, with some tweaks. The formula below is nocash's:
 * 
 * Source: http://problemkaputt.de/psx-spx.htm#spureverbformula
 * 
 * The preset constants, though, are the PSP's own and not the PS1's. Six of the nine are the
 * same in both; Room and Echo/Delay are not. */

/* vLIN and vRIN are 1.0 in every preset. */
typedef struct
{
   const char *name;
   int32_t size;
   int16_t dAPF1, dAPF2, vIIR, vCOMB1, vCOMB2, vCOMB3, vCOMB4, vWALL;
   int16_t vAPF1, vAPF2, mLSAME, mRSAME, mLCOMB1, mRCOMB1, mLCOMB2, mRCOMB2;
   int16_t dLSAME, dRSAME, mLDIFF, mRDIFF, mLCOMB3, mRCOMB3, mLCOMB4, mRCOMB4;
   int16_t dLDIFF, dRDIFF, mLAPF1, mRAPF1, mLAPF2, mRAPF2;
} sas_reverb_preset_t;

static const sas_reverb_preset_t presets[] = {
   {
      "Room",
      0x26C0,
      0x007D,0x005B,0x6D80,0x54B8,-0x4130,0x0000,0x0000,-0x4580,
      0x5800,0x5300,0x04D6,0x0333,0x03F0,0x0227,0x0374,0x01EF,
      /* The diff-side taps used to be zero here, straight from the PS1 table. The PSP has real values. */
      0x0336,0x01B7,0x0335,0x01B6,0x0334,0x01B5,0x0334,0x01B5,
      0x0334,0x01B5,0x01B4,0x0136,0x00B8,0x005C,
   },
   {
      "Studio Small",
      0x1F40,
      0x0033,0x0025,0x70F0,0x4FA8,-0x4320,0x4410,-0x3F10,-0x6400,
      0x5280,0x4EC0,0x03E4,0x031B,0x03A4,0x02AF,0x0372,0x0266,
      0x031C,0x025D,0x025C,0x018E,0x022F,0x0135,0x01D2,0x00B7,
      0x018F,0x00B5,0x00B4,0x0080,0x004C,0x0026,
   },

   {
      "Studio Medium",
      0x4840,
      0x00B1,0x007F,0x70F0,0x4FA8,-0x4320,0x4510,-0x4110,-0x4B40,
      0x5280,0x4EC0,0x0904,0x076B,0x0824,0x065F,0x07A2,0x0616,
      0x076C,0x05ED,0x05EC,0x042E,0x050F,0x0305,0x0462,0x02B7,
      0x042F,0x0265,0x0264,0x01B2,0x0100,0x0080,
   },

   /* Studio Large(size = 6FE0h bytes) */
   {
      "Studio Large",
      0x6FE0,
      0x00E3,0x00A9,0x6F60,0x4FA8,-0x4320,0x4510,-0x4110,-0x5980,
      0x5680,0x52C0,0x0DFB,0x0B58,0x0D09,0x0A3C,0x0BD9,0x0973,
      0x0B59,0x08DA,0x08D9,0x05E9,0x07EC,0x04B0,0x06EF,0x03D2,
      0x05EA,0x031D,0x031C,0x0238,0x0154,0x00AA,
   },

   {
      "Hall",
      0xADE0,
      0x01A5,0x0139,0x6000,0x5000,0x4C00,-0x4800,-0x4400,-0x4000,
      0x6000,0x5C00,0x15BA,0x11BB,0x14C2,0x10BD,0x11BC,0x0DC1,
      0x11C0,0x0DC3,0x0DC0,0x09C1,0x0BC4,0x07C1,0x0A00,0x06CD,
      0x09C2,0x05C1,0x05C0,0x041A,0x0274,0x013A,
   },

   {
      "Space Echo",
      0xF6C0,
      0x033D,0x0231,0x7E00,0x5000,-0x4C00,-0x5000,0x4C00,-0x5000,
      0x6000,0x5400,0x1ED6,0x1A31,0x1D14,0x183B,0x1BC2,0x16B2,
      0x1A32,0x15EF,0x15EE,0x1055,0x1334,0x0F2D,0x11F6,0x0C5D,
      0x1056,0x0AE1,0x0AE0,0x07A2,0x0464,0x0232,
   },

   /* Echo and Delay are not really presets: the hardware recomputes mLSAME, mRSAME, mLCOMB1,
    * dLSAME, mLAPF1, mRAPF1 and vWALL from sceSasRevParam's delay and feedback every time the
    * preset is (re)loaded - see ApplyParams() below. What's left in the table is the constants
    * that recompute reads (dAPF1, dAPF2, mRCOMB1, dRSAME, mLAPF2) plus the fields it doesn't
    * touch. The values below are the PSP's, not the PS1's; the rows here used to be the PS1's,
    * which have zeros where the hardware has real diff-side taps.
    * 
    * The stored mLSAME etc. are what the recompute produces at delay 255, but sceSasRevParam
    * caps delay at 127, and a game that never calls it leaves delay at 0. */
   {
      "Echo (almost infinite)",
      0x18040,
      0x0003,0x0003,0x7FFF,0x7FFF,0x0000,0x0000,0x0000,-0x7F00,
      0x0000,0x0000,0x1FFD,0x0FFD,0x1009,0x0009,0x0000,0x0000,
      0x1009,0x0009,0x1FFF,0x1FFF,0x1FFE,0x1FFE,0x1FFE,0x1FFE,
      0x1FFE,0x1FFE,0x1008,0x1004,0x0008,0x0004,
   },

   /* Identical to Echo apart from vWALL, which is the default feedback: full for Echo, none for
    * Delay. That single field is the whole difference between "almost infinite" and "one shot". */
   {
      "Delay (one - shot echo)",
      0x18040,
      0x0003,0x0003,0x7FFF,0x7FFF,0x0000,0x0000,0x0000,0x0000,
      0x0000,0x0000,0x1FFD,0x0FFD,0x1009,0x0009,0x0000,0x0000,
      0x1009,0x0009,0x1FFF,0x1FFF,0x1FFE,0x1FFE,0x1FFE,0x1FFE,
      0x1FFE,0x1FFE,0x1008,0x1004,0x0008,0x0004,
   },

   {
      "Half Echo",
      0x3C00,
      0x0017,0x0013,0x70F0,0x4FA8,-0x4320,0x4510,-0x4110,-0x7B00,
      0x5F80,0x54C0,0x0371,0x02AF,0x02E5,0x01DF,0x02B0,0x01D7,
      0x0358,0x026A,0x01D6,0x011E,0x012D,0x00B1,0x011F,0x0059,
      0x01A0,0x00E3,0x0058,0x0040,0x0028,0x0014,
   },
};

#define PRESET_COUNT ((int)(sizeof(presets) / sizeof(presets[0])))
#define PRESET_ECHO  6
#define PRESET_DELAY 7

/* Where the delay lines are read and written. */
enum
{
   L_SAME = 0, L_SAME_PREV, R_SAME, R_SAME_PREV, L_SAME_IN, R_SAME_IN,
   L_DIFF, L_DIFF_PREV, R_DIFF, R_DIFF_PREV, L_DIFF_IN, R_DIFF_IN,
   L_COMB1, L_COMB2, L_COMB3, L_COMB4, R_COMB1, R_COMB2, R_COMB3, R_COMB4,
   L_APF1, L_APF1_IN, R_APF1, R_APF1_IN, L_APF2, L_APF2_IN, R_APF2, R_APF2_IN,
   TAP_COUNT
};

static INLINE int16_t clamp16(int32_t v)
{
   if (v > 32767)
      return 32767;
   if (v < -32768)
      return -32768;
   return (int16_t)v;
}

const char *sas_reverb_preset_name(int preset)
{
   if (preset == -1)
      return "Off";
   if (preset < 0 || preset >= PRESET_COUNT || !presets[preset].name)
      return "Invalid";
   return presets[preset].name;
}

/* The taps of the preset. The hardware computes most of Echo's and Delay's
 * from what sceSasRevParam was given. */
static void sas_reverb_apply(sas_reverb_t *r)
{
   sas_reverb_preset_t d;
   int16_t            *t = r->taps;

   if (r->preset == -1)
      return;
   d = presets[r->preset];
   if (r->preset == PRESET_ECHO || r->preset == PRESET_DELAY)
   {
      const int d16 = (r->delay + 1) * 16;
      d.mLSAME  = (int16_t)(d16 * 2 - d.dAPF1);
      d.mRSAME  = (int16_t)(d16 - d.dAPF2);
      d.mLCOMB1 = (int16_t)(d.mRCOMB1 + d16);
      d.dLSAME  = (int16_t)(d.dRSAME + d16);
      d.mLAPF1  = (int16_t)(d.mLAPF2 + d16);
      d.mRAPF1  = (int16_t)(d16 + (d.mLAPF2 >> 1));
      d.vWALL   = (int16_t)(-(r->feedback * 256));
   }

   r->size    = d.size;
   r->wall    = d.vWALL;
   r->iir     = d.vIIR;
   r->comb[0] = d.vCOMB1;
   r->comb[1] = d.vCOMB2;
   r->comb[2] = d.vCOMB3;
   r->comb[3] = d.vCOMB4;
   r->apf[0]  = d.vAPF1;
   r->apf[1]  = d.vAPF2;

   t[L_SAME]      = d.mLSAME;
   t[L_SAME_PREV] = (int16_t)(d.mLSAME - 1);
   t[R_SAME]      = d.mRSAME;
   t[R_SAME_PREV] = (int16_t)(d.mRSAME - 1);
   t[L_SAME_IN]   = d.dLSAME;
   t[R_SAME_IN]   = d.dRSAME;
   t[L_DIFF]      = d.mLDIFF;
   t[L_DIFF_PREV] = (int16_t)(d.mLDIFF - 1);
   t[R_DIFF]      = d.mRDIFF;
   t[R_DIFF_PREV] = (int16_t)(d.mRDIFF - 1);
   t[L_DIFF_IN]   = d.dRDIFF; /* From the other side. */
   t[R_DIFF_IN]   = d.dLDIFF;
   t[L_COMB1]     = d.mLCOMB1;
   t[L_COMB2]     = d.mLCOMB2;
   t[L_COMB3]     = d.mLCOMB3;
   t[L_COMB4]     = d.mLCOMB4;
   t[R_COMB1]     = d.mRCOMB1;
   t[R_COMB2]     = d.mRCOMB2;
   t[R_COMB3]     = d.mRCOMB3;
   t[R_COMB4]     = d.mRCOMB4;
   t[L_APF1]      = d.mLAPF1;
   t[L_APF1_IN]   = (int16_t)(d.mLAPF1 - d.dAPF1);
   t[R_APF1]      = d.mRAPF1;
   t[R_APF1_IN]   = (int16_t)(d.mRAPF1 - d.dAPF1);
   t[L_APF2]      = d.mLAPF2;
   t[L_APF2_IN]   = (int16_t)(d.mLAPF2 - d.dAPF2);
   t[R_APF2]      = d.mRAPF2;
   t[R_APF2_IN]   = (int16_t)(d.mRAPF2 - d.dAPF2);
}

void sas_reverb_init(sas_reverb_t *r)
{
   memset(r, 0, sizeof(*r));
   r->preset = -1;
}

void sas_reverb_set_preset(sas_reverb_t *r, int preset)
{
   if (preset >= -1 && preset < PRESET_COUNT)
      r->preset = preset;
   r->pos = 0;
   if (r->preset != -1)
   {
      r->pos = SAS_REVERB_LINE_SIZE - presets[r->preset].size;
      memset(r->line, 0, sizeof(r->line));
   }
   sas_reverb_apply(r);
}

void sas_reverb_set_params(sas_reverb_t *r, int delay, int feedback)
{
   r->delay    = delay;
   r->feedback = feedback;
   sas_reverb_apply(r);
}

int16_t *sas_reverb_history(sas_reverb_t *r, int *size)
{
   *size = r->preset == -1 ? 0 : presets[r->preset].size;
   return r->line + SAS_REVERB_LINE_SIZE - *size;
}

int sas_reverb_pos_valid(const sas_reverb_t *r, int pos)
{
   return r->preset == -1 || (pos < SAS_REVERB_LINE_SIZE
         && pos >= SAS_REVERB_LINE_SIZE - presets[r->preset].size);
}

/* One side of a reflection. */
#define REFLECT(tap, prev, from, in) \
   (p[tap][i] = clamp16((in) + ((p[from][i] * wall) >> 15) \
         - ((p[prev][i] * iir) >> 15) + p[prev][i]))

/* An all pass filter over v. */
#define ALL_PASS(tap, from, gain, v) \
   p[tap][i] = clamp16((v) - ((p[from][i] * (gain)) >> 15)); \
   (v)       = p[from][i] + ((p[tap][i] * (gain)) >> 15)

#define COMB(a, b, c, d) ((int32_t)( \
         ((int64_t)comb1 * p[a][i] + (int64_t)comb2 * p[b][i] \
        + (int64_t)comb3 * p[c][i] + (int64_t)comb4 * p[d][i]) >> 15))

void sas_reverb_process(sas_reverb_t *r, int16_t *out, const int16_t *in,
      size_t frames, int vol_left, int vol_right, float gain)
{
   size_t i;

   if (r->preset == -1)
   {
      /* Off is a loop of its own on the hardware, at the full rate. */
      for (i = 0; i < frames; i++, in += 2, out += 4)
         {
            out[0] = out[2] = clamp16((in[0] * vol_left) >> 15);
            out[1] = out[3] = clamp16((in[1] * vol_right) >> 15);
         }
      return;
   }

   /* Muted, which isn't the same as off. */
   if (gain <= 0.0f)
   {
      memset(out, 0, frames * 4 * sizeof(*out));
      return;
   }

   /* The ME returns (evol * out) >> 11, and the caller's volumes pair with
    * a shift of 12, as the loop above has. */
   vol_left  = (int)((float)(vol_left * 2) * gain);
   vol_right = (int)((float)(vol_right * 2) * gain);

   /* At 22 kHz. Runs end where a tap reaches the end of the lines, so nothing
    * inside of one has to look for it. */
   while (frames)
   {
      int16_t   *p[TAP_COUNT];
      const int  wall  = r->wall;
      const int  iir   = r->iir;
      const int  comb1 = r->comb[0];
      const int  comb2 = r->comb[1];
      const int  comb3 = r->comb[2];
      const int  comb4 = r->comb[3];
      const int  apf1  = r->apf[0];
      const int  apf2  = r->apf[1];
      size_t     run   = (size_t)(SAS_REVERB_LINE_SIZE - r->pos);
      int        k;

      if (run > frames)
         run = frames;
      for (k = 0; k < TAP_COUNT; k++)
      {
         int addr = r->pos + r->taps[k];
         if (addr >= SAS_REVERB_LINE_SIZE)
            addr -= r->size;
         if (addr < SAS_REVERB_LINE_SIZE - r->size)
            addr += r->size;
         if (run > (size_t)(SAS_REVERB_LINE_SIZE - addr))
            run = (size_t)(SAS_REVERB_LINE_SIZE - addr);
         p[k] = r->line + addr;
      }

      for (i = 0; i < run; i++, in += 2, out += 4)
      {
         /* The ME's send reaches the reverb at a quarter of the mix. */
         const int l_in = in[0] >> 2;
         const int r_in = in[1] >> 2;
         int32_t   l_out, r_out;

         REFLECT(L_SAME, L_SAME_PREV, L_SAME_IN, l_in);
         REFLECT(R_SAME, R_SAME_PREV, R_SAME_IN, r_in);
         REFLECT(L_DIFF, L_DIFF_PREV, L_DIFF_IN, l_in);
         REFLECT(R_DIFF, R_DIFF_PREV, R_DIFF_IN, r_in);

         l_out = COMB(L_COMB1, L_COMB2, L_COMB3, L_COMB4);
         r_out = COMB(R_COMB1, R_COMB2, R_COMB3, R_COMB4);

         ALL_PASS(L_APF1, L_APF1_IN, apf1, l_out);
         ALL_PASS(R_APF1, R_APF1_IN, apf1, r_out);
         ALL_PASS(L_APF2, L_APF2_IN, apf2, l_out);
         ALL_PASS(R_APF2, R_APF2_IN, apf2, r_out);

         out[0] = clamp16((int32_t)(((int64_t)l_out * vol_left) >> 15));
         out[1] = clamp16((int32_t)(((int64_t)r_out * vol_right) >> 15));
         out[2] = 0;
         out[3] = 0;
      }

      frames -= run;
      r->pos += (int)run;
      if (r->pos >= SAS_REVERB_LINE_SIZE)
         r->pos -= r->size;
   }
}
