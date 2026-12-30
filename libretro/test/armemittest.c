/* What the emitters for ARM write against what GNU as makes of the same instructions. ARM64 is that for 64 bits.
 * It writes the code and doesn't run it, so this works on any CPU. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#ifdef ARM64_EMITTER
#include "Common/Arm64Emitter.h"
#else
#include "Common/ArmEmitter.h"
#endif
#include "Common/CodeSpace.h"
#include "Common/LogC.h"

void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }

static u32 code[16];
static int checked, failures;

/* What was written since the last one */
static void check(const char *text, int count, u32 a, u32 b, u32 c, u32 d)
{
   u32 want[4];
   const int written = (int)((code_ptr - (u8 *)code) / 4);
   int i;

   want[0] = a;
   want[1] = b;
   want[2] = c;
   want[3] = d;
   checked++;
   if (written != count || memcmp(code, want, count * 4))
   {
      failures++;
      printf("%s:", text);
      for (i = 0; i < written; i++)
         printf(" %08x", code[i]);
      printf(", not");
      for (i = 0; i < count; i++)
         printf(" %08x", want[i]);
      printf("\n");
   }
   code_ptr = (u8 *)code;
}

#ifdef ARM64_EMITTER
static void test_instructions(void)
{
   { BR(X3); }
   check("br x3", 1, 0xD61F0060, 0x00000000, 0x00000000, 0x00000000);
   { BLR(X30); }
   check("blr x30", 1, 0xD63F03C0, 0x00000000, 0x00000000, 0x00000000);
   { RET(); }
   check("ret", 1, 0xD65F03C0, 0x00000000, 0x00000000, 0x00000000);
   { QuickCallFunction(X1, code_ptr + 8); }
   check("bl .+8", 1, 0x94000002, 0x00000000, 0x00000000, 0x00000000);
   { MRS(X25, FIELD_NZCV); }
   check("mrs x25, nzcv", 1, 0xD53B4219, 0x00000000, 0x00000000, 0x00000000);
   { MSR(FIELD_NZCV, X25); }
   check("msr nzcv, x25", 1, 0xD51B4219, 0x00000000, 0x00000000, 0x00000000);
   { MRS(X16, FIELD_FPCR); }
   check("mrs x16, fpcr", 1, 0xD53B4410, 0x00000000, 0x00000000, 0x00000000);
   { ADD(W1, W2, W3); }
   check("add w1, w2, w3", 1, 0x0B030041, 0x00000000, 0x00000000, 0x00000000);
   { ADD(X1, X2, X3); }
   check("add x1, x2, x3", 1, 0x8B030041, 0x00000000, 0x00000000, 0x00000000);
   { SUB(X1, X2, X3); }
   check("sub x1, x2, x3", 1, 0xCB030041, 0x00000000, 0x00000000, 0x00000000);
   { SUBS(W1, W2, W3); }
   check("subs w1, w2, w3", 1, 0x6B030041, 0x00000000, 0x00000000, 0x00000000);
   { CMP(W1, W2); }
   check("cmp w1, w2", 1, 0x6B02003F, 0x00000000, 0x00000000, 0x00000000);
   { CMP_I(W1, 4095, false); }
   check("cmp w1, #4095", 1, 0x713FFC3F, 0x00000000, 0x00000000, 0x00000000);
   { CMP_I(X1, 1, true); }
   check("cmp x1, #1, lsl #12", 1, 0xF140043F, 0x00000000, 0x00000000, 0x00000000);
   { CMN_I(W1, 7, false); }
   check("cmn w1, #7", 1, 0x31001C3F, 0x00000000, 0x00000000, 0x00000000);
   { NEG(W1, W2); }
   check("neg w1, w2", 1, 0x4B0203E1, 0x00000000, 0x00000000, 0x00000000);
   { AND(W1, W2, W3); }
   check("and w1, w2, w3", 1, 0x0A030041, 0x00000000, 0x00000000, 0x00000000);
   { ORR(X1, X2, X3); }
   check("orr x1, x2, x3", 1, 0xAA030041, 0x00000000, 0x00000000, 0x00000000);
   { ORR_S(W1, W2, W3, ST_LSL, 22); }
   check("orr w1, w2, w3, lsl #22", 1, 0x2A035841, 0x00000000, 0x00000000, 0x00000000);
   { ORN_S(W1, W2, W3, ST_ASR, 24); }
   check("orn w1, w2, w3, asr #24", 1, 0x2AA36041, 0x00000000, 0x00000000, 0x00000000);
   { EOR(W1, W2, W3); }
   check("eor w1, w2, w3", 1, 0x4A030041, 0x00000000, 0x00000000, 0x00000000);
   { TST(W1, W2); }
   check("tst w1, w2", 1, 0x6A02003F, 0x00000000, 0x00000000, 0x00000000);
   { MOV(W1, W2); }
   check("mov w1, w2", 1, 0x2A0203E1, 0x00000000, 0x00000000, 0x00000000);
   { MOV(X1, X2); }
   check("mov x1, x2", 1, 0xAA0203E1, 0x00000000, 0x00000000, 0x00000000);
   { MOV_S(W1, W2, ST_ASR, 7); }
   check("asr w1, w2, #7", 1, 0x13077C41, 0x00000000, 0x00000000, 0x00000000);
   { MOV_S(W1, W2, ST_ROR, 9); }
   check("ror w1, w2, #9", 1, 0x13822441, 0x00000000, 0x00000000, 0x00000000);
   { MOV_S(W1, W2, ST_LSR, 7); }
   check("lsr w1, w2, #7", 1, 0x53077C41, 0x00000000, 0x00000000, 0x00000000);
   { MVN(W1, W2); }
   check("mvn w1, w2", 1, 0x2A2203E1, 0x00000000, 0x00000000, 0x00000000);
   { CSEL(W1, W2, W3, CC_LT); }
   check("csel w1, w2, w3, lt", 1, 0x1A83B041, 0x00000000, 0x00000000, 0x00000000);
   { CSINC(W1, W2, WZR, CC_VC); }
   check("csinc w1, w2, wzr, vc", 1, 0x1A9F7441, 0x00000000, 0x00000000, 0x00000000);
   { CSET(W1, CC_GE); }
   check("cset w1, ge", 1, 0x1A9FB7E1, 0x00000000, 0x00000000, 0x00000000);
   { RBIT(W1, W2); }
   check("rbit w1, w2", 1, 0x5AC00041, 0x00000000, 0x00000000, 0x00000000);
   { REV16(W1, W2); }
   check("rev16 w1, w2", 1, 0x5AC00441, 0x00000000, 0x00000000, 0x00000000);
   { REV32(W1, W2); }
   check("rev w1, w2", 1, 0x5AC00841, 0x00000000, 0x00000000, 0x00000000);
   { CLZ(W1, W2); }
   check("clz w1, w2", 1, 0x5AC01041, 0x00000000, 0x00000000, 0x00000000);
   { UDIV(W1, W2, W3); }
   check("udiv w1, w2, w3", 1, 0x1AC30841, 0x00000000, 0x00000000, 0x00000000);
   { SDIV(W1, W2, W3); }
   check("sdiv w1, w2, w3", 1, 0x1AC30C41, 0x00000000, 0x00000000, 0x00000000);
   { LSLV(W1, W2, W3); }
   check("lsl w1, w2, w3", 1, 0x1AC32041, 0x00000000, 0x00000000, 0x00000000);
   { LSRV(W1, W2, W3); }
   check("lsr w1, w2, w3", 1, 0x1AC32441, 0x00000000, 0x00000000, 0x00000000);
   { ASRV(W1, W2, W3); }
   check("asr w1, w2, w3", 1, 0x1AC32841, 0x00000000, 0x00000000, 0x00000000);
   { RORV(W1, W2, W3); }
   check("ror w1, w2, w3", 1, 0x1AC32C41, 0x00000000, 0x00000000, 0x00000000);
   { MSUB(W1, W2, W3, W4); }
   check("msub w1, w2, w3, w4", 1, 0x1B039041, 0x00000000, 0x00000000, 0x00000000);
   { SMADDL(X1, W2, W3, X4); }
   check("smaddl x1, w2, w3, x4", 1, 0x9B231041, 0x00000000, 0x00000000, 0x00000000);
   { SMSUBL(X1, W2, W3, X4); }
   check("smsubl x1, w2, w3, x4", 1, 0x9B239041, 0x00000000, 0x00000000, 0x00000000);
   { SMULL(X1, W2, W3); }
   check("smull x1, w2, w3", 1, 0x9B237C41, 0x00000000, 0x00000000, 0x00000000);
   { UMADDL(X1, W2, W3, X4); }
   check("umaddl x1, w2, w3, x4", 1, 0x9BA31041, 0x00000000, 0x00000000, 0x00000000);
   { UMSUBL(X1, W2, W3, X4); }
   check("umsubl x1, w2, w3, x4", 1, 0x9BA39041, 0x00000000, 0x00000000, 0x00000000);
   { UMULL(X1, W2, W3); }
   check("umull x1, w2, w3", 1, 0x9BA37C41, 0x00000000, 0x00000000, 0x00000000);
   { LSL(W1, W2, 3); }
   check("lsl w1, w2, #3", 1, 0x531D7041, 0x00000000, 0x00000000, 0x00000000);
   { LSR(X1, X2, 24); }
   check("lsr x1, x2, #24", 1, 0xD358FC41, 0x00000000, 0x00000000, 0x00000000);
   { BFI(X1, X2, 32, 32); }
   check("bfi x1, x2, #32, #32", 1, 0xB3607C41, 0x00000000, 0x00000000, 0x00000000);
   { UBFX(W1, W2, 8, 20); }
   check("ubfx w1, w2, #8, #20", 1, 0x53086C41, 0x00000000, 0x00000000, 0x00000000);
   { SXTB(W1, W2); }
   check("sxtb w1, w2", 1, 0x13001C41, 0x00000000, 0x00000000, 0x00000000);
   { SXTH(W1, W2); }
   check("sxth w1, w2", 1, 0x13003C41, 0x00000000, 0x00000000, 0x00000000);
   { MOVK(X1, 0x1234, 32); }
   check("movk x1, #0x1234, lsl #32", 1, 0xF2C24681, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2R(W1, 0); }
   check("mov w1, #0", 1, 0x52800001, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2R(W1, 0x12340000); }
   check("mov w1, #0x12340000", 1, 0x52A24681, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2R(X1, (u64)0x12340000 << 32 | 0x56780000); }
   check("movz x1, #0x5678, lsl #16; movk x1, #0x1234, lsl #48", 2, 0xD2AACF01, 0xF2E24681, 0x00000000, 0x00000000);
   { MOVI2R(W1, 0xFFFF1234); }
   check("mov w1, #0xffff1234", 1, 0x129DB961, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2R(W1, 0xFF00FF00); }
   check("mov w1, #0xff00ff00", 1, 0x32089FE1, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2R(X1, (u64)0x0F0F0F0F << 32 | 0x0F0F0F0F); }
   check("mov x1, #0x0f0f0f0f0f0f0f0f", 1, 0xB200CFE1, 0x00000000, 0x00000000, 0x00000000);
   { ANDI2R(W1, W2, 0x3F, INVALID_REG); }
   check("and w1, w2, #0x3f", 1, 0x12001441, 0x00000000, 0x00000000, 0x00000000);
   { ANDI2R(X1, X2, ((u64)0x55555555 << 32) | 0x55555555, INVALID_REG); }
   check("and x1, x2, #0x5555555555555555", 1, 0x9200F041, 0x00000000, 0x00000000, 0x00000000);
   { ANDI2R(W1, W2, ~3U, INVALID_REG); }
   check("and w1, w2, #0xfffffffc", 1, 0x121E7441, 0x00000000, 0x00000000, 0x00000000);
   { ORRI2R(W1, W2, 1 << 23, INVALID_REG); }
   check("orr w1, w2, #0x800000", 1, 0x32090041, 0x00000000, 0x00000000, 0x00000000);
   { TSTI2R(W1, 1 << 24, INVALID_REG); }
   check("tst w1, #0x1000000", 1, 0x7208003F, 0x00000000, 0x00000000, 0x00000000);
   { ADDI2R(W1, W2, 0x123, INVALID_REG); }
   check("add w1, w2, #0x123", 1, 0x11048C41, 0x00000000, 0x00000000, 0x00000000);
   { ADDI2R(W1, W2, (u64)(s64)-4, INVALID_REG); }
   check("sub w1, w2, #4", 1, 0x51001041, 0x00000000, 0x00000000, 0x00000000);
   { SUBI2R(X1, X2, 0x123000, INVALID_REG); }
   check("sub x1, x2, #0x123, lsl #12", 1, 0xD1448C41, 0x00000000, 0x00000000, 0x00000000);
   { SUBSI2R(W24, W24, 9, INVALID_REG); }
   check("subs w24, w24, #9", 1, 0x71002718, 0x00000000, 0x00000000, 0x00000000);
   { CMPI2R(X1, (u64)0x12340000 << 32 | 0x56780000, X3); }
   check("movz x3, #0x5678, lsl #16; movk x3, #0x1234, lsl #48; cmp x1, x3", 3, 0xD2AACF03, 0xF2E24683, 0xEB03003F, 0x00000000);
   { LDR(INDEX_UNSIGNED, W1, X2, 16380); }
   check("ldr w1, [x2, #16380]", 1, 0xB97FFC41, 0x00000000, 0x00000000, 0x00000000);
   { LDR(INDEX_UNSIGNED, X1, X2, 8); }
   check("ldr x1, [x2, #8]", 1, 0xF9400441, 0x00000000, 0x00000000, 0x00000000);
   { LDRB(INDEX_UNSIGNED, W1, X2, 4095); }
   check("ldrb w1, [x2, #4095]", 1, 0x397FFC41, 0x00000000, 0x00000000, 0x00000000);
   { LDRH(INDEX_UNSIGNED, W1, X2, 2); }
   check("ldrh w1, [x2, #2]", 1, 0x79400441, 0x00000000, 0x00000000, 0x00000000);
   { LDRSB(INDEX_UNSIGNED, W1, X2, 1); }
   check("ldrsb w1, [x2, #1]", 1, 0x39C00441, 0x00000000, 0x00000000, 0x00000000);
   { LDRSH(INDEX_UNSIGNED, W1, X2, 2); }
   check("ldrsh w1, [x2, #2]", 1, 0x79C00441, 0x00000000, 0x00000000, 0x00000000);
   { STR(INDEX_UNSIGNED, W1, X2, 0); }
   check("str w1, [x2]", 1, 0xB9000041, 0x00000000, 0x00000000, 0x00000000);
   { STRB(INDEX_UNSIGNED, WZR, X3, 0); }
   check("strb wzr, [x3]", 1, 0x3900007F, 0x00000000, 0x00000000, 0x00000000);
   { STRH(INDEX_UNSIGNED, W1, X2, 2); }
   check("strh w1, [x2, #2]", 1, 0x79000441, 0x00000000, 0x00000000, 0x00000000);
   { LDUR(W1, X2, -255); }
   check("ldur w1, [x2, #-255]", 1, 0xB8501041, 0x00000000, 0x00000000, 0x00000000);
   { LDURH(W1, X2, 255); }
   check("ldurh w1, [x2, #255]", 1, 0x784FF041, 0x00000000, 0x00000000, 0x00000000);
   { LDR_R(W1, X28, W3, false); }
   check("ldr w1, [x28, w3, uxtw]", 1, 0xB8634B81, 0x00000000, 0x00000000, 0x00000000);
   { LDR_R(X1, X28, X3, false); }
   check("ldr x1, [x28, x3]", 1, 0xF8636B81, 0x00000000, 0x00000000, 0x00000000);
   { LDRB_R(W1, X28, W3); }
   check("ldrb w1, [x28, w3, uxtw]", 1, 0x38634B81, 0x00000000, 0x00000000, 0x00000000);
   { LDRH_R(W1, X28, W3); }
   check("ldrh w1, [x28, w3, uxtw]", 1, 0x78634B81, 0x00000000, 0x00000000, 0x00000000);
   { LDRSB_R(W1, X28, W3); }
   check("ldrsb w1, [x28, w3, uxtw]", 1, 0x38E34B81, 0x00000000, 0x00000000, 0x00000000);
   { LDRSH_R(W1, X28, W3); }
   check("ldrsh w1, [x28, w3, uxtw]", 1, 0x78E34B81, 0x00000000, 0x00000000, 0x00000000);
   { STR_R(W1, X28, W3); }
   check("str w1, [x28, w3, uxtw]", 1, 0xB8234B81, 0x00000000, 0x00000000, 0x00000000);
   { STRB_R(W1, X28, W3); }
   check("strb w1, [x28, w3, uxtw]", 1, 0x38234B81, 0x00000000, 0x00000000, 0x00000000);
   { STRH_R(W1, X28, W3); }
   check("strh w1, [x28, w3, uxtw]", 1, 0x78234B81, 0x00000000, 0x00000000, 0x00000000);
   { LDP(INDEX_SIGNED, W1, W3, X2, -256); }
   check("ldp w1, w3, [x2, #-256]", 1, 0x29600C41, 0x00000000, 0x00000000, 0x00000000);
   { STP(INDEX_SIGNED, X1, X3, X2, 504); }
   check("stp x1, x3, [x2, #504]", 1, 0xA91F8C41, 0x00000000, 0x00000000, 0x00000000);
   { STP(INDEX_PRE, X29, X30, SP, -32); }
   check("stp x29, x30, [sp, #-32]!", 1, 0xA9BE7BFD, 0x00000000, 0x00000000, 0x00000000);
   { LDR_F(32, INDEX_UNSIGNED, S1, X2, 4); }
   check("ldr s1, [x2, #4]", 1, 0xBD400441, 0x00000000, 0x00000000, 0x00000000);
   { LDR_F(128, INDEX_UNSIGNED, Q1, X2, 16); }
   check("ldr q1, [x2, #16]", 1, 0x3DC00441, 0x00000000, 0x00000000, 0x00000000);
   { LDR_F(16, INDEX_UNSIGNED, S3, X0, 4); }
   check("ldr h3, [x0, #4]", 1, 0x7D400803, 0x00000000, 0x00000000, 0x00000000);
   { STR_F(64, INDEX_UNSIGNED, D1, X2, 8); }
   check("str d1, [x2, #8]", 1, 0xFD000441, 0x00000000, 0x00000000, 0x00000000);
   { LDUR_F(128, Q1, X2, -1); }
   check("ldur q1, [x2, #-1]", 1, 0x3CDFF041, 0x00000000, 0x00000000, 0x00000000);
   { STUR_F(64, D1, X2, 3); }
   check("stur d1, [x2, #3]", 1, 0xFC003041, 0x00000000, 0x00000000, 0x00000000);
   { LDR_FR(32, S1, X28, W3); }
   check("ldr s1, [x28, w3, uxtw]", 1, 0xBC634B81, 0x00000000, 0x00000000, 0x00000000);
   { STR_FR(32, S1, X28, W3); }
   check("str s1, [x28, w3, uxtw]", 1, 0xBC234B81, 0x00000000, 0x00000000, 0x00000000);
   { LDP_F(64, INDEX_SIGNED, D0, D1, X3, 0); }
   check("ldp d0, d1, [x3]", 1, 0x6D400460, 0x00000000, 0x00000000, 0x00000000);
   { STP_F(32, INDEX_SIGNED, S1, S2, X27, 128); }
   check("stp s1, s2, [x27, #128]", 1, 0x2D100B61, 0x00000000, 0x00000000, 0x00000000);
   { LD1(32, 3, Q4, X3); }
   check("ld1 {v4.4s-v6.4s}, [x3], #48", 1, 0x4CDF6864, 0x00000000, 0x00000000, 0x00000000);
   { ST1(32, 4, Q4, X4); }
   check("st1 {v4.4s-v7.4s}, [x4], #64", 1, 0x4C9F2884, 0x00000000, 0x00000000, 0x00000000);
   { FMOV(S1, S2); }
   check("fmov s1, s2", 1, 0x1E204041, 0x00000000, 0x00000000, 0x00000000);
   { FMOV(S1, W2); }
   check("fmov s1, w2", 1, 0x1E270041, 0x00000000, 0x00000000, 0x00000000);
   { FMOV(W1, S2); }
   check("fmov w1, s2", 1, 0x1E260041, 0x00000000, 0x00000000, 0x00000000);
   { FABS(S1, S2); }
   check("fabs s1, s2", 1, 0x1E20C041, 0x00000000, 0x00000000, 0x00000000);
   { FNEG(S1, S2); }
   check("fneg s1, s2", 1, 0x1E214041, 0x00000000, 0x00000000, 0x00000000);
   { FSQRT(S1, S2); }
   check("fsqrt s1, s2", 1, 0x1E21C041, 0x00000000, 0x00000000, 0x00000000);
   { FADD(S1, S2, S3); }
   check("fadd s1, s2, s3", 1, 0x1E232841, 0x00000000, 0x00000000, 0x00000000);
   { FSUB(S1, S2, S3); }
   check("fsub s1, s2, s3", 1, 0x1E233841, 0x00000000, 0x00000000, 0x00000000);
   { FMUL(S1, S2, S3); }
   check("fmul s1, s2, s3", 1, 0x1E230841, 0x00000000, 0x00000000, 0x00000000);
   { FNMUL(S1, S2, S3); }
   check("fnmul s1, s2, s3", 1, 0x1E238841, 0x00000000, 0x00000000, 0x00000000);
   { FDIV(S1, S2, S3); }
   check("fdiv s1, s2, s3", 1, 0x1E231841, 0x00000000, 0x00000000, 0x00000000);
   { FMAX(S1, S2, S3); }
   check("fmax s1, s2, s3", 1, 0x1E234841, 0x00000000, 0x00000000, 0x00000000);
   { FMIN(S1, S2, S3); }
   check("fmin s1, s2, s3", 1, 0x1E235841, 0x00000000, 0x00000000, 0x00000000);
   { FMADD(S1, S2, S3, S4); }
   check("fmadd s1, s2, s3, s4", 1, 0x1F031041, 0x00000000, 0x00000000, 0x00000000);
   { FMSUB(S1, S2, S3, S4); }
   check("fmsub s1, s2, s3, s4", 1, 0x1F039041, 0x00000000, 0x00000000, 0x00000000);
   { FCMP(S1, S2); }
   check("fcmp s1, s2", 1, 0x1E222020, 0x00000000, 0x00000000, 0x00000000);
   { FCMP_0(S1); }
   check("fcmp s1, #0.0", 1, 0x1E202028, 0x00000000, 0x00000000, 0x00000000);
   { FCSEL(S1, S2, S3, CC_VC); }
   check("fcsel s1, s2, s3, vc", 1, 0x1E237C41, 0x00000000, 0x00000000, 0x00000000);
   { SCVTF(S1, S2); }
   check("scvtf s1, s2", 1, 0x5E21D841, 0x00000000, 0x00000000, 0x00000000);
   { FCVTS(S1, S2, ROUND_N); }
   check("fcvtns s1, s2", 1, 0x5E21A841, 0x00000000, 0x00000000, 0x00000000);
   { FCVTS(S1, S2, ROUND_Z); }
   check("fcvtzs s1, s2", 1, 0x5EA1B841, 0x00000000, 0x00000000, 0x00000000);
   { FCVTS(S1, S2, ROUND_P); }
   check("fcvtps s1, s2", 1, 0x5EA1A841, 0x00000000, 0x00000000, 0x00000000);
   { FCVTS(S1, S2, ROUND_M); }
   check("fcvtms s1, s2", 1, 0x5E21B841, 0x00000000, 0x00000000, 0x00000000);
   { FCVTZS_I(S1, S2, 5); }
   check("fcvtzs s1, s2, #5", 1, 0x5F3BFC41, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2F(S1, 31.0f, W3, true); }
   check("fmov s1, #-31.0", 1, 0x1E37F001, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2F(S1, 0.0f, W3, false); }
   check("fmov s1, wzr", 1, 0x1E2703E1, 0x00000000, 0x00000000, 0x00000000);
   { MOV_V(Q1, Q2); }
   check("mov v1.16b, v2.16b", 1, 0x4EA21C41, 0x00000000, 0x00000000, 0x00000000);
   { AND_V(Q1, Q2, Q3); }
   check("and v1.16b, v2.16b, v3.16b", 1, 0x4E231C41, 0x00000000, 0x00000000, 0x00000000);
   { ORR_V(D1, D2, D3); }
   check("orr v1.8b, v2.8b, v3.8b", 1, 0x0EA31C41, 0x00000000, 0x00000000, 0x00000000);
   { EOR_V(Q1, Q2, Q3); }
   check("eor v1.16b, v2.16b, v3.16b", 1, 0x6E231C41, 0x00000000, 0x00000000, 0x00000000);
   { FNEG_V(32, Q1, Q2); }
   check("fneg v1.4s, v2.4s", 1, 0x6EA0F841, 0x00000000, 0x00000000, 0x00000000);
   { FADD_V(32, Q1, Q2, Q3); }
   check("fadd v1.4s, v2.4s, v3.4s", 1, 0x4E23D441, 0x00000000, 0x00000000, 0x00000000);
   { FMUL_V(32, D1, D2, D3); }
   check("fmul v1.2s, v2.2s, v3.2s", 1, 0x2E23DC41, 0x00000000, 0x00000000, 0x00000000);
   { FMLA_V(32, Q1, Q2, Q3); }
   check("fmla v1.4s, v2.4s, v3.4s", 1, 0x4E23CC41, 0x00000000, 0x00000000, 0x00000000);
   { FMAXNM_V(32, Q1, Q2, Q3); }
   check("fmaxnm v1.4s, v2.4s, v3.4s", 1, 0x4E23C441, 0x00000000, 0x00000000, 0x00000000);
   { FMINNM_V(32, Q1, Q2, Q3); }
   check("fminnm v1.4s, v2.4s, v3.4s", 1, 0x4EA3C441, 0x00000000, 0x00000000, 0x00000000);
   { FCMEQ_V(32, Q1, Q2, Q3); }
   check("fcmeq v1.4s, v2.4s, v3.4s", 1, 0x4E23E441, 0x00000000, 0x00000000, 0x00000000);
   { SMAX_V(32, Q1, Q2, Q3); }
   check("smax v1.4s, v2.4s, v3.4s", 1, 0x4EA36441, 0x00000000, 0x00000000, 0x00000000);
   { FMUL_E(Q1, Q2, Q3, 0); }
   check("fmul v1.4s, v2.4s, v3.s[0]", 1, 0x4F839041, 0x00000000, 0x00000000, 0x00000000);
   { FMLA_E(Q1, Q2, Q3, 3); }
   check("fmla v1.4s, v2.4s, v3.s[3]", 1, 0x4FA31841, 0x00000000, 0x00000000, 0x00000000);
   { SCVTF_V(32, Q1, Q2, 7); }
   check("scvtf v1.4s, v2.4s, #7", 1, 0x4F39E441, 0x00000000, 0x00000000, 0x00000000);
   { UCVTF_V(32, Q1, Q2, 0); }
   check("ucvtf v1.4s, v2.4s", 1, 0x6E21D841, 0x00000000, 0x00000000, 0x00000000);
   { UCVTF_V(32, D1, D2, 15); }
   check("ucvtf v1.2s, v2.2s, #15", 1, 0x2F31E441, 0x00000000, 0x00000000, 0x00000000);
   { FCVTZU_V(32, Q1, Q2); }
   check("fcvtzu v1.4s, v2.4s", 1, 0x6EA1B841, 0x00000000, 0x00000000, 0x00000000);
   { SHL_V(32, Q1, Q2, 16); }
   check("shl v1.4s, v2.4s, #16", 1, 0x4F305441, 0x00000000, 0x00000000, 0x00000000);
   { USHR_V(32, Q1, Q2, 1); }
   check("ushr v1.4s, v2.4s, #1", 1, 0x6F3F0441, 0x00000000, 0x00000000, 0x00000000);
   { SXTL(8, Q1, D2); }
   check("sxtl v1.8h, v2.8b", 1, 0x0F08A441, 0x00000000, 0x00000000, 0x00000000);
   { UXTL(16, Q1, D2); }
   check("uxtl v1.4s, v2.4h", 1, 0x2F10A441, 0x00000000, 0x00000000, 0x00000000);
   { XTN(8, D1, Q2); }
   check("xtn v1.8b, v2.8h", 1, 0x0E212841, 0x00000000, 0x00000000, 0x00000000);
   { UQXTN(16, D1, Q2); }
   check("uqxtn v1.4h, v2.4s", 1, 0x2E614841, 0x00000000, 0x00000000, 0x00000000);
   { SHRN(16, D1, Q2, 15); }
   check("shrn v1.4h, v2.4s, #15", 1, 0x0F118441, 0x00000000, 0x00000000, 0x00000000);
   { EXT(Q1, Q2, Q3, 12); }
   check("ext v1.16b, v2.16b, v3.16b, #12", 1, 0x6E036041, 0x00000000, 0x00000000, 0x00000000);
   { INS(32, Q1, 3, Q2, 0); }
   check("mov v1.s[3], v2.s[0]", 1, 0x6E1C0441, 0x00000000, 0x00000000, 0x00000000);
   { UMOV(32, W1, Q2, 0); }
   check("umov w1, v2.s[0]", 1, 0x0E043C41, 0x00000000, 0x00000000, 0x00000000);
   { DUP(32, Q1, W2); }
   check("dup v1.4s, w2", 1, 0x4E040C41, 0x00000000, 0x00000000, 0x00000000);
   { MOVI(Q1, 0, 0); }
   check("movi v1.4s, #0", 1, 0x4F000401, 0x00000000, 0x00000000, 0x00000000);
   { MVNI(Q1, 0x80, 16); }
   check("mvni v1.4s, #0x80, lsl #16", 1, 0x6F044401, 0x00000000, 0x00000000, 0x00000000);
   { const FixupBranch f = CBZ(W1); MOV(W0, W0); SetJumpTarget(f); }
   check("cbz w1, .+8; mov w0, w0", 2, 0x34000041, 0x2A0003E0, 0x00000000, 0x00000000);
   { const FixupBranch f = TBNZ(W1, 5); MOV(W0, W0); SetJumpTarget(f); }
   check("tbnz w1, #5, .+8; mov w0, w0", 2, 0x37280041, 0x2A0003E0, 0x00000000, 0x00000000);
   { const FixupBranch f = B_CC(CC_LE); const u8 *start = code_ptr - 4; B_CC_TO(CC_NEQ, start); B_TO(start); MOV(W0, W0); SetJumpTarget(f); }
   check("b.le .+16; b.ne .-4; b .-8; mov w0, w0", 4, 0x5400008D, 0x54FFFFE1, 0x17FFFFFE, 0x2A0003E0);
}
#else
static void test_instructions(void)
{
   { BX(R_LR); }
   check("bx lr", 1, 0xE12FFF1E, 0x00000000, 0x00000000, 0x00000000);
   { BLX(R1); }
   check("blx r1", 1, 0xE12FFF31, 0x00000000, 0x00000000, 0x00000000);
   { BKPT(0x1234); }
   check("bkpt #0x1234", 1, 0xE1212374, 0x00000000, 0x00000000, 0x00000000);
   { PUSH(1 << R4 | 1 << R5 | 1 << R_LR); }
   check("push {r4, r5, lr}", 1, 0xE92D4030, 0x00000000, 0x00000000, 0x00000000);
   { POP(1 << R4 | 1 << R5 | 1 << R_PC); }
   check("pop {r4, r5, pc}", 1, 0xE8BD8030, 0x00000000, 0x00000000, 0x00000000);
   { STMIA(R10, false, 1 << R0 | 1 << R3); }
   check("stm r10, {r0, r3}", 1, 0xE88A0009, 0x00000000, 0x00000000, 0x00000000);
   { LDMIA(R9, true, 1 << R1 | 1 << R12); }
   check("ldm r9!, {r1, r12}", 1, 0xE8B91002, 0x00000000, 0x00000000, 0x00000000);
   { AND(R1, R2, R3); }
   check("and r1, r2, r3", 1, 0xE0021003, 0x00000000, 0x00000000, 0x00000000);
   { EOR(R1, R2, IMM(0xFF)); }
   check("eor r1, r2, #0xff", 1, 0xE22210FF, 0x00000000, 0x00000000, 0x00000000);
   { SUB(R1, R2, SHIFT(R3, ST_LSL, 5)); }
   check("sub r1, r2, r3, lsl #5", 1, 0xE0421283, 0x00000000, 0x00000000, 0x00000000);
   { SUBS(R7, R7, R14); }
   check("subs r7, r7, r14", 1, 0xE057700E, 0x00000000, 0x00000000, 0x00000000);
   { RSB(R1, R2, IMM(0)); }
   check("rsb r1, r2, #0", 1, 0xE2621000, 0x00000000, 0x00000000, 0x00000000);
   { ADD(R1, R2, SHIFT_R(R3, ST_ROR, R4)); }
   check("add r1, r2, r3, ror r4", 1, 0xE0821473, 0x00000000, 0x00000000, 0x00000000);
   { ADC(R1, R2, R3); }
   check("adc r1, r2, r3", 1, 0xE0A21003, 0x00000000, 0x00000000, 0x00000000);
   { SBC(R1, R2, R3); }
   check("sbc r1, r2, r3", 1, 0xE0C21003, 0x00000000, 0x00000000, 0x00000000);
   { ORR(R1, R2, SHIFT(R3, ST_ASR, 31)); }
   check("orr r1, r2, r3, asr #31", 1, 0xE1821FC3, 0x00000000, 0x00000000, 0x00000000);
   { BIC(R1, R2, IMM_ROT(0xC0, 4)); }
   check("bic r1, r2, #0xc0, 8", 1, 0xE3C214C0, 0x00000000, 0x00000000, 0x00000000);
   { TST(R1, R2); }
   check("tst r1, r2", 1, 0xE1110002, 0x00000000, 0x00000000, 0x00000000);
   { CMP(R1, IMM(7)); }
   check("cmp r1, #7", 1, 0xE3510007, 0x00000000, 0x00000000, 0x00000000);
   { CMN(R1, IMM(7)); }
   check("cmn r1, #7", 1, 0xE3710007, 0x00000000, 0x00000000, 0x00000000);
   { MOV(R1, R2); }
   check("mov r1, r2", 1, 0xE1A01002, 0x00000000, 0x00000000, 0x00000000);
   { MVN(R1, SHIFT(R2, ST_LSL, 1)); }
   check("mvn r1, r2, lsl #1", 1, 0xE1E01082, 0x00000000, 0x00000000, 0x00000000);
   { MVNS(R1, SHIFT(R2, ST_ASR, 24)); }
   check("mvns r1, r2, asr #24", 1, 0xE1F01C42, 0x00000000, 0x00000000, 0x00000000);
   { LSL(R1, R2, 3); }
   check("lsl r1, r2, #3", 1, 0xE1A01182, 0x00000000, 0x00000000, 0x00000000);
   { LSL(R1, R2, 0); }
   check("mov r1, r2", 1, 0xE1A01002, 0x00000000, 0x00000000, 0x00000000);
   { LSR(R1, R2, 31); }
   check("lsr r1, r2, #31", 1, 0xE1A01FA2, 0x00000000, 0x00000000, 0x00000000);
   { LSR_R(R1, R2, R3); }
   check("lsr r1, r2, r3", 1, 0xE1A01332, 0x00000000, 0x00000000, 0x00000000);
   { UBFX(R1, R2, 3, 5); }
   check("ubfx r1, r2, #3, #5", 1, 0xE7E411D2, 0x00000000, 0x00000000, 0x00000000);
   { BFI(R1, R2, 23, 1); }
   check("bfi r1, r2, #23, #1", 1, 0xE7D71B92, 0x00000000, 0x00000000, 0x00000000);
   { SXTB(R1, R2); }
   check("sxtb r1, r2", 1, 0xE6AF1072, 0x00000000, 0x00000000, 0x00000000);
   { SXTH(R1, R2); }
   check("sxth r1, r2", 1, 0xE6BF1072, 0x00000000, 0x00000000, 0x00000000);
   { CLZ(R1, R2); }
   check("clz r1, r2", 1, 0xE16F1F12, 0x00000000, 0x00000000, 0x00000000);
   { RBIT(R1, R2); }
   check("rbit r1, r2", 1, 0xE6FF1F32, 0x00000000, 0x00000000, 0x00000000);
   { REV(R1, R2); }
   check("rev r1, r2", 1, 0xE6BF1F32, 0x00000000, 0x00000000, 0x00000000);
   { REV16(R1, R2); }
   check("rev16 r1, r2", 1, 0xE6BF1FB2, 0x00000000, 0x00000000, 0x00000000);
   { MUL(R1, R2, R3); }
   check("mul r1, r3, r2", 1, 0xE0010293, 0x00000000, 0x00000000, 0x00000000);
   { UMULL(R1, R2, R3, R4); }
   check("umull r1, r2, r3, r4", 1, 0xE0821493, 0x00000000, 0x00000000, 0x00000000);
   { SMULL(R1, R2, R3, R4); }
   check("smull r1, r2, r3, r4", 1, 0xE0C21493, 0x00000000, 0x00000000, 0x00000000);
   { UMLAL(R1, R2, R3, R4); }
   check("umlal r1, r2, r3, r4", 1, 0xE0A21493, 0x00000000, 0x00000000, 0x00000000);
   { SMLAL(R1, R2, R3, R4); }
   check("smlal r1, r2, r3, r4", 1, 0xE0E21493, 0x00000000, 0x00000000, 0x00000000);
   { UDIV(R1, R2, R3); }
   check("udiv r1, r2, r3", 1, 0xE731F312, 0x00000000, 0x00000000, 0x00000000);
   { SDIV(R1, R2, R3); }
   check("sdiv r1, r2, r3", 1, 0xE711F312, 0x00000000, 0x00000000, 0x00000000);
   { MRS(R8); }
   check("mrs r8, apsr", 1, 0xE10F8000, 0x00000000, 0x00000000, 0x00000000);
   { MSR(R8); }
   check("msr apsr_nzcvq, r8", 1, 0xE128F008, 0x00000000, 0x00000000, 0x00000000);
   { LDR(R1, R2, 4095); }
   check("ldr r1, [r2, #4095]", 1, 0xE5921FFF, 0x00000000, 0x00000000, 0x00000000);
   { LDRB(R1, R2, -1023); }
   check("ldrb r1, [r2, #-1023]", 1, 0xE55213FF, 0x00000000, 0x00000000, 0x00000000);
   { LDRH(R1, R2, 254); }
   check("ldrh r1, [r2, #254]", 1, 0xE1D21FBE, 0x00000000, 0x00000000, 0x00000000);
   { LDRSB(R1, R2, -255); }
   check("ldrsb r1, [r2, #-255]", 1, 0xE1521FDF, 0x00000000, 0x00000000, 0x00000000);
   { LDRSH(R1, R2, 18); }
   check("ldrsh r1, [r2, #18]", 1, 0xE1D211F2, 0x00000000, 0x00000000, 0x00000000);
   { STR(R1, R2, 0); }
   check("str r1, [r2]", 1, 0xE5821000, 0x00000000, 0x00000000, 0x00000000);
   { STRB(R1, R2, 1); }
   check("strb r1, [r2, #1]", 1, 0xE5C21001, 0x00000000, 0x00000000, 0x00000000);
   { STRH(R1, R2, -2); }
   check("strh r1, [r2, #-2]", 1, 0xE14210B2, 0x00000000, 0x00000000, 0x00000000);
   { LDR_R(R1, R2, SHIFT(R3, ST_LSL, 2)); }
   check("ldr r1, [r2, r3, lsl #2]", 1, 0xE7921103, 0x00000000, 0x00000000, 0x00000000);
   { LDRB_R(R1, R2, R3); }
   check("ldrb r1, [r2, r3]", 1, 0xE7D21003, 0x00000000, 0x00000000, 0x00000000);
   { LDRH_R(R1, R2, R3); }
   check("ldrh r1, [r2, r3]", 1, 0xE19210B3, 0x00000000, 0x00000000, 0x00000000);
   { LDRSB_R(R1, R2, R3); }
   check("ldrsb r1, [r2, r3]", 1, 0xE19210D3, 0x00000000, 0x00000000, 0x00000000);
   { LDRSH_R(R1, R2, R3); }
   check("ldrsh r1, [r2, r3]", 1, 0xE19210F3, 0x00000000, 0x00000000, 0x00000000);
   { STR_R(R1, R2, R3); }
   check("str r1, [r2, r3]", 1, 0xE7821003, 0x00000000, 0x00000000, 0x00000000);
   { STRB_R(R1, R2, R3); }
   check("strb r1, [r2, r3]", 1, 0xE7C21003, 0x00000000, 0x00000000, 0x00000000);
   { STRH_R(R1, R2, R3); }
   check("strh r1, [r2, r3]", 1, 0xE18210B3, 0x00000000, 0x00000000, 0x00000000);
   { PLD(R0, 64); }
   check("pld [r0, #64]", 1, 0xF5D0F040, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2R(R3, 0xFF000000); }
   check("mov r3, #0xff000000", 1, 0xE3A034FF, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2R(R3, 0xFFFFFFFF); }
   check("mvn r3, #0", 1, 0xE3E03000, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2R(R3, 0x1234); }
   check("movw r3, #0x1234", 1, 0xE3013234, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2R(R3, 0x9ABC5678); }
   check("movw r3, #0x5678; movt r3, #0x9abc", 2, 0xE3053678, 0xE3493ABC, 0x00000000, 0x00000000);
   { MOVI2FR(R3, 2.0f, false); }
   check("mov r3, #0x40000000", 1, 0xE3A03101, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2FR(R3, -4.0f, false); }
   check("movw r3, #0; movt r3, #0xc080", 2, 0xE3003000, 0xE34C3080, 0x00000000, 0x00000000);
   { ADDI2R(R1, R2, 0x3F0, R3); }
   check("add r1, r2, #0x3f0", 1, 0xE2821E3F, 0x00000000, 0x00000000, 0x00000000);
   { ADDI2R(R1, R2, 0xFFFFFFFC, R3); }
   check("sub r1, r2, #4", 1, 0xE2421004, 0x00000000, 0x00000000, 0x00000000);
   { ADDI2R(R1, R2, 0x1234, R3); }
   check("add r1, r2, #0x1200; add r1, r1, #0x34", 2, 0xE2821C12, 0xE2811034, 0x00000000, 0x00000000);
   { ADDI2R(R1, R2, 0xFFFFEDCC, R3); }
   check("sub r1, r2, #0x1200; sub r1, r1, #0x34", 2, 0xE2421C12, 0xE2411034, 0x00000000, 0x00000000);
   { ADDI2R(R1, R2, 0x12345678, R3); }
   check("movw r3, #0x5678; movt r3, #0x1234; add r1, r2, r3", 3, 0xE3053678, 0xE3413234, 0xE0821003, 0x00000000);
   { ANDI2R(R1, R2, 0xFF00, R3); }
   check("and r1, r2, #0xff00", 1, 0xE2021CFF, 0x00000000, 0x00000000, 0x00000000);
   { ANDI2R(R1, R2, 0xFFFF00FF, R3); }
   check("bic r1, r2, #0xff00", 1, 0xE3C21CFF, 0x00000000, 0x00000000, 0x00000000);
   { ANDI2R(R1, R2, 0x1FFF, R3); }
   check("ubfx r1, r2, #0, #13", 1, 0xE7EC1052, 0x00000000, 0x00000000, 0x00000000);
   { ANDI2R(R1, R2, 0x01FFFF80, R3); }
   check("bic r1, r2, #0x7f; bic r1, r1, #0xfe000000", 2, 0xE3C2107F, 0xE3C114FE, 0x00000000, 0x00000000);
   { ANDI2R(R1, R2, 0x55555555, R3); }
   check("movw r3, #0x5555; movt r3, #0x5555; and r1, r2, r3", 3, 0xE3053555, 0xE3453555, 0xE0021003, 0x00000000);
   { ORI2R(R1, R2, 0x3FC, R3); }
   check("orr r1, r2, #0x3fc", 1, 0xE3821FFF, 0x00000000, 0x00000000, 0x00000000);
   { ORI2R(R1, R2, 0x1234, R3); }
   check("orr r1, r2, #0x234; orr r1, r1, #0x1000", 2, 0xE3821F8D, 0xE3811A01, 0x00000000, 0x00000000);
   { ORI2R(R1, R2, 0x55555555, R3); }
   check("movw r3, #0x5555; movt r3, #0x5555; orr r1, r2, r3", 3, 0xE3053555, 0xE3453555, 0xE1821003, 0x00000000);
   { CMPI2R(R1, 0xFFFFFFFF, R3); }
   check("cmn r1, #1", 1, 0xE3710001, 0x00000000, 0x00000000, 0x00000000);
   { CMPI2R(R1, 0x1234, R3); }
   check("movw r3, #0x1234; cmp r1, r3", 2, 0xE3013234, 0xE1510003, 0x00000000, 0x00000000);
   { VMOV(S1, S30); }
   check("vmov.f32 s1, s30", 1, 0xEEF00A4F, 0x00000000, 0x00000000, 0x00000000);
   { VMOV(S31, R2); }
   check("vmov s31, r2", 1, 0xEE0F2A90, 0x00000000, 0x00000000, 0x00000000);
   { VMOV(R2, S31); }
   check("vmov r2, s31", 1, 0xEE1F2A90, 0x00000000, 0x00000000, 0x00000000);
   { VMOV(D3, D17); }
   check("vmov.f64 d3, d17", 1, 0xEEB03B61, 0x00000000, 0x00000000, 0x00000000);
   { VMOV(Q9, Q2); }
   check("vorr q9, q2, q2", 1, 0xF2642154, 0x00000000, 0x00000000, 0x00000000);
   { VABS(S3, S18); }
   check("vabs.f32 s3, s18", 1, 0xEEF01AC9, 0x00000000, 0x00000000, 0x00000000);
   { VNEG(S3, S18); }
   check("vneg.f32 s3, s18", 1, 0xEEF11A49, 0x00000000, 0x00000000, 0x00000000);
   { VSQRT(S3, S18); }
   check("vsqrt.f32 s3, s18", 1, 0xEEF11AC9, 0x00000000, 0x00000000, 0x00000000);
   { VADD(S3, S18, S5); }
   check("vadd.f32 s3, s18, s5", 1, 0xEE791A22, 0x00000000, 0x00000000, 0x00000000);
   { VADD(D3, D18, D5); }
   check("vadd.f64 d3, d18, d5", 1, 0xEE323B85, 0x00000000, 0x00000000, 0x00000000);
   { VSUB(S3, S18, S5); }
   check("vsub.f32 s3, s18, s5", 1, 0xEE791A62, 0x00000000, 0x00000000, 0x00000000);
   { VMUL(S3, S18, S5); }
   check("vmul.f32 s3, s18, s5", 1, 0xEE691A22, 0x00000000, 0x00000000, 0x00000000);
   { VNMUL(S3, S18, S5); }
   check("vnmul.f32 s3, s18, s5", 1, 0xEE691A62, 0x00000000, 0x00000000, 0x00000000);
   { VDIV(S3, S18, S5); }
   check("vdiv.f32 s3, s18, s5", 1, 0xEEC91A22, 0x00000000, 0x00000000, 0x00000000);
   { VMLA(S3, S18, S5); }
   check("vmla.f32 s3, s18, s5", 1, 0xEE491A22, 0x00000000, 0x00000000, 0x00000000);
   { VMLS(S3, S18, S5); }
   check("vmls.f32 s3, s18, s5", 1, 0xEE491A62, 0x00000000, 0x00000000, 0x00000000);
   { VCMP(S3, S18); }
   check("vcmp.f32 s3, s18", 1, 0xEEF41A49, 0x00000000, 0x00000000, 0x00000000);
   { VCMP_0(S3); }
   check("vcmp.f32 s3, #0.0", 1, 0xEEF51A40, 0x00000000, 0x00000000, 0x00000000);
   { VCVT(S3, S18, TO_INT | IS_SIGNED); }
   check("vcvtr.s32.f32 s3, s18", 1, 0xEEFD1A49, 0x00000000, 0x00000000, 0x00000000);
   { VCVT(S3, S18, TO_INT | IS_SIGNED | ROUND_TO_ZERO); }
   check("vcvt.s32.f32 s3, s18", 1, 0xEEFD1AC9, 0x00000000, 0x00000000, 0x00000000);
   { VCVT(S3, S18, TO_INT | ROUND_TO_ZERO); }
   check("vcvt.u32.f32 s3, s18", 1, 0xEEFC1AC9, 0x00000000, 0x00000000, 0x00000000);
   { VCVT(S3, S18, TO_FLOAT | IS_SIGNED); }
   check("vcvt.f32.s32 s3, s18", 1, 0xEEF81AC9, 0x00000000, 0x00000000, 0x00000000);
   { VCVT(S3, S18, TO_FLOAT); }
   check("vcvt.f32.u32 s3, s18", 1, 0xEEF81A49, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2F(S3, 1.0f, R0, false); }
   check("vmov.f32 s3, #1.0", 1, 0xEEF71A00, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2F(S3, 0.265625f, R0, true); }
   check("vmov.f32 s3, #-0.265625", 1, 0xEEFD1A01, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2F(S3, 31.0f, R0, false); }
   check("vmov.f32 s3, #31.0", 1, 0xEEF31A0F, 0x00000000, 0x00000000, 0x00000000);
   { MOVI2F(S3, 0.0f, R0, false); }
   check("mov r0, #0; vmov s3, r0", 2, 0xE3A00000, 0xEE010A90, 0x00000000, 0x00000000);
   { MOVIU2F(S3, 0x7FFFFFFF, R0); }
   check("mvn r0, #0x80000000; vmov s3, r0", 2, 0xE3E00102, 0xEE010A90, 0x00000000, 0x00000000);
   { VMRS_APSR(); }
   check("vmrs apsr_nzcv, fpscr", 1, 0xEEF1FA10, 0x00000000, 0x00000000, 0x00000000);
   { VMRS(R3); }
   check("vmrs r3, fpscr", 1, 0xEEF13A10, 0x00000000, 0x00000000, 0x00000000);
   { VMSR(R3); }
   check("vmsr fpscr, r3", 1, 0xEEE13A10, 0x00000000, 0x00000000, 0x00000000);
   { VLDR(S3, R2, 1020); }
   check("vldr s3, [r2, #1020]", 1, 0xEDD21AFF, 0x00000000, 0x00000000, 0x00000000);
   { VLDR(D19, R2, -8); }
   check("vldr d19, [r2, #-8]", 1, 0xED523B02, 0x00000000, 0x00000000, 0x00000000);
   { VSTR(S18, R2, -1020); }
   check("vstr s18, [r2, #-1020]", 1, 0xED029AFF, 0x00000000, 0x00000000, 0x00000000);
   { VLDMIA(R2, true, S3, 4); }
   check("vldmia r2!, {s3-s6}", 1, 0xECF21A04, 0x00000000, 0x00000000, 0x00000000);
   { VSTMIA(R2, false, S18, 14); }
   check("vstmia r2, {s18-s31}", 1, 0xEC829A0E, 0x00000000, 0x00000000, 0x00000000);
   { VSTMIA(R2, false, D4, 2); }
   check("vstmia r2, {d4-d5}", 1, 0xEC824B04, 0x00000000, 0x00000000, 0x00000000);
   { VPUSH(D8, 8); }
   check("vpush {d8-d15}", 1, 0xED2D8B10, 0x00000000, 0x00000000, 0x00000000);
   { VPOP(D8, 8); }
   check("vpop {d8-d15}", 1, 0xECBD8B10, 0x00000000, 0x00000000, 0x00000000);
   { VAND(Q1, Q9, Q3); }
   check("vand q1, q9, q3", 1, 0xF20221D6, 0x00000000, 0x00000000, 0x00000000);
   { VORR(D1, D19, D3); }
   check("vorr d1, d19, d3", 1, 0xF2231193, 0x00000000, 0x00000000, 0x00000000);
   { VEOR(Q1, Q9, Q3); }
   check("veor q1, q9, q3", 1, 0xF30221D6, 0x00000000, 0x00000000, 0x00000000);
   { VADD_V(F_32, Q1, Q9, Q3); }
   check("vadd.f32 q1, q9, q3", 1, 0xF2022DC6, 0x00000000, 0x00000000, 0x00000000);
   { VADD_V(I_16, D1, D9, D3); }
   check("vadd.i16 d1, d9, d3", 1, 0xF2191803, 0x00000000, 0x00000000, 0x00000000);
   { VMUL_V(F_32, D1, D19, D3); }
   check("vmul.f32 d1, d19, d3", 1, 0xF3031D93, 0x00000000, 0x00000000, 0x00000000);
   { VMUL_V(I_32, Q1, Q9, Q3); }
   check("vmul.i32 q1, q9, q3", 1, 0xF22229D6, 0x00000000, 0x00000000, 0x00000000);
   { VMLA_V(F_32, Q1, Q9, Q3); }
   check("vmla.f32 q1, q9, q3", 1, 0xF2022DD6, 0x00000000, 0x00000000, 0x00000000);
   { VMLA_V(I_8, Q1, Q9, Q3); }
   check("vmla.i8 q1, q9, q3", 1, 0xF20229C6, 0x00000000, 0x00000000, 0x00000000);
   { VFMA_V(Q1, Q9, Q3); }
   check("vfma.f32 q1, q9, q3", 1, 0xF2022CD6, 0x00000000, 0x00000000, 0x00000000);
   { VMUL_E(Q1, Q9, QScalar(Q3, 3)); }
   check("vmul.f32 q1, q9, d7[1]", 1, 0xF3A229E7, 0x00000000, 0x00000000, 0x00000000);
   { VMLA_E(Q1, Q9, QScalar(Q3, 0)); }
   check("vmla.f32 q1, q9, d6[0]", 1, 0xF3A221C6, 0x00000000, 0x00000000, 0x00000000);
   { VCLT_V(I_32 | I_UNSIGNED, Q1, Q9, Q3); }
   check("vcgt.u32 q1, q3, q9", 1, 0xF3262362, 0x00000000, 0x00000000, 0x00000000);
   { VCLT_V(I_16 | I_SIGNED, D1, D9, D3); }
   check("vcgt.s16 d1, d3, d9", 1, 0xF2131309, 0x00000000, 0x00000000, 0x00000000);
   { VCLT_V(F_32, Q1, Q9, Q3); }
   check("vcgt.f32 q1, q3, q9", 1, 0xF3262E62, 0x00000000, 0x00000000, 0x00000000);
   { VSHL_V(I_32, Q1, Q9, 1); }
   check("vshl.i32 q1, q9, #1", 1, 0xF2A12572, 0x00000000, 0x00000000, 0x00000000);
   { VSHL_V(I_8, D1, D9, 7); }
   check("vshl.i8 d1, d9, #7", 1, 0xF28F1519, 0x00000000, 0x00000000, 0x00000000);
   { VSHL_R(I_16 | I_UNSIGNED, D1, D9, D3); }
   check("vshl.u16 d1, d9, d3", 1, 0xF3131409, 0x00000000, 0x00000000, 0x00000000);
   { VSHR_V(I_32 | I_UNSIGNED, Q1, Q9, 16); }
   check("vshr.u32 q1, q9, #16", 1, 0xF3B02072, 0x00000000, 0x00000000, 0x00000000);
   { VSHR_V(I_32, Q1, Q9, 31); }
   check("vshr.s32 q1, q9, #31", 1, 0xF2A12072, 0x00000000, 0x00000000, 0x00000000);
   { VSHR_V(I_16, D1, D9, 16); }
   check("vshr.s16 d1, d9, #16", 1, 0xF2901019, 0x00000000, 0x00000000, 0x00000000);
   { VSHLL(I_16, Q1, D9, 5); }
   check("vshll.s16 q1, d9, #5", 1, 0xF2952A19, 0x00000000, 0x00000000, 0x00000000);
   { VSHLL(I_16, Q1, D9, 16); }
   check("vshll.i16 q1, d9, #16", 1, 0xF3B62309, 0x00000000, 0x00000000, 0x00000000);
   { VSHLL(I_8, Q1, D9, 8); }
   check("vshll.i8 q1, d9, #8", 1, 0xF3B22309, 0x00000000, 0x00000000, 0x00000000);
   { VMOVL(I_8 | I_UNSIGNED, Q1, D9); }
   check("vmovl.u8 q1, d9", 1, 0xF3882A19, 0x00000000, 0x00000000, 0x00000000);
   { VMOVL(I_16 | I_SIGNED, Q1, D9); }
   check("vmovl.s16 q1, d9", 1, 0xF2902A19, 0x00000000, 0x00000000, 0x00000000);
   { VSHRN(I_32, D1, Q9, 15); }
   check("vshrn.i32 d1, q9, #15", 1, 0xF2911832, 0x00000000, 0x00000000, 0x00000000);
   { VMOVN(I_16, D1, Q9); }
   check("vmovn.i16 d1, q9", 1, 0xF3B21222, 0x00000000, 0x00000000, 0x00000000);
   { VQMOVN(I_32 | I_UNSIGNED, D1, Q9); }
   check("vqmovn.u32 d1, q9", 1, 0xF3B612E2, 0x00000000, 0x00000000, 0x00000000);
   { VQMOVN(I_16 | I_SIGNED, D1, Q9); }
   check("vqmovn.s16 d1, q9", 1, 0xF3B212A2, 0x00000000, 0x00000000, 0x00000000);
   { VCVT_V(F_32 | I_UNSIGNED, Q1, Q9); }
   check("vcvt.f32.u32 q1, q9", 1, 0xF3BB26E2, 0x00000000, 0x00000000, 0x00000000);
   { VCVT_V(I_32 | I_SIGNED, D1, D9); }
   check("vcvt.s32.f32 d1, d9", 1, 0xF3BB1709, 0x00000000, 0x00000000, 0x00000000);
   { VCVTF32F16(Q1, D9); }
   check("vcvt.f32.f16 q1, d9", 1, 0xF3B62709, 0x00000000, 0x00000000, 0x00000000);
   { VDUP(I_32, Q9, R6); }
   check("vdup.32 q9, r6", 1, 0xEEA26B90, 0x00000000, 0x00000000, 0x00000000);
   { VDUP(I_16, D9, R6); }
   check("vdup.16 d9, r6", 1, 0xEE896B30, 0x00000000, 0x00000000, 0x00000000);
   { VDUP(I_8, Q1, R6); }
   check("vdup.8 q1, r6", 1, 0xEEE26B10, 0x00000000, 0x00000000, 0x00000000);
   { VDUP_E(F_32, Q1, D19, 1); }
   check("vdup.32 q1, d19[1]", 1, 0xF3BC2C63, 0x00000000, 0x00000000, 0x00000000);
   { VDUP_E(I_8, D1, D19, 5); }
   check("vdup.8 d1, d19[5]", 1, 0xF3BB1C23, 0x00000000, 0x00000000, 0x00000000);
   { VMOV_I(Q3, 1.0f / 128.0f); }
   check("vmov.i32 q3, #0x3c000000", 1, 0xF283665C, 0x00000000, 0x00000000, 0x00000000);
   { VMOV_I(D2, 1.0f); }
   check("vmov.f32 d2, #1.0", 1, 0xF2872F10, 0x00000000, 0x00000000, 0x00000000);
   { VMOV_R(D2, R3, R4); }
   check("vmov d2, r3, r4", 1, 0xEC443B12, 0x00000000, 0x00000000, 0x00000000);
   { VLD1(F_32, Q2, R3, 2, ALIGN_NONE, R_PC); }
   check("vld1.32 {d4, d5}, [r3]", 1, 0xF4234A8F, 0x00000000, 0x00000000, 0x00000000);
   { VLD1(I_32, D18, R3, 1, ALIGN_NONE, REG_UPDATE); }
   check("vld1.32 {d18}, [r3]!", 1, 0xF463278D, 0x00000000, 0x00000000, 0x00000000);
   { VST1(F_32, Q2, R3, 2, ALIGN_128, REG_UPDATE); }
   check("vst1.32 {d4, d5}, [r3:128]!", 1, 0xF4034AAD, 0x00000000, 0x00000000, 0x00000000);
   { VST1(I_8, D4, R3, 4, ALIGN_NONE, R2); }
   check("vst1.8 {d4, d5, d6, d7}, [r3], r2", 1, 0xF4034202, 0x00000000, 0x00000000, 0x00000000);
   { VLD1_lane(I_8, D2, R0, 3, false, R_PC); }
   check("vld1.8 {d2[3]}, [r0]", 1, 0xF4A0206F, 0x00000000, 0x00000000, 0x00000000);
   { VLD1_lane(I_16, D2, R0, 1, true, R_PC); }
   check("vld1.16 {d2[1]}, [r0:16]", 1, 0xF4A0245F, 0x00000000, 0x00000000, 0x00000000);
   { VLD1_lane(F_32, Q1, R0, 3, true, R_PC); }
   check("vld1.32 {d3[1]}, [r0:32]", 1, 0xF4A038BF, 0x00000000, 0x00000000, 0x00000000);
   { VST1_lane(F_32, D2, R0, 0, false, REG_UPDATE); }
   check("vst1.32 {d2[0]}, [r0]!", 1, 0xF480280D, 0x00000000, 0x00000000, 0x00000000);
   { VLD1_all_lanes(F_32, Q3, R4, true, REG_UPDATE); }
   check("vld1.32 {d6[], d7[]}, [r4:32]!", 1, 0xF4A46CBD, 0x00000000, 0x00000000, 0x00000000);
   { VLD1_all_lanes(I_16, D2, R4, true, R_PC); }
   check("vld1.16 {d2[]}, [r4:16]", 1, 0xF4A42C5F, 0x00000000, 0x00000000, 0x00000000);
   { SetCC(CC_EQ); MOVI2R(R1, 1); SetCC(CC_AL); MOVI2R(R1, 1); }
   check("moveq r1, #1; mov r1, #1", 2, 0x03A01001, 0xE3A01001, 0x00000000, 0x00000000);
   { SetCC(CC_GT); VMOV(S3, S18); SetCC(CC_AL); VCMP(S3, S18); }
   check("vmovgt.f32 s3, s18; vcmp.f32 s3, s18", 2, 0xCEF01A49, 0xEEF41A49, 0x00000000, 0x00000000);
   { const FixupBranch f = B_CC(CC_LE); const u8 *start = code_ptr - 4; B_CC_TO(CC_NEQ, start); B_TO(start); MOV(R0, R0); SetJumpTarget(f); }
   check("ble .+16; bne .-4; b .-8; mov r0, r0", 4, 0xDA000002, 0x1AFFFFFD, 0xEAFFFFFC, 0xE1A00000);
   { QuickCallFunction(R1, code_ptr + 8); }
   check("bl .+8", 1, 0xEB000000, 0x00000000, 0x00000000, 0x00000000);
}
#endif

int main(void)
{
   code_ptr = (u8 *)code;
   test_instructions();
#ifdef ARM64_EMITTER
   printf("arm64emittest: %s, %d instructions\n", failures ? "FAIL" : "ok", checked);
#else
   printf("armemittest: %s, %d instructions\n", failures ? "FAIL" : "ok", checked);
#endif
   return failures ? 1 : 0;
}
