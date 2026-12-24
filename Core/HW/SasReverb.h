/* Copyright (c) 2015- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

/* The reverb of the PSP's sound mixer: the PS1's, with presets of its own. */

#ifndef SAS_REVERB_H
#define SAS_REVERB_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SAS_REVERB_LINE_SIZE 0x20000

typedef struct
{
   int     preset; /* -1 is off. */
   int     pos;
   int     delay;
   int     feedback;
   /* The preset in effect, made by the calls below. */
   int     size;
   int     wall;
   int     iir;
   int     comb[4];
   int     apf[2];
   int16_t taps[28];
   int16_t line[SAS_REVERB_LINE_SIZE];
} sas_reverb_t;

void sas_reverb_init(sas_reverb_t *r);

/* Clears the delay lines, too. A preset that there isn't changes nothing. */
void sas_reverb_set_preset(sas_reverb_t *r, int preset);

/* sceSasRevParam's delay and feedback, both 0 to 127, for Echo and Delay. */
void sas_reverb_set_params(sas_reverb_t *r, int delay, int feedback);

const char *sas_reverb_preset_name(int preset);

/* in is the mix of all voices with an effect, at 22 kHz. out gets four
 * samples for each frame, at 44 kHz. gain is the user's volume. */
void sas_reverb_process(sas_reverb_t *r, int16_t *out, const int16_t *in,
      size_t frames, int vol_left, int vol_right, float gain);

/* The part of the delay lines that the preset uses, for a saved state. */
int16_t *sas_reverb_history(sas_reverb_t *r, int *size);
int sas_reverb_pos_valid(const sas_reverb_t *r, int pos);

#ifdef __cplusplus
}
#endif

#endif
