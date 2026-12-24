/* Copyright (c) 2012- PPSSPP Project.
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

/* The hashes of the functions that are replaced or hooked, and what they are called. */

#include <stddef.h>

#include "Core/HLE/FuncHashes.h"

typedef struct
{
	uint32_t hash_hi;
	uint32_t hash_lo;
	uint32_t size;
	const char *name;
} func_hash_t;

/* Sorted by the hash. Some have a comment specifying at least one game they are found in. */
static const func_hash_t func_hashes[] = {
	{ 0x006b5700, 0x08068310, 184, "strtok_r" },
	{ 0x019ba209, 0x9fb88f3c, 48, "vector_normalize_t" },
	{ 0x0266f96d, 0x740c7e03, 912, "memcpy" }, /* Final Fantasy 4 (US) */
	{ 0x02bd2859, 0x045d2383, 240, "bcmp" },
	{ 0x030507c9, 0xa1f0fc85, 92, "sceVfpuMatrix4RotX" },
	{ 0x0483fcee, 0xfa4557ff, 1360, "__udivdi3" },
	{ 0x0558ad5c, 0x5be00ca1, 76, "vtfm_t" },
	{ 0x05aceb23, 0x092fd6a1, 36, "zettai_hero_update_minimap_tex" }, /* Zettai Hero Project (US) */
	{ 0x05aedd0c, 0x04b451a1, 356, "sqrt" },
	{ 0x0654fc8a, 0xdbe16ef7, 28, "vmul_q" },
	{ 0x06628f60, 0x52cda3c1, 1776, "toheart2_download_frame" }, /* To Heart 2 Portable */
	{ 0x06b243c9, 0x26fa6ab5, 24, "vf2in_q" },
	{ 0x06e2826e, 0x02056114, 56, "wcslen" },
	{ 0x073cf0b6, 0x1d3b875a, 416, "hexyzforce_monoclome_thread" }, /* Hexyz Force (US) */
	{ 0x075fa9b2, 0x34b41e9b, 32, "fmodf" },
	{ 0x0a051019, 0xbdd786c3, 184, "strcasecmp" },
	{ 0x0a1bed70, 0x958935d2, 644, "youkosohitsujimura_download_frame" }, /* Youkoso Hitsuji-Mura Portable */
	{ 0x0a46dc42, 0x6054bb9d, 24, "vector_add_t" },
	{ 0x0c0173ed, 0x70f84f66, 48, "vnormalize_t" },
	{ 0x0c65188f, 0x5bfb3915, 24, "vsgn_q" },
	{ 0x0d898513, 0xa722ea3c, 40, "copysignf" },
	{ 0x0dc5ca84, 0xf707863c, 452, "blitz_fps_hack" }, /* Blitz: Overtime */
	{ 0x0e99b037, 0xb852c8ea, 68, "isnan" },
	/* Unsafe due to immediates. */
	/* { 0x0eb5f2e95f59276a, 40, "dl_write_lightmode", }, */
	{ 0x0f1e7533, 0xa546f6a1, 228, "dl_write_bone_matrix_4" },
	{ 0x0f2a1106, 0xad84fb74, 52, "strcmp" },
	{ 0x0f4dbf28, 0x320798d7, 1160, "takuyo_3_download_frame" },
	{ 0x0ffa5db8, 0x396d4274, 64, "memcpy_jak" }, /* CRUSH */
	{ 0x1252e902, 0xd0b49bfb, 44, "vector_sub_q_2" },
	{ 0x12df3d33, 0xa58d0298, 52, "sceVfpuMatrix3Unit" },
	{ 0x12feef7b, 0x017d3431, 700, "memmove" },
	{ 0x1322c7e3, 0xfe6dff4d, 784, "_free_r" },
	{ 0x1376c115, 0xd5f1d90c, 36, "strlen" },
	{ 0x1448134d, 0xd3acd1f9, 240, "memchr" },
	{ 0x14800e59, 0xc04968d7, 100, "wcsstr" },
	{ 0x14b56e85, 0x8a27a8a4, 24, "vi2f_q" },
	{ 0x15c4662d, 0x5d3c728e, 308, "acosf" },
	{ 0x1616ee70, 0x52542059, 48, "vtfm_t" },
	{ 0x16965ca1, 0x1a4e7dac, 104, "vmmul_q_transp" },
	{ 0x16afe830, 0xa5dd2de2, 40, "vdiv_q" },
	{ 0x184e834a, 0x63a79016, 32, "isnanf" },
	{ 0x1874ee89, 0x8c7b9f16, 512, "kokoroconnect_download_frame" }, /* Kokoro Connect Yochi Random */
	{ 0x189212bd, 0xa9c94df1, 736, "atanf" },
	{ 0x199821ce, 0x500ef9d2, 24, "vocp_t" },
	{ 0x1a3c8e9d, 0x637ed421, 104, "__adddf3" },
	{ 0x1a7564fa, 0x3e25c992, 844, "memcpy" }, /* Valkyria Chronicles 3 */
	{ 0x1aad94c0, 0x723edfc0, 124, "sceVfpuMatrix3Mul" },
	{ 0x1ab33b12, 0xb3cb8cb0, 28, "vqmul_q" },
	{ 0x1ac05627, 0xdf1f87f4, 112, "memcpy16" }, /* Valkyria Chronicles 3 */
	{ 0x1bdf3600, 0x844373fd, 112, "strstr" },
	{ 0x1c967be0, 0x7917ddc9, 92, "strcat" },
	{ 0x1d03fa48, 0x334ca966, 556, "_strtol_r" },
	{ 0x1d131196, 0x6d2243e9, 428, "suikoden1_and_2_download_frame_1" }, /* Gensou Suikoden 1&2 */
	{ 0x1d7de04b, 0x4e87d00b, 680, "kankabanchoutbr_download_frame" }, /* Kenka Banchou Bros: Tokyo Battle Royale */
	{ 0x1daf6eaf, 0x0442391d, 1024, "utawarerumono_download_frame" }, /* Utawarerumono portable */
	{ 0x1e1525e3, 0xbc2f6703, 676, "rint" },
	{ 0x1ec055f2, 0x8bb9f4d1, 88, "_sceGuUpdateStallAddr" },
	{ 0x1ef9cfe6, 0xafd3c035, 180, "memset" }, /* Kingdom Hearts (US) */
	{ 0x1f53eac1, 0x22f96b37, 224, "cosf" },
	{ 0x2097a8b7, 0x5c8fe651, 436, "atan2" },
	{ 0x21411b3c, 0x860822c0, 36, "matrix_scale_q_t" },
	{ 0x2161ea81, 0xa06bcacd, 1032, "soltrigger_render_ucschar" }, /* Sol Trigger */
	{ 0x249a3c59, 0x81c73480, 1472, "openseason_data_decode" }, /* Open Season */
	{ 0x24d82a86, 0x75800808, 220, "ceilf" },
	{ 0x26cc90cb, 0x25af9d27, 476, "log10" },
	{ 0x275c7979, 0x1a2bab83, 116, "rezel_cross_download_frame" }, /* Rezel Cross */
	{ 0x2774614d, 0x57d4baa2, 28, "vsub_q" },
	{ 0x279c6bf9, 0xcf99cc85, 436, "strncpy" },
	{ 0x2876ed93, 0xc5fd1211, 328, "dl_write_matrix_4" },
	{ 0x2965b1ad, 0x3ca15cc1, 44, "vtfm_t" },
	{ 0x299a3705, 0x87df078f, 116, "strange_copy_routine" },
	{ 0x2aa9634a, 0x9951c7df, 212, "sdgundamggenerationportable_download_frame" }, /* SD Gundam G Generation Portable */
	{ 0x2abca535, 0x99f09ea7, 608, "dl_write_matrix_3" },
	{ 0x2adb92e8, 0x855c454e, 48, "vtfm_q" },
	{ 0x2adc229b, 0xef7bbc75, 40, "isnan" },
	{ 0x2bcf5268, 0xdd26345a, 340, "acos" },
	{ 0x2c4cb202, 0x8a1735bf, 600, "floor" },
	{ 0x2c61a9a0, 0x6a345b43, 1084, "otomenoheihou_download_frame" }, /* Sangoku Koi Senki Otome no Heihou */
	{ 0x2ca5958b, 0xb816c72e, 44, "sceVfpuVector3FromIVector" },
	{ 0x2e7022d9, 0x767c9018, 2100, "atan" },
	{ 0x2f10d3fa, 0xec84b5bb, 276, "sinf" },
	{ 0x2f639673, 0x670caa0e, 772, "sceGupSetMatrix" },
	{ 0x2f718936, 0xb371fc44, 40, "sceVfpuScalarCos" },
	{ 0x3024e961, 0xd1811dea, 396, "fmod" },
	{ 0x3050bfd0, 0xe729dfbf, 220, "atvoffroadfuryblazintrails_download_frame" }, /* ATV Offroad Fury Blazin' Trails (US) */
	{ 0x30c9c4f4, 0x20573eb6, 540, "expf" },
	{ 0x311779b4, 0xdb21dbf3, 124, "motorstorm_pixel_read" }, /* Motorstorm Arctic Edge (US) */
	{ 0x317afeb8, 0x82ff324a, 212, "memcpy" }, /* Mimana (US) */
	{ 0x31ea2e19, 0x2f5095a1, 52, "vector_add_t" },
	{ 0x31f523ef, 0x18898e0e, 420, "logf" },
	{ 0x32215b1d, 0x2196377f, 844, "godseaterburst_blit_texture" }, /* Gods Eater Burst (US) */
	{ 0x32806967, 0xfe81568b, 40, "vector_sub_t_2" },
	{ 0x32ceb9a7, 0xf72b9385, 440, "_strtoul_r" },
	{ 0x32e6bc7c, 0x151491ed, 68, "memchr" },
	{ 0x335df69d, 0xb1073a8d, 96, "wcscpy" },
	{ 0x33dc6b14, 0x4cb302c1, 304, "memmove" }, /* Kingdom Hearts (US) */
	{ 0x35d3527f, 0xf8c22ff2, 56, "matrix_scale_q" },
	{ 0x368f6cf9, 0x79709a31, 744, "memmove" }, /* Jui Dr. Touma Jotarou */
	{ 0x373ce518, 0xeee5a2d2, 20, "matrix300_store_q" },
	{ 0x3840f576, 0x6fada4b1, 592, "dissidia_recordframe_avi" }, /* Dissidia (US), Dissidia 012 (US) */
	{ 0x388043e9, 0x6b0e11fd, 144, "sceGupMaterial" },
	{ 0x38f19bc3, 0xbe215acc, 388, "log10f" },
	{ 0x3913b81d, 0xdcbe1efe, 880, "katamari_render_check" }, /* Me and My Katamari (US) */
	{ 0x393047f0, 0x6eceaba1, 96, "strcspn" },
	{ 0x39a65194, 0x2a0b3861, 204, "tan" },
	{ 0x3a3bc2b2, 0x0a55bf02, 68, "memchr" },
	{ 0x3ab08b56, 0x59de1746, 40, "sceVfpuScalarSin" },
	{ 0x3c421a92, 0x65f37ebc, 700, "memmove" }, /* Final Fantasy 4 (US) */
	{ 0x3cbc2d50, 0xa3db59e9, 100, "strncmp" },
	{ 0x3ce18066, 0x99a91d9d, 148, "sceGupLight" },
	{ 0x3d5e9140, 0x11c181d4, 444, "scalbnf" },
	{ 0x3ea41eaf, 0xb53fc99a, 388, "logf" },
	{ 0x3fe38bff, 0x09ac3da0, 436, "_strtoul_r" },
	{ 0x40a25c7e, 0x1fd44fe2, 24, "fabsf" },
	/* Unsafe due to immediates. */
	/* { 0x410d48d9b6580b4a, 36, "dl_write_ztest", }, */
	{ 0x42dc17c8, 0x018f30f2, 44, "sceVfpuScalarTan" },
	{ 0x436b07ca, 0xa2aab931, 352, "acos" },
	{ 0x44447253, 0x7eedf966, 32, "sceVfpuMatrix4Zero" },
	{ 0x449ff969, 0x82626338, 28, "vmidt_q" },
	{ 0x44f65b1a, 0x72c45703, 36, "strlen" },
	{ 0x45528de3, 0x948615dc, 64, "memcpy" },
	{ 0x456a0d78, 0xac318d15, 164, "gta_dl_write_matrix" },
	{ 0x478c9c93, 0xd02011af, 1068, "steinsgate_download_frame" }, /* Steins;Gate (issue #18262) */
	{ 0x497248c9, 0xd12f44fd, 68, "strcpy" },
	{ 0x4a702072, 0x12a4c497, 24, "strlen" },
	{ 0x4b16a5c6, 0x02c74c6c, 24, "vsub_t" },
	{ 0x4bb677da, 0xce6ca526, 184, "memset" }, /* Final FantasyTactics (JPN) */
	{ 0x4c4bdedc, 0xc13ac77c, 624, "dl_write_matrix_5" },
	{ 0x4c75043b, 0x7b0c643b, 512, "gow_vortex_hack" }, /* God of War: Ghost of Sparta vortex timer hack, avoids softlock #8299 */
	{ 0x4c91c556, 0xd1aa896b, 104, "dl_write_material_3" },
	{ 0x4cf38c36, 0x8078181e, 616, "dl_write_matrix" },
	{ 0x4d3e7085, 0xe01d30e4, 324, "memcpy" }, /* PoPoLoCrois (JPN) */
	{ 0x4d72b294, 0x501cddfb, 80, "copysign" },
	{ 0x4ddd83b7, 0xf4ed8d4e, 844, "memcpy" },
	{ 0x4e266783, 0x291b0220, 28, "vsub_t" },
	{ 0x4e595092, 0x8c0bb082, 44, "vmmul_q_transp4" },
	{ 0x4f34fc59, 0x6ecf5b25, 40, "vdiv_t" },
	{ 0x500a949a, 0xfb39133f, 24, "vf2iu_q" },
	{ 0x505ad207, 0x3e4381d7, 428, "takuyo_2_download_frame" },
	{ 0x50d8f01e, 0xa8fa713d, 48, "send_commandi" },
	{ 0x50fa6db2, 0xfb14814a, 544, "rint" },
	{ 0x513ce13c, 0xd7ce97ea, 332, "scalbnf" },
	{ 0x514161da, 0x54d37416, 1416, "__umoddi3" },
	{ 0x51c52d7d, 0xd4d2191c, 360, "cos" },
	{ 0x5287d4b8, 0xabd5806b, 768, "_strtoll_r" },
	{ 0x52d51415, 0x45a75eda, 60, "sceGuClutMode" },
	{ 0x530cbe1c, 0xe9b45d58, 108, "sceGuLightAtt" },
	{ 0x53c9aa23, 0x504a630f, 96, "vmmul_q_5" },
	{ 0x54015ccb, 0xcbc75374, 24, "strlen" }, /* Metal Gear Solid: Peace Walker demo */
	{ 0x5550d87a, 0x851c218c, 168, "dl_write_viewport" },
	{ 0x55c12942, 0x80bfade0, 88, "sceGuBlendFunc" },
	{ 0x5642a63f, 0x3802a792, 456, "orenoimouto_download_frame" }, /* Ore no Imouto ga Konnani Kawaii Wake ga Nai */
	{ 0x56c9929e, 0x8c8c5768, 24, "fabsf" },
	{ 0x572b2d9e, 0x57e6e363, 788, "memcpy_thingy" },
	{ 0x580200b8, 0x40b47c58, 1856, "_realloc_r" },
	{ 0x5961f681, 0xbbd69035, 28, "vfad_q" },
	{ 0x598b91c6, 0x4cf7e036, 2388, "qsort" },
	{ 0x59a0cb08, 0xf5ecf8b6, 28, "copysignf" },
	{ 0x5ae4ec2a, 0x5e133de3, 28, "vector_cross_t" },
	{ 0x5b005f83, 0x75d7c364, 236, "floorf" },
	{ 0x5b103d97, 0x3fd1dd94, 92, "sceVfpuMatrix4RotY" },
	{ 0x5b9d7e9d, 0x4c905694, 196, "_calloc_r" },
	{ 0x5bf7a77b, 0x028e9f66, 324, "sqrtf" },
	{ 0x5c0b3edc, 0x0e48852c, 148, "memmove" }, /* Dissidia 1 (US) */
	{ 0x5e898df4, 0x2c4af6b8, 76, "wcsncmp" },
	{ 0x5f473780, 0x835e3458, 52, "vclamp_q" },
	{ 0x5fc58ed2, 0xc4d48b79, 40, "sceVfpuMatrix4Transform" },
	{ 0x6145029e, 0xf86f0365, 76, "__extendsfdf2" },
	{ 0x62815f41, 0xfa86a131, 656, "scalbn" },
	{ 0x6301fa51, 0x49bd973a, 120, "wcscat" },
	{ 0x649d3305, 0x344f7afd, 464, "takuyo_1_download_frame" },
	{ 0x658b0724, 0x0a690dbd, 36, "strlen" },
	{ 0x66122f0a, 0xb50b2ef9, 296, "dl_write_dither_matrix_5" },
	{ 0x66f7f1be, 0xccbc104a, 256, "memcpy_swizzled" }, /* God Eater 2 */
	{ 0x679e647e, 0x34ecf7f1, 132, "roundf" },
	{ 0x67afe74d, 0x9ec72f52, 4380, "_strtod_r" },
	{ 0x68b22c2a, 0xa4b8b915, 400, "sqrt" },
	{ 0x6962da85, 0xa6dad937, 60, "strrchr" },
	{ 0x69a3c4f7, 0x74859404, 64, "vmmul_q_transp2" },
	{ 0x6ab54910, 0x104ef000, 628, "sd_gundam_g_generation_download_frame" }, /* SD Gundam G Generation World */
	{ 0x6ac2cd44, 0xe042592b, 252, "atvoffroadfurypro_download_frame" }, /* ATV Offroad Fury Pro (US) */
	{ 0x6b022e20, 0xee3fa733, 68, "__negdf2" },
	{ 0x6b2a6347, 0xc0dfcb57, 152, "strcpy" },
	{ 0x6b414832, 0x2c569cb3, 240, "wmemchr" },
	{ 0x6c4cb6d2, 0x5851553a, 44, "vtfm_t" },
	{ 0x6c7b2462, 0xb9ec7bc7, 56, "vmmul_q" },
	{ 0x6ca9cc8f, 0xa485d096, 304, "__ieee754_sqrtf" },
	{ 0x6ccffc75, 0x3d2c148e, 96, "strlwr" },
	{ 0x6e40ec68, 0x1fb5c571, 40, "matrix_copy_q" },
	{ 0x6e9884c8, 0x42a51142, 236, "strncasecmp" },
	{ 0x6f101c5c, 0x4311c144, 276, "floorf" },
	{ 0x6f1731f8, 0x4bbf76c3, 116, "strcmp" },
	{ 0x6f4e1a1a, 0x84df1da0, 68, "sceGupTexMode" },
	{ 0x6f7c9109, 0xb5b8fa47, 688, "danganronpa1_2_download_frame" }, /* Danganronpa 1 */
	{ 0x70649c72, 0x11f6a8da, 16, "fabsf" },
	{ 0x70a6152b, 0x265228e8, 296, "unendingbloodycall_download_frame" }, /* unENDing Bloody Call */
	{ 0x7245b74d, 0xb370ae72, 64, "sceVfpuMatrix4Mul" },
	{ 0x7259d52b, 0x21814a5a, 40, "sceVfpuMatrix4TransformXYZ" },
	{ 0x730f59cc, 0x6c0f5732, 452, "godseaterburst_depthmask_5551" }, /* Gods Eater Burst (US) */
	{ 0x7354fd20, 0x6796d817, 864, "flowers_download_frame" }, /* Flowers */
	{ 0x736b34eb, 0xc702d873, 104, "vmmul_q_transp" },
	{ 0x73a614c0, 0x8f777d52, 792, "danganronpa2_2_download_frame" }, /* Danganronpa 2 */
	{ 0x7499a2ce, 0x8b60d801, 12, "abs" },
	{ 0x74c77fb5, 0x21740cd2, 284, "toheart2_download_frame_2" }, /* To Heart 2 Portable */
	{ 0x74ebbe7d, 0x341463f3, 72, "sceGuColorFunc" },
	{ 0x755a41f9, 0x183bb89a, 60, "vmmul_q" },
	{ 0x757d7ab0, 0xafbc03f5, 948, "kirameki_school_life_download_frame" }, /* Toradora! Portable */
	{ 0x759834c6, 0x9bb12c12, 68, "strcpy" },
	{ 0x75c5a88d, 0x62c9c99f, 276, "sinf" },
	{ 0x7624dde6, 0x03717640, 288, "ZZT3_select_hack" }, /* Zettai Zetsumei Toshi 3 - bypasses softlock on character select screen #4901 */
	{ 0x76c661fe, 0xcbb39990, 364, "sin" },
	{ 0x770c9c07, 0xbf58fd14, 16, "fabsf" },
	{ 0x774e479e, 0xb9634525, 464, "_strtol_r" },
	{ 0x77aeb1c2, 0x3f9aa2ad, 56, "strchr" },
	{ 0x78e8c65b, 0x5a458f33, 148, "memcmp" },
	{ 0x794d1b07, 0x3c183c77, 24, "fabsf" },
	{ 0x795d940a, 0xd0a605f8, 40, "gow_fps_hack" }, /* God of War (all) */
	{ 0x7978a886, 0xcf70b1c9, 56, "wcschr" },
	{ 0x79faa339, 0xfff5a80c, 28, "finitef" },
	{ 0x7c507280, 0x08c288e3, 36, "vector_transform_q_4x4" },
	{ 0x7e33d4ea, 0xf573f937, 208, "memset" }, /* Toukiden (JPN) */
	{ 0x7f1fc0dc, 0xe6be120a, 404, "fmod" },
	{ 0x8126a59f, 0xfa504614, 540, "brandish_download_frame" }, /* Brandish, Zero no Kiseki, and Ao no Kiseki */
	{ 0x828b9892, 0x5af9ff8f, 40, "vector_distance_t" },
	{ 0x83ac3997, 0x1df4b966, 336, "sqrtf" },
	{ 0x84c6cd47, 0x834f4c79, 1284, "powf" },
	{ 0x8734dc1d, 0x155ea493, 24, "vf2iz_q" },
	{ 0x87fe3f7e, 0x621ddebb, 212, "memcpy" },
	{ 0x891ca854, 0xe1c664e9, 2392, "qsort" },
	{ 0x8965d4b0, 0x04adad28, 420, "log10f" },
	{ 0x89e1858b, 0xa11b84e4, 52, "memset" },
	{ 0x8a00e720, 0x7e7dbc81, 232, "_exit" },
	{ 0x8a1f9daa, 0xdecbaf7f, 104, "vmmul_q_transp" },
	{ 0x8a610f34, 0x078ce360, 32, "vector_copy_q_t" },
	{ 0x8c3fd997, 0xa544d0b1, 268, "memcpy" }, /* Valkyrie Profile (US) */
	{ 0x8da0164e, 0x69e9b531, 1040, "grisaianokajitsu_download_frame" }, /* Grisaia no Kajitsu La Fruit de la Grisaia */
	{ 0x8dd0546d, 0xb930ef25, 992, "memmove" }, /* PoPoLoCrois (JPN) */
	{ 0x8df29288, 0x48857e97, 164, "strcat" },
	{ 0x8e48cabd, 0x529ca6b5, 52, "sceVfpuVector3Mul" },
	{ 0x8e97dcb0, 0x3fbaba5c, 104, "vmmul_q_transp" },
	{ 0x8ecf804b, 0xbe7922e5, 572, "worms_copy_normalize_alpha" }, /* Worms Battle Islands (US) */
	{ 0x8ee81b03, 0xd2eef1e7, 28, "vmul_t" },
	{ 0x8f09fb86, 0x93c3c49d, 992, "kirameki_school_life_download_frame" }, /* Hentai Ouji To Warawanai Neko */
	{ 0x8f19c41e, 0x8b987e18, 100, "matrix_mogrify" },
	{ 0x8ff11e9b, 0xed387401, 700, "memmove" }, /* God Eater 2 */
	{ 0x910140c1, 0xa07aa59e, 256, "sceVfpuMatrix4Rot" },
	{ 0x91606bd7, 0x2ae90481, 44, "wmemcpy" },
	{ 0x92c7d2de, 0x74068c9c, 32, "vcross_t" },
	{ 0x93d8a275, 0xba288b26, 32, "vdot_t" },
	{ 0x94c7083b, 0x64a946b4, 2028, "powf" },
	{ 0x94eb1e7d, 0xccca76a4, 680, "shinigamitoshoujo_download_frame" }, /* Shinigami to Shoujo (JP) */
	{ 0x95a52ce1, 0xbc460108, 2036, "_malloc_r" },
	{ 0x95bd33ac, 0x373c019a, 24, "fabsf" },
	{ 0x9705934b, 0x0950d68d, 280, "dl_write_framebuffer_ptr" },
	{ 0x9734cf72, 0x1bc0f3a1, 732, "atanf" },
	{ 0x99b85c5f, 0xce389911, 408, "mytranwars_upload_frame" }, /* Mytran Wars */
	{ 0x99c92881, 0x85c352ea, 592, "orenoimouto_download_frame_2" }, /* Ore no Imouto ga Konnani Kawaii Wake ga Nai */
	{ 0x9a06b9d5, 0xc16c4c20, 76, "dl_write_clut_ptrload" },
	{ 0x9b76c7f2, 0xa41aa805, 1752, "marvelalliance1_copy" }, /* Marvel Ultimate alliance 1 (US) */
	{ 0x9b88b739, 0x267d189e, 88, "strrchr" },
	{ 0x9ce53975, 0xbb88c0e7, 96, "strncpy" },
	{ 0x9d4f5f56, 0xb52f07f2, 808, "memmove" }, /* Jeanne d'Arc (US) */
	{ 0x9e2941c4, 0xa5c5e847, 792, "memcpy" }, /* LittleBigPlanet (US) */
	{ 0x9e6ce11f, 0x9d49f954, 292, "memcpy" }, /* Jeanne d'Arc (US) */
	{ 0x9f269daa, 0x6f0da803, 128, "sceGupScissor" },
	{ 0x9f7919ee, 0xb43982b0, 208, "__fixdfsi" },
	{ 0xa1c9b0a2, 0xc71235bf, 1752, "marvelalliance1_copy" }, /* Marvel Ultimate Alliance 1 (EU) */
	{ 0xa1ca0640, 0xf11182e7, 72, "strcspn" },
	{ 0xa243486b, 0xe51ce224, 272, "cosf" },
	{ 0xa2bcef60, 0xa550a3ef, 92, "sceVfpuMatrix4RotZ" },
	{ 0xa373f55c, 0x65cd757a, 312, "memcpy_swizzled" }, /* God Eater Burst Demo */
	{ 0xa41989db, 0x0f9bf97e, 1304, "pow" },
	{ 0xa44f6227, 0xfdbc12b1, 132, "memcmp" }, /* Popolocrois (US) */
	{ 0xa46cc6ea, 0x720d5775, 44, "sceGupFrontFace" },
	{ 0xa5496728, 0x8afe8f26, 600, "ceil" },
	{ 0xa5ddbbc6, 0x88e89a4d, 56, "isinf" },
	{ 0xa615f6bd, 0x33195dae, 220, "atvoffroadfuryprodemo_download_frame" }, /* ATV Offroad Fury Pro (US) demo */
	{ 0xa662359e, 0x30b829e4, 148, "memcmp" },
	{ 0xa6a03f04, 0x87a911b0, 392, "danganronpa1_1_download_frame" }, /* Danganronpa 1 */
	{ 0xa8390e65, 0xfa087c62, 140, "vtfm_t_q" },
	{ 0xa85e48ee, 0x10b2dc50, 432, "omertachinmokunookitethelegacy_download_frame" }, /* Omerta Chinmoku No Okite The Legacy */
	{ 0xa85fe8ab, 0xb88b1c6f, 52, "vector_sub_t" },
	{ 0xa9194e55, 0xcc586557, 268, "memcpy" },
	{ 0xa91b3d60, 0xbd75105b, 28, "vadd_t" },
	{ 0xab97ec58, 0xc58a7c75, 52, "sceVfpuVector3Div" },
	{ 0xac84fa75, 0x71895c9a, 68, "memcpy" }, /* Marvel Ultimate Alliance 2 */
	{ 0xacc2c11c, 0x3ea28320, 268, "ceilf" },
	{ 0xad67add5, 0x122b8c64, 52, "sceVfpuMatrix4Transfer" },
	{ 0xada952a1, 0xadcea4f5, 60, "vmmul_q_transp5" },
	{ 0xadfbf8fb, 0x8c933193, 56, "fabs" },
	{ 0xae39bac5, 0x1fd6e76b, 628, "gakuenheaven_download_frame" }, /* Gakuen Heaven: Boy's Love Scramble! */
	{ 0xae502263, 0x63135bdd, 24, "vector_sub_t" },
	{ 0xae6cd7df, 0xac82c244, 48, "sceVfpuScalarPow" },
	{ 0xaf85d47f, 0x95ad2921, 1936, "pow" },
	{ 0xafb2c7e5, 0x6c04c8e9, 48, "vtfm_q" },
	{ 0xafc9968e, 0x7d246a5e, 1588, "atan" },
	{ 0xafcb7dfb, 0xc4d72588, 44, "vector_transform_3x4" },
	{ 0xb07f9d82, 0xd79deea9, 536, "brandish_download_frame" }, /* Brandish, and Sora no kiseki 3rd */
	{ 0xb09c9bc1, 0x343a774c, 456, "danganronpa2_1_download_frame" }, /* Danganronpa 2 */
	{ 0xb0db731f, 0x27d3aa1b, 40, "sceVfpuScalarMax" },
	{ 0xb0ef265e, 0x87899f0a, 32, "vector_divide_t_s" },
	{ 0xb183a37b, 0xaa12607b, 32, "vscl_t" },
	{ 0xb1a3e60a, 0x89af9857, 20, "fabs" },
	{ 0xb25670ff, 0x47b4843d, 232, "starocean_clear_framebuf" },
	{ 0xb3fef47f, 0xb27d57c9, 44, "vector_scale_t" },
	{ 0xb43fd507, 0x8ae78029, 84, "send_commandi_stall" },
	{ 0xb43ffbd4, 0xdc446dd2, 324, "atan2f" },
	{ 0xb5fdb308, 0x3e6f4b3f, 36, "vhtfm_t" },
	{ 0xb6a04277, 0xfb1e1a1a, 104, "vmmul_q_transp" },
	{ 0xb726917d, 0x688ac95b, 268, "kagaku_no_ensemble_download_frame" }, /* Toaru Majutsu to Kagaku no Ensemble */
	{ 0xb7448c5f, 0xfdd3b0fc, 356, "atan2f" },
	{ 0xb7d88567, 0xdc22aab1, 820, "memcpy" }, /* Trails in the Sky (US) */
	{ 0xb85dbe63, 0x9f7acf13, 312, "infinity_download_frame" }, /* Never7, Ever17, Remember11 */
	{ 0xb877d3c3, 0x7a7aaa5d, 60, "vmmul_q_2" },
	{ 0xb89aa73b, 0x6f94ba95, 52, "vclamp_t" },
	{ 0xb8bd1f0e, 0x02e9ad87, 156, "sceGuLightSpot" },
	{ 0xb8cfaeeb, 0xfeb2de20, 7548, "_vfprintf_r" },
	{ 0xb97f352e, 0x85661af6, 32, "finitef" },
	{ 0xba76a8e8, 0x53426baa, 544, "soranokiseki_fc_download_frame" }, /* Sora no kiseki FC */
	{ 0xbb3c6592, 0xed319ba4, 132, "sceGuFog" },
	{ 0xbb7d7c93, 0xe4c08577, 124, "__truncdfsf2" },
	{ 0xbdf54d66, 0x079afb96, 200, "sceGuBoneMatrix" },
	{ 0xbe773f78, 0xafd1a70f, 128, "rand" },
	{ 0xbf5d02cc, 0xb8514881, 108, "strcmp" },
	{ 0xbf791954, 0xebef4afb, 396, "expf" },
	{ 0xbfa8c160, 0x38b7753d, 868, "sakurasou_download_frame" }, /* Sakurasou No Pet Na Kanojo */
	{ 0xbfe07e30, 0x5abc4cd1, 808, "memmove" }, /* Final Fantasy Tactics (US) */
	{ 0xc062f254, 0x5ef5dc39, 1076, "kirameki_school_life_download_frame" }, /* Kirameki School Life SP,and Boku wa Tomodati ga Sukunai */
	{ 0xc0feb88c, 0xc04a1dc7, 48, "sceVfpuVector3Neg" },
	{ 0xc1220040, 0xb0599a75, 472, "soranokiseki_sc_download_frame" }, /* Sora no kiseki SC */
	{ 0xc1d4af42, 0xa4c8860f, 964, "persona1_download_frame" }, /* Persona 1 (issue #13079) */
	{ 0xc1f34599, 0xd0b9146b, 116, "__subdf3" },
	{ 0xc3089f66, 0xee6f0a24, 464, "growlanser_create_saveicon" }, /* Growlanswer IV */
	{ 0xc319f0d1, 0x07dd2f45, 888, "__muldf3" },
	{ 0xc35c1030, 0x0b6b6091, 620, "floor" },
	{ 0xc3dbf3e6, 0xc80a0a51, 164, "dl_write_bone_matrix" },
	{ 0xc51519f5, 0xdab342d4, 224, "cosf" },
	{ 0xc52c14b9, 0xaf8c3008, 76, "memcmp" },
	{ 0xc54eae62, 0x622f1e11, 164, "dl_write_bone_matrix_2" },
	{ 0xc6b29de7, 0xd3245198, 656, "starocean_write_stencil" }, /* Star Ocean 1 (US) */
	{ 0xc7b1113c, 0xfdfedab6, 104, "tonyhawkp8_upload_tutorial_frame" }, /* Tony Hawk's Project 8 (US) */
	{ 0xc96e3a08, 0x7ebf49a9, 100, "dl_write_light_color" },
	{ 0xca7cb2c0, 0xb9410618, 680, "kudwafter_download_frame" }, /* Kud Wafter */
	{ 0xcb221200, 0x18386319, 692, "photokano_download_frame" }, /* Photo Kano */
	{ 0xcb7a2edd, 0x603ecfef, 48, "vtfm_p" },
	{ 0xcdf64d21, 0x418b2667, 24, "vzero_q" },
	{ 0xce1c95ee, 0x25b8e2ea, 448, "fmod" },
	{ 0xce4d18a7, 0x5b98859f, 40, "vector_add_t_2" },
	/* Unsafe due to immediates. */
	/* { 0xceb5372d0003d951, 52, "dl_write_stenciltest", }, */
	{ 0xcee11483, 0xb550ce8f, 24, "vocp_q" },
	{ 0xcfecf208, 0x769ed5fd, 272, "cosf" },
	{ 0xd019b067, 0xb58cf6c3, 700, "memmove" }, /* Star Ocean 1 (US) */
	{ 0xd12a3a91, 0xe0040229, 524, "sceGupSetStatus" },
	{ 0xd141d1ef, 0xbfe13ca3, 968, "kirameki_school_life_download_frame" }, /* Kirameki School Life SP,and Boku wa Tomodati ga Sukunai */
	{ 0xd1db467a, 0x23ebe00d, 724, "rewrite_download_frame" }, /* Rewrite Portable */
	{ 0xd1faacfc, 0x711d61e8, 68, "__negdf2" },
	{ 0xd207b065, 0x0a41dd9c, 28, "vmin_q" },
	{ 0xd6d6e0bb, 0x21654778, 24, "vneg_t" },
	{ 0xd7229fee, 0x680e7851, 40, "sceVfpuScalarMin" },
	{ 0xd7567086, 0x0a7f4b05, 144, "wcsncpy" },
	{ 0xd76d1a88, 0x04c7ec2c, 100, "sceGupModelColor" },
	{ 0xd7d350c0, 0xb33a4662, 28, "vadd_q" },
	{ 0xd8005193, 0x1427dca0, 116, "__subdf3" },
	{ 0xd96ba6e4, 0xff86f1bf, 276, "katamari_screenshot_to_565" }, /* Me and My Katamari (US) */
	{ 0xda51dab5, 0x03b06979, 32, "vmidt_q" },
	{ 0xdc0cc8b4, 0x00ecfbf2, 36, "strcmp" },
	{ 0xdcab869a, 0xcf2bacab, 292, "strncasecmp" },
	{ 0xdcdf7e1c, 0x1a3dc260, 372, "strncmp" },
	{ 0xdcfc28e6, 0x24a81bf1, 5476, "_dtoa_r" },
	{ 0xddfa5a85, 0x937aa581, 32, "vdot_q" },
	{ 0xde4286b2, 0xe7f6d3c1, 304, "persona2_download_frame" }, /* Persona 2 (issue #13079) */
	{ 0xdeb6a583, 0x659e3948, 1080, "littlebustersce_download_frame" }, /* Little Busters! Converted Edition (JP) */
	{ 0xe0214719, 0xd8a0aa4e, 104, "strstr" },
	{ 0xe029f069, 0x9ca3a886, 76, "matrix300_transform_by" },
	{ 0xe086d5c9, 0xce89148f, 212, "bokunonatsuyasumi4_download_frame" }, /* Boku no Natsuyasumi 2 and 4, */
	{ 0xe093c2b0, 0x194d52b3, 820, "ff1_battle_effect" }, /* Final Fantasy 1 (US) */
	{ 0xe1107cf3, 0x892724a0, 460, "_memalign_r" },
	{ 0xe1724e6e, 0x29209d97, 24, "vector_length_t_2" },
	{ 0xe1a5d939, 0xcc308195, 68, "wcscmp" },
	{ 0xe2d9106e, 0x5b9e39e6, 80, "strnlen" },
	{ 0xe3154c81, 0xa76515fa, 208, "narisokonai_download_frame" }, /* Narisokonai Eiyuutan */
	{ 0xe32cb5c0, 0x62d1a1c4, 700, "_strtoull_r" },
	{ 0xe3835fb2, 0xc9c04e59, 44, "vmmul_q" },
	{ 0xe527c62d, 0x8613f297, 136, "strcpy" },
	{ 0xe6002fc9, 0xaffd678e, 480, "topx_create_saveicon" }, /* Tales of Phantasia X */
	{ 0xe7b36c2c, 0x1348551d, 148, "tan" },
	{ 0xe83a7a9d, 0x80a21c11, 4448, "_strtod_r" },
	{ 0xe894bda9, 0x09a8a8f9, 1064, "expensive_wipeout_pulse" },
	{ 0xe8ad7719, 0xbe44e7c8, 276, "strchr" },
	{ 0xeabb9c1b, 0x4f83d2b4, 52, "memset_jak" }, /* Crisis Core (US), Jak and Daxter (this is a slow memset and needs to have slow timing) */
	{ 0xeb0f7bf6, 0x3d52ece9, 88, "strncat" },
	{ 0xeb8c0834, 0xd8bbc28c, 416, "fmodf" },
	{ 0xed8918f3, 0x78e9a563, 628, "sd_gundam_g_generation_download_frame" }, /* SD Gundam G Generation Overworld */
	{ 0xedbbe9bf, 0x9fbceca8, 172, "dl_write_viewport2" },
	{ 0xedc3f476, 0x221f96e6, 148, "tanf" },
	{ 0xf1f660fd, 0xf349eac2, 1588, "_malloc_r" },
	{ 0xf2bbff48, 0x07c5dab2, 556, "kingdomhearts_download_frame" },
	{ 0xf38a356a, 0x359dbe06, 28, "vmax_q" },
	{ 0xf3fc2220, 0xed0f2703, 32, "send_commandf" },
	{ 0xf4d797ce, 0xf4ac88cd, 684, "_free_r" },
	{ 0xf4ea7d2e, 0xc943fa02, 224, "sinf" },
	{ 0xf4f8cdf4, 0x79dfc4a4, 224, "sinf" },
	{ 0xf527d906, 0xd69005a0, 848, "photokano_download_frame_2" }, /* Photo Kano */
	{ 0xf52f993e, 0x444b6c52, 44, "sceGupShadeModel" },
	{ 0xf5664188, 0x4b36c638, 468, "scalbn" },
	{ 0xf5e91870, 0xb5b76ddc, 288, "motorstorm_download_frame" }, /* MotorStorm: Arctic Edge */
	{ 0xf5f7826b, 0x4a61767c, 40, "matrix_copy_q" },
	{ 0xf73c094e, 0x492bc163, 396, "hypot" },
	{ 0xf773297d, 0x89ff7a63, 532, "kumonohatateni_download_frame" }, /* Amatsumi Sora ni Kumo no Hatate ni, and Hanakisou */
	{ 0xf7fc691d, 0xb0147e25, 96, "strspn" },
	{ 0xf842aea3, 0xbaa61f29, 32, "vector_length_t" },
	{ 0xf8e0902f, 0x4099a9d6, 2260, "qsort" },
	{ 0xf93d3cd0, 0x93595a6c, 856, "brian_lara_fps_hack" }, /* Brian Lara 2007: Pressure Play */
	{ 0xf972543a, 0xb7df071a, 32, "sceVfpuScalarSqrt" },
	{ 0xf9b00ef1, 0x63e8b9d4, 32, "vscl_q" },
	{ 0xf9ea1bf2, 0xa897ef24, 588, "ceil" },
	{ 0xfa156c48, 0x461eeeb9, 24, "vf2id_q" },
	{ 0xfb4253a1, 0xd9d9df9f, 20, "isnanf" },
	{ 0xfd34a9ad, 0x94fa6241, 76, "__extendsfdf2" },
	{ 0xfe2566ad, 0x957054b7, 232, "suikoden1_and_2_download_frame_2" }, /* Gensou Suikoden 1&2 */
	{ 0xfe4f0280, 0x240008e9, 28, "vavg_q" },
	{ 0xfe5dd338, 0xab862291, 216, "memset" }, /* Metal Gear Solid: Peace Walker demo */
	{ 0xffc8f5f8, 0xf946152c, 192, "dl_write_light_color" },
};

const char *func_hash_name(uint64_t hash, uint32_t size)
{
	size_t lo         = 0;
	size_t hi         = sizeof(func_hashes) / sizeof(func_hashes[0]);
	uint32_t hash_hi  = (uint32_t)(hash >> 32);
	uint32_t hash_lo  = (uint32_t)hash;

	while (lo < hi)
	{
		size_t mid           = lo + (hi - lo) / 2;
		const func_hash_t *f = &func_hashes[mid];

		if (f->hash_hi < hash_hi || (f->hash_hi == hash_hi && f->hash_lo < hash_lo))
			lo = mid + 1;
		else if (f->hash_hi != hash_hi || f->hash_lo != hash_lo)
			hi = mid;
		else
			return f->size == size ? f->name : NULL;
	}
	return NULL;
}
