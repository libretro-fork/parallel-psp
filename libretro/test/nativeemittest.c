/* What the emitters for RISC-V and LoongArch write against what GNU as makes of the same instructions. LOONGARCH64_EMITTER is that
 * for LoongArch, RISCV_EMITTER that for RISC-V. They write the code and don't run it, so this works on any CPU. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/CodeSpace.h"
#include "Common/LogC.h"
#ifdef LOONGARCH64_EMITTER
#include "Common/LoongArch64Emitter.h"
#else
#include "Common/RiscVEmitter.h"
#endif

CPUInfo cpu_info;

void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }

static u32 code[16];
static int checked, failures;

/* What was written since the last one: size bytes of these */
static void check(const char *text, int size, u32 a, u32 b, u32 c, u32 d)
{
   u32 want[4];
   const int written = (int)(code_ptr - (u8 *)code);
   int i;

   want[0] = a;
   want[1] = b;
   want[2] = c;
   want[3] = d;
   checked++;
   if (written != size || memcmp(code, want, size))
   {
      failures++;
      printf("%s: %d bytes", text, written);
      for (i = 0; i < written; i += 2)
         printf(" %04x", ((const u16 *)code)[i / 2]);
      printf(", not %d", size);
      for (i = 0; i < size; i += 2)
         printf(" %04x", ((const u16 *)want)[i / 2]);
      printf("\n");
   }
   code_ptr = (u8 *)code;
}

#ifdef LOONGARCH64_EMITTER
static void test_instructions(void)
{
   { ADD_W(R29, R25, R6); }
   check("add.w $r29, $r25, $r6", 4, 0x00101B3D, 0x00000000, 0x00000000, 0x00000000);
   { ADD_W(R9, R25, R5); }
   check("add.w $r9, $r25, $r5", 4, 0x00101729, 0x00000000, 0x00000000, 0x00000000);
   { ADD_D(R27, R14, R28); }
   check("add.d $r27, $r14, $r28", 4, 0x0010F1DB, 0x00000000, 0x00000000, 0x00000000);
   { ADD_D(R30, R22, R27); }
   check("add.d $r30, $r22, $r27", 4, 0x0010EEDE, 0x00000000, 0x00000000, 0x00000000);
   { SUB_W(R31, R9, R13); }
   check("sub.w $r31, $r9, $r13", 4, 0x0011353F, 0x00000000, 0x00000000, 0x00000000);
   { SUB_W(R5, R18, R30); }
   check("sub.w $r5, $r18, $r30", 4, 0x00117A45, 0x00000000, 0x00000000, 0x00000000);
   { SUB_D(R17, R19, R16); }
   check("sub.d $r17, $r19, $r16", 4, 0x0011C271, 0x00000000, 0x00000000, 0x00000000);
   { SUB_D(R23, R11, R3); }
   check("sub.d $r23, $r11, $r3", 4, 0x00118D77, 0x00000000, 0x00000000, 0x00000000);
   { ADDI_W(R9, R2, -547); }
   check("addi.w $r9, $r2, -547", 4, 0x02B77449, 0x00000000, 0x00000000, 0x00000000);
   { ADDI_W(R14, R29, -1455); }
   check("addi.w $r14, $r29, -1455", 4, 0x02A947AE, 0x00000000, 0x00000000, 0x00000000);
   { ADDI_D(R9, R31, -1911); }
   check("addi.d $r9, $r31, -1911", 4, 0x02E227E9, 0x00000000, 0x00000000, 0x00000000);
   { ADDI_D(R21, R3, 86); }
   check("addi.d $r21, $r3, 86", 4, 0x02C15875, 0x00000000, 0x00000000, 0x00000000);
   { SLT(R3, R20, R28); }
   check("slt $r3, $r20, $r28", 4, 0x00127283, 0x00000000, 0x00000000, 0x00000000);
   { SLT(R8, R3, R9); }
   check("slt $r8, $r3, $r9", 4, 0x00122468, 0x00000000, 0x00000000, 0x00000000);
   { SLTU(R28, R4, R15); }
   check("sltu $r28, $r4, $r15", 4, 0x0012BC9C, 0x00000000, 0x00000000, 0x00000000);
   { SLTU(R1, R11, R18); }
   check("sltu $r1, $r11, $r18", 4, 0x0012C961, 0x00000000, 0x00000000, 0x00000000);
   { SLTI(R14, R30, 146); }
   check("slti $r14, $r30, 146", 4, 0x02024BCE, 0x00000000, 0x00000000, 0x00000000);
   { SLTI(R20, R5, -1695); }
   check("slti $r20, $r5, -1695", 4, 0x022584B4, 0x00000000, 0x00000000, 0x00000000);
   { SLTUI(R17, R23, -95); }
   check("sltui $r17, $r23, -95", 4, 0x027E86F1, 0x00000000, 0x00000000, 0x00000000);
   { SLTUI(R31, R4, -726); }
   check("sltui $r31, $r4, -726", 4, 0x0274A89F, 0x00000000, 0x00000000, 0x00000000);
   { AND(R9, R2, R6); }
   check("and $r9, $r2, $r6", 4, 0x00149849, 0x00000000, 0x00000000, 0x00000000);
   { AND(R7, R30, R10); }
   check("and $r7, $r30, $r10", 4, 0x0014ABC7, 0x00000000, 0x00000000, 0x00000000);
   { OR(R21, R10, R17); }
   check("or $r21, $r10, $r17", 4, 0x00154555, 0x00000000, 0x00000000, 0x00000000);
   { OR(R25, R7, R10); }
   check("or $r25, $r7, $r10", 4, 0x001528F9, 0x00000000, 0x00000000, 0x00000000);
   { XOR(R15, R17, R22); }
   check("xor $r15, $r17, $r22", 4, 0x0015DA2F, 0x00000000, 0x00000000, 0x00000000);
   { XOR(R6, R9, R12); }
   check("xor $r6, $r9, $r12", 4, 0x0015B126, 0x00000000, 0x00000000, 0x00000000);
   { ANDN(R26, R1, R9); }
   check("andn $r26, $r1, $r9", 4, 0x0016A43A, 0x00000000, 0x00000000, 0x00000000);
   { ANDN(R2, R1, R1); }
   check("andn $r2, $r1, $r1", 4, 0x00168422, 0x00000000, 0x00000000, 0x00000000);
   { ORN(R24, R17, R18); }
   check("orn $r24, $r17, $r18", 4, 0x00164A38, 0x00000000, 0x00000000, 0x00000000);
   { ORN(R7, R17, R16); }
   check("orn $r7, $r17, $r16", 4, 0x00164227, 0x00000000, 0x00000000, 0x00000000);
   { ANDI(R8, R30, 3662); }
   check("andi $r8, $r30, 3662", 4, 0x03793BC8, 0x00000000, 0x00000000, 0x00000000);
   { ANDI(R4, R22, 3540); }
   check("andi $r4, $r22, 3540", 4, 0x037752C4, 0x00000000, 0x00000000, 0x00000000);
   { ORI(R22, R16, 3220); }
   check("ori $r22, $r16, 3220", 4, 0x03B25216, 0x00000000, 0x00000000, 0x00000000);
   { ORI(R17, R10, 1762); }
   check("ori $r17, $r10, 1762", 4, 0x039B8951, 0x00000000, 0x00000000, 0x00000000);
   { XORI(R8, R11, 1627); }
   check("xori $r8, $r11, 1627", 4, 0x03D96D68, 0x00000000, 0x00000000, 0x00000000);
   { XORI(R27, R29, 1144); }
   check("xori $r27, $r29, 1144", 4, 0x03D1E3BB, 0x00000000, 0x00000000, 0x00000000);
   { MUL_D(R13, R12, R2); }
   check("mul.d $r13, $r12, $r2", 4, 0x001D898D, 0x00000000, 0x00000000, 0x00000000);
   { MUL_D(R27, R5, R1); }
   check("mul.d $r27, $r5, $r1", 4, 0x001D84BB, 0x00000000, 0x00000000, 0x00000000);
   { MULW_D_WU(R3, R21, R24); }
   check("mulw.d.wu $r3, $r21, $r24", 4, 0x001FE2A3, 0x00000000, 0x00000000, 0x00000000);
   { MULW_D_WU(R29, R9, R14); }
   check("mulw.d.wu $r29, $r9, $r14", 4, 0x001FB93D, 0x00000000, 0x00000000, 0x00000000);
   { DIV_W(R6, R2, R3); }
   check("div.w $r6, $r2, $r3", 4, 0x00200C46, 0x00000000, 0x00000000, 0x00000000);
   { DIV_W(R22, R27, R13); }
   check("div.w $r22, $r27, $r13", 4, 0x00203776, 0x00000000, 0x00000000, 0x00000000);
   { MOD_W(R28, R17, R22); }
   check("mod.w $r28, $r17, $r22", 4, 0x0020DA3C, 0x00000000, 0x00000000, 0x00000000);
   { MOD_W(R10, R20, R8); }
   check("mod.w $r10, $r20, $r8", 4, 0x0020A28A, 0x00000000, 0x00000000, 0x00000000);
   { DIV_WU(R23, R10, R2); }
   check("div.wu $r23, $r10, $r2", 4, 0x00210957, 0x00000000, 0x00000000, 0x00000000);
   { DIV_WU(R15, R6, R6); }
   check("div.wu $r15, $r6, $r6", 4, 0x002118CF, 0x00000000, 0x00000000, 0x00000000);
   { MOD_WU(R9, R15, R1); }
   check("mod.wu $r9, $r15, $r1", 4, 0x002185E9, 0x00000000, 0x00000000, 0x00000000);
   { MOD_WU(R9, R12, R31); }
   check("mod.wu $r9, $r12, $r31", 4, 0x0021FD89, 0x00000000, 0x00000000, 0x00000000);
   { SLL_W(R11, R18, R11); }
   check("sll.w $r11, $r18, $r11", 4, 0x00172E4B, 0x00000000, 0x00000000, 0x00000000);
   { SLL_W(R8, R2, R31); }
   check("sll.w $r8, $r2, $r31", 4, 0x00177C48, 0x00000000, 0x00000000, 0x00000000);
   { SRL_W(R29, R10, R7); }
   check("srl.w $r29, $r10, $r7", 4, 0x00179D5D, 0x00000000, 0x00000000, 0x00000000);
   { SRL_W(R12, R6, R1); }
   check("srl.w $r12, $r6, $r1", 4, 0x001784CC, 0x00000000, 0x00000000, 0x00000000);
   { SRA_W(R11, R13, R3); }
   check("sra.w $r11, $r13, $r3", 4, 0x00180DAB, 0x00000000, 0x00000000, 0x00000000);
   { SRA_W(R16, R9, R17); }
   check("sra.w $r16, $r9, $r17", 4, 0x00184530, 0x00000000, 0x00000000, 0x00000000);
   { ROTR_W(R21, R7, R8); }
   check("rotr.w $r21, $r7, $r8", 4, 0x001B20F5, 0x00000000, 0x00000000, 0x00000000);
   { ROTR_W(R17, R25, R1); }
   check("rotr.w $r17, $r25, $r1", 4, 0x001B0731, 0x00000000, 0x00000000, 0x00000000);
   { SLLI_W(R3, R9, 5); }
   check("slli.w $r3, $r9, 5", 4, 0x00409523, 0x00000000, 0x00000000, 0x00000000);
   { SLLI_W(R5, R13, 2); }
   check("slli.w $r5, $r13, 2", 4, 0x004089A5, 0x00000000, 0x00000000, 0x00000000);
   { SRLI_W(R13, R1, 19); }
   check("srli.w $r13, $r1, 19", 4, 0x0044CC2D, 0x00000000, 0x00000000, 0x00000000);
   { SRLI_W(R10, R21, 14); }
   check("srli.w $r10, $r21, 14", 4, 0x0044BAAA, 0x00000000, 0x00000000, 0x00000000);
   { SRAI_W(R3, R19, 9); }
   check("srai.w $r3, $r19, 9", 4, 0x0048A663, 0x00000000, 0x00000000, 0x00000000);
   { SRAI_W(R22, R29, 24); }
   check("srai.w $r22, $r29, 24", 4, 0x0048E3B6, 0x00000000, 0x00000000, 0x00000000);
   { ROTRI_W(R25, R11, 31); }
   check("rotri.w $r25, $r11, 31", 4, 0x004CFD79, 0x00000000, 0x00000000, 0x00000000);
   { ROTRI_W(R5, R10, 9); }
   check("rotri.w $r5, $r10, 9", 4, 0x004CA545, 0x00000000, 0x00000000, 0x00000000);
   { SLLI_D(R2, R27, 54); }
   check("slli.d $r2, $r27, 54", 4, 0x0041DB62, 0x00000000, 0x00000000, 0x00000000);
   { SLLI_D(R24, R23, 17); }
   check("slli.d $r24, $r23, 17", 4, 0x004146F8, 0x00000000, 0x00000000, 0x00000000);
   { SRLI_D(R30, R17, 2); }
   check("srli.d $r30, $r17, 2", 4, 0x00450A3E, 0x00000000, 0x00000000, 0x00000000);
   { SRLI_D(R27, R22, 29); }
   check("srli.d $r27, $r22, 29", 4, 0x004576DB, 0x00000000, 0x00000000, 0x00000000);
   { SRAI_D(R3, R1, 5); }
   check("srai.d $r3, $r1, 5", 4, 0x00491423, 0x00000000, 0x00000000, 0x00000000);
   { SRAI_D(R5, R21, 46); }
   check("srai.d $r5, $r21, 46", 4, 0x0049BAA5, 0x00000000, 0x00000000, 0x00000000);
   { EXT_W_B(R31, R4); }
   check("ext.w.b $r31, $r4", 4, 0x00005C9F, 0x00000000, 0x00000000, 0x00000000);
   { EXT_W_B(R13, R27); }
   check("ext.w.b $r13, $r27", 4, 0x00005F6D, 0x00000000, 0x00000000, 0x00000000);
   { EXT_W_H(R15, R18); }
   check("ext.w.h $r15, $r18", 4, 0x00005A4F, 0x00000000, 0x00000000, 0x00000000);
   { EXT_W_H(R2, R21); }
   check("ext.w.h $r2, $r21", 4, 0x00005AA2, 0x00000000, 0x00000000, 0x00000000);
   { CLZ_W(R1, R21); }
   check("clz.w $r1, $r21", 4, 0x000016A1, 0x00000000, 0x00000000, 0x00000000);
   { CLZ_W(R18, R22); }
   check("clz.w $r18, $r22", 4, 0x000016D2, 0x00000000, 0x00000000, 0x00000000);
   { REVB_2H(R8, R16); }
   check("revb.2h $r8, $r16", 4, 0x00003208, 0x00000000, 0x00000000, 0x00000000);
   { REVB_2H(R9, R1); }
   check("revb.2h $r9, $r1", 4, 0x00003029, 0x00000000, 0x00000000, 0x00000000);
   { REVB_2W(R15, R26); }
   check("revb.2w $r15, $r26", 4, 0x00003B4F, 0x00000000, 0x00000000, 0x00000000);
   { REVB_2W(R3, R24); }
   check("revb.2w $r3, $r24", 4, 0x00003B03, 0x00000000, 0x00000000, 0x00000000);
   { BITREV_W(R30, R17); }
   check("bitrev.w $r30, $r17", 4, 0x0000523E, 0x00000000, 0x00000000, 0x00000000);
   { BITREV_W(R29, R18); }
   check("bitrev.w $r29, $r18", 4, 0x0000525D, 0x00000000, 0x00000000, 0x00000000);
   { BSTRINS_D(R3, R22, 41, 4); }
   check("bstrins.d $r3, $r22, 41, 4", 4, 0x00A912C3, 0x00000000, 0x00000000, 0x00000000);
   { BSTRINS_D(R24, R24, 38, 16); }
   check("bstrins.d $r24, $r24, 38, 16", 4, 0x00A64318, 0x00000000, 0x00000000, 0x00000000);
   { BSTRPICK_D(R26, R3, 62, 16); }
   check("bstrpick.d $r26, $r3, 62, 16", 4, 0x00FE407A, 0x00000000, 0x00000000, 0x00000000);
   { BSTRPICK_D(R8, R24, 56, 13); }
   check("bstrpick.d $r8, $r24, 56, 13", 4, 0x00F83708, 0x00000000, 0x00000000, 0x00000000);
   { LD_B(R8, R24, 1723); }
   check("ld.b $r8, $r24, 1723", 4, 0x281AEF08, 0x00000000, 0x00000000, 0x00000000);
   { LD_B(R16, R28, 1085); }
   check("ld.b $r16, $r28, 1085", 4, 0x2810F790, 0x00000000, 0x00000000, 0x00000000);
   { LD_H(R3, R16, 305); }
   check("ld.h $r3, $r16, 305", 4, 0x2844C603, 0x00000000, 0x00000000, 0x00000000);
   { LD_H(R25, R2, -424); }
   check("ld.h $r25, $r2, -424", 4, 0x28796059, 0x00000000, 0x00000000, 0x00000000);
   { LD_W(R3, R20, -841); }
   check("ld.w $r3, $r20, -841", 4, 0x28B2DE83, 0x00000000, 0x00000000, 0x00000000);
   { LD_W(R11, R9, 445); }
   check("ld.w $r11, $r9, 445", 4, 0x2886F52B, 0x00000000, 0x00000000, 0x00000000);
   { LD_D(R20, R19, -955); }
   check("ld.d $r20, $r19, -955", 4, 0x28F11674, 0x00000000, 0x00000000, 0x00000000);
   { LD_D(R1, R16, -1552); }
   check("ld.d $r1, $r16, -1552", 4, 0x28E7C201, 0x00000000, 0x00000000, 0x00000000);
   { LD_BU(R16, R9, -1233); }
   check("ld.bu $r16, $r9, -1233", 4, 0x2A2CBD30, 0x00000000, 0x00000000, 0x00000000);
   { LD_BU(R23, R7, 1962); }
   check("ld.bu $r23, $r7, 1962", 4, 0x2A1EA8F7, 0x00000000, 0x00000000, 0x00000000);
   { LD_HU(R10, R23, 291); }
   check("ld.hu $r10, $r23, 291", 4, 0x2A448EEA, 0x00000000, 0x00000000, 0x00000000);
   { LD_HU(R15, R15, 1772); }
   check("ld.hu $r15, $r15, 1772", 4, 0x2A5BB1EF, 0x00000000, 0x00000000, 0x00000000);
   { LD_WU(R25, R4, -416); }
   check("ld.wu $r25, $r4, -416", 4, 0x2AB98099, 0x00000000, 0x00000000, 0x00000000);
   { LD_WU(R10, R3, 1826); }
   check("ld.wu $r10, $r3, 1826", 4, 0x2A9C886A, 0x00000000, 0x00000000, 0x00000000);
   { ST_B(R1, R10, 1711); }
   check("st.b $r1, $r10, 1711", 4, 0x291ABD41, 0x00000000, 0x00000000, 0x00000000);
   { ST_B(R3, R27, 1633); }
   check("st.b $r3, $r27, 1633", 4, 0x29198763, 0x00000000, 0x00000000, 0x00000000);
   { ST_H(R9, R13, -330); }
   check("st.h $r9, $r13, -330", 4, 0x297AD9A9, 0x00000000, 0x00000000, 0x00000000);
   { ST_H(R30, R31, -322); }
   check("st.h $r30, $r31, -322", 4, 0x297AFBFE, 0x00000000, 0x00000000, 0x00000000);
   { ST_W(R3, R19, -1309); }
   check("st.w $r3, $r19, -1309", 4, 0x29AB8E63, 0x00000000, 0x00000000, 0x00000000);
   { ST_W(R5, R24, 96); }
   check("st.w $r5, $r24, 96", 4, 0x29818305, 0x00000000, 0x00000000, 0x00000000);
   { ST_D(R31, R12, -962); }
   check("st.d $r31, $r12, -962", 4, 0x29F0F99F, 0x00000000, 0x00000000, 0x00000000);
   { ST_D(R20, R27, 242); }
   check("st.d $r20, $r27, 242", 4, 0x29C3CB74, 0x00000000, 0x00000000, 0x00000000);
   { FADD_S(F29, F4, F23); }
   check("fadd.s $f29, $f4, $f23", 4, 0x0100DC9D, 0x00000000, 0x00000000, 0x00000000);
   { FADD_S(F12, F8, F16); }
   check("fadd.s $f12, $f8, $f16", 4, 0x0100C10C, 0x00000000, 0x00000000, 0x00000000);
   { FSUB_S(F29, F29, F16); }
   check("fsub.s $f29, $f29, $f16", 4, 0x0102C3BD, 0x00000000, 0x00000000, 0x00000000);
   { FSUB_S(F13, F1, F6); }
   check("fsub.s $f13, $f1, $f6", 4, 0x0102982D, 0x00000000, 0x00000000, 0x00000000);
   { FMUL_S(F1, F31, F16); }
   check("fmul.s $f1, $f31, $f16", 4, 0x0104C3E1, 0x00000000, 0x00000000, 0x00000000);
   { FMUL_S(F22, F15, F13); }
   check("fmul.s $f22, $f15, $f13", 4, 0x0104B5F6, 0x00000000, 0x00000000, 0x00000000);
   { FDIV_S(F10, F24, F5); }
   check("fdiv.s $f10, $f24, $f5", 4, 0x0106970A, 0x00000000, 0x00000000, 0x00000000);
   { FDIV_S(F14, F12, F13); }
   check("fdiv.s $f14, $f12, $f13", 4, 0x0106B58E, 0x00000000, 0x00000000, 0x00000000);
   { FMADD_S(F11, F4, F27, F11); }
   check("fmadd.s $f11, $f4, $f27, $f11", 4, 0x0815EC8B, 0x00000000, 0x00000000, 0x00000000);
   { FMADD_S(F1, F11, F25, F11); }
   check("fmadd.s $f1, $f11, $f25, $f11", 4, 0x0815E561, 0x00000000, 0x00000000, 0x00000000);
   { FMAX_S(F27, F13, F4); }
   check("fmax.s $f27, $f13, $f4", 4, 0x010891BB, 0x00000000, 0x00000000, 0x00000000);
   { FMAX_S(F31, F30, F7); }
   check("fmax.s $f31, $f30, $f7", 4, 0x01089FDF, 0x00000000, 0x00000000, 0x00000000);
   { FMIN_S(F23, F1, F29); }
   check("fmin.s $f23, $f1, $f29", 4, 0x010AF437, 0x00000000, 0x00000000, 0x00000000);
   { FMIN_S(F24, F10, F9); }
   check("fmin.s $f24, $f10, $f9", 4, 0x010AA558, 0x00000000, 0x00000000, 0x00000000);
   { FABS_S(F12, F3); }
   check("fabs.s $f12, $f3", 4, 0x0114046C, 0x00000000, 0x00000000, 0x00000000);
   { FABS_S(F13, F13); }
   check("fabs.s $f13, $f13", 4, 0x011405AD, 0x00000000, 0x00000000, 0x00000000);
   { FNEG_S(F28, F19); }
   check("fneg.s $f28, $f19", 4, 0x0114167C, 0x00000000, 0x00000000, 0x00000000);
   { FNEG_S(F3, F12); }
   check("fneg.s $f3, $f12", 4, 0x01141583, 0x00000000, 0x00000000, 0x00000000);
   { FSQRT_S(F30, F14); }
   check("fsqrt.s $f30, $f14", 4, 0x011445DE, 0x00000000, 0x00000000, 0x00000000);
   { FSQRT_S(F25, F9); }
   check("fsqrt.s $f25, $f9", 4, 0x01144539, 0x00000000, 0x00000000, 0x00000000);
   { FCLASS_S(F28, F2); }
   check("fclass.s $f28, $f2", 4, 0x0114345C, 0x00000000, 0x00000000, 0x00000000);
   { FCLASS_S(F9, F4); }
   check("fclass.s $f9, $f4", 4, 0x01143489, 0x00000000, 0x00000000, 0x00000000);
   { FCMP_COND_S(FCC0, F27, F22, FCOND_CLT); }
   check("fcmp.clt.s $fcc0, $f27, $f22", 4, 0x0C115B60, 0x00000000, 0x00000000, 0x00000000);
   { FCMP_COND_S(FCC2, F8, F9, FCOND_CLE); }
   check("fcmp.cle.s $fcc2, $f8, $f9", 4, 0x0C132502, 0x00000000, 0x00000000, 0x00000000);
   { FFINT_S_W(F17, F11); }
   check("ffint.s.w $f17, $f11", 4, 0x011D1171, 0x00000000, 0x00000000, 0x00000000);
   { FFINT_S_W(F7, F25); }
   check("ffint.s.w $f7, $f25", 4, 0x011D1327, 0x00000000, 0x00000000, 0x00000000);
   { FTINT_W_S(F12, F26); }
   check("ftint.w.s $f12, $f26", 4, 0x011B074C, 0x00000000, 0x00000000, 0x00000000);
   { FTINT_W_S(F31, F14); }
   check("ftint.w.s $f31, $f14", 4, 0x011B05DF, 0x00000000, 0x00000000, 0x00000000);
   { FTINTRM_W_S(F29, F1); }
   check("ftintrm.w.s $f29, $f1", 4, 0x011A043D, 0x00000000, 0x00000000, 0x00000000);
   { FTINTRM_W_S(F26, F25); }
   check("ftintrm.w.s $f26, $f25", 4, 0x011A073A, 0x00000000, 0x00000000, 0x00000000);
   { FTINTRP_W_S(F21, F13); }
   check("ftintrp.w.s $f21, $f13", 4, 0x011A45B5, 0x00000000, 0x00000000, 0x00000000);
   { FTINTRP_W_S(F30, F29); }
   check("ftintrp.w.s $f30, $f29", 4, 0x011A47BE, 0x00000000, 0x00000000, 0x00000000);
   { FTINTRZ_W_S(F31, F18); }
   check("ftintrz.w.s $f31, $f18", 4, 0x011A865F, 0x00000000, 0x00000000, 0x00000000);
   { FTINTRZ_W_S(F18, F7); }
   check("ftintrz.w.s $f18, $f7", 4, 0x011A84F2, 0x00000000, 0x00000000, 0x00000000);
   { FTINTRNE_W_S(F24, F3); }
   check("ftintrne.w.s $f24, $f3", 4, 0x011AC478, 0x00000000, 0x00000000, 0x00000000);
   { FTINTRNE_W_S(F2, F30); }
   check("ftintrne.w.s $f2, $f30", 4, 0x011AC7C2, 0x00000000, 0x00000000, 0x00000000);
   { FMOV_S(F24, F14); }
   check("fmov.s $f24, $f14", 4, 0x011495D8, 0x00000000, 0x00000000, 0x00000000);
   { FMOV_S(F15, F20); }
   check("fmov.s $f15, $f20", 4, 0x0114968F, 0x00000000, 0x00000000, 0x00000000);
   { FSEL(F25, F5, F21, FCC4); }
   check("fsel $f25, $f5, $f21, $fcc4", 4, 0x0D0254B9, 0x00000000, 0x00000000, 0x00000000);
   { FSEL(F16, F2, F30, FCC2); }
   check("fsel $f16, $f2, $f30, $fcc2", 4, 0x0D017850, 0x00000000, 0x00000000, 0x00000000);
   { MOVGR2FR_W(F6, R16); }
   check("movgr2fr.w $f6, $r16", 4, 0x0114A606, 0x00000000, 0x00000000, 0x00000000);
   { MOVGR2FR_W(F14, R11); }
   check("movgr2fr.w $f14, $r11", 4, 0x0114A56E, 0x00000000, 0x00000000, 0x00000000);
   { MOVFR2GR_S(R10, F10); }
   check("movfr2gr.s $r10, $f10", 4, 0x0114B54A, 0x00000000, 0x00000000, 0x00000000);
   { MOVFR2GR_S(R9, F24); }
   check("movfr2gr.s $r9, $f24", 4, 0x0114B709, 0x00000000, 0x00000000, 0x00000000);
   { MOVFR2GR_D(R24, F21); }
   check("movfr2gr.d $r24, $f21", 4, 0x0114BAB8, 0x00000000, 0x00000000, 0x00000000);
   { MOVFR2GR_D(R9, F13); }
   check("movfr2gr.d $r9, $f13", 4, 0x0114B9A9, 0x00000000, 0x00000000, 0x00000000);
   { MOVGR2FCSR(FCSR1, R10); }
   check("movgr2fcsr $r1, $r10", 4, 0x0114C141, 0x00000000, 0x00000000, 0x00000000);
   { MOVGR2FCSR(FCSR3, R18); }
   check("movgr2fcsr $r3, $r18", 4, 0x0114C243, 0x00000000, 0x00000000, 0x00000000);
   { MOVCF2GR(R22, FCC6); }
   check("movcf2gr $r22, $fcc6", 4, 0x0114DCD6, 0x00000000, 0x00000000, 0x00000000);
   { MOVCF2GR(R4, FCC2); }
   check("movcf2gr $r4, $fcc2", 4, 0x0114DC44, 0x00000000, 0x00000000, 0x00000000);
   { FLD_S(F21, R6, -1433); }
   check("fld.s $f21, $r6, -1433", 4, 0x2B299CD5, 0x00000000, 0x00000000, 0x00000000);
   { FLD_S(F7, R17, 2024); }
   check("fld.s $f7, $r17, 2024", 4, 0x2B1FA227, 0x00000000, 0x00000000, 0x00000000);
   { FLD_D(F18, R8, 1662); }
   check("fld.d $f18, $r8, 1662", 4, 0x2B99F912, 0x00000000, 0x00000000, 0x00000000);
   { FLD_D(F30, R11, 1638); }
   check("fld.d $f30, $r11, 1638", 4, 0x2B99997E, 0x00000000, 0x00000000, 0x00000000);
   { FST_S(F14, R5, -472); }
   check("fst.s $f14, $r5, -472", 4, 0x2B78A0AE, 0x00000000, 0x00000000, 0x00000000);
   { FST_S(F8, R3, -617); }
   check("fst.s $f8, $r3, -617", 4, 0x2B765C68, 0x00000000, 0x00000000, 0x00000000);
   { FST_D(F11, R18, -1302); }
   check("fst.d $f11, $r18, -1302", 4, 0x2BEBAA4B, 0x00000000, 0x00000000, 0x00000000);
   { FST_D(F11, R8, 969); }
   check("fst.d $f11, $r8, 969", 4, 0x2BCF250B, 0x00000000, 0x00000000, 0x00000000);
   { VFMADD_S(V9, V26, V19, V7); }
   check("vfmadd.s $vr9, $vr26, $vr19, $vr7", 4, 0x0913CF49, 0x00000000, 0x00000000, 0x00000000);
   { VFMADD_S(V29, V1, V24, V28); }
   check("vfmadd.s $vr29, $vr1, $vr24, $vr28", 4, 0x091E603D, 0x00000000, 0x00000000, 0x00000000);
   { VLD(V14, R13, 1342); }
   check("vld $vr14, $r13, 1342", 4, 0x2C14F9AE, 0x00000000, 0x00000000, 0x00000000);
   { VLD(V24, R17, -328); }
   check("vld $vr24, $r17, -328", 4, 0x2C3AE238, 0x00000000, 0x00000000, 0x00000000);
   { VST(V13, R9, 722); }
   check("vst $vr13, $r9, 722", 4, 0x2C4B492D, 0x00000000, 0x00000000, 0x00000000);
   { VST(V25, R2, 2032); }
   check("vst $vr25, $r2, 2032", 4, 0x2C5FC059, 0x00000000, 0x00000000, 0x00000000);
   { VLDREPL_W(V9, R19, -1020); }
   check("vldrepl.w $vr9, $r19, -1020", 4, 0x302C0669, 0x00000000, 0x00000000, 0x00000000);
   { VLDREPL_W(V22, R17, -1292); }
   check("vldrepl.w $vr22, $r17, -1292", 4, 0x302AF636, 0x00000000, 0x00000000, 0x00000000);
   { VMAX_W(V9, V29, V8); }
   check("vmax.w $vr9, $vr29, $vr8", 4, 0x707123A9, 0x00000000, 0x00000000, 0x00000000);
   { VMAX_W(V13, V13, V21); }
   check("vmax.w $vr13, $vr13, $vr21", 4, 0x707155AD, 0x00000000, 0x00000000, 0x00000000);
   { VILVL_W(V15, V14, V31); }
   check("vilvl.w $vr15, $vr14, $vr31", 4, 0x711B7DCF, 0x00000000, 0x00000000, 0x00000000);
   { VILVL_W(V10, V28, V27); }
   check("vilvl.w $vr10, $vr28, $vr27", 4, 0x711B6F8A, 0x00000000, 0x00000000, 0x00000000);
   { VILVL_D(V28, V31, V1); }
   check("vilvl.d $vr28, $vr31, $vr1", 4, 0x711B87FC, 0x00000000, 0x00000000, 0x00000000);
   { VILVL_D(V5, V2, V14); }
   check("vilvl.d $vr5, $vr2, $vr14", 4, 0x711BB845, 0x00000000, 0x00000000, 0x00000000);
   { VPICKEV_B(V23, V25, V29); }
   check("vpickev.b $vr23, $vr25, $vr29", 4, 0x711E7737, 0x00000000, 0x00000000, 0x00000000);
   { VPICKEV_B(V26, V16, V31); }
   check("vpickev.b $vr26, $vr16, $vr31", 4, 0x711E7E1A, 0x00000000, 0x00000000, 0x00000000);
   { VPICKEV_W(V19, V16, V1); }
   check("vpickev.w $vr19, $vr16, $vr1", 4, 0x711F0613, 0x00000000, 0x00000000, 0x00000000);
   { VPICKEV_W(V3, V13, V30); }
   check("vpickev.w $vr3, $vr13, $vr30", 4, 0x711F79A3, 0x00000000, 0x00000000, 0x00000000);
   { VPICKOD_W(V30, V30, V27); }
   check("vpickod.w $vr30, $vr30, $vr27", 4, 0x71216FDE, 0x00000000, 0x00000000, 0x00000000);
   { VPICKOD_W(V17, V28, V15); }
   check("vpickod.w $vr17, $vr28, $vr15", 4, 0x71213F91, 0x00000000, 0x00000000, 0x00000000);
   { VAND_V(V15, V8, V26); }
   check("vand.v $vr15, $vr8, $vr26", 4, 0x7126690F, 0x00000000, 0x00000000, 0x00000000);
   { VAND_V(V4, V8, V5); }
   check("vand.v $vr4, $vr8, $vr5", 4, 0x71261504, 0x00000000, 0x00000000, 0x00000000);
   { VOR_V(V5, V17, V22); }
   check("vor.v $vr5, $vr17, $vr22", 4, 0x7126DA25, 0x00000000, 0x00000000, 0x00000000);
   { VOR_V(V4, V31, V27); }
   check("vor.v $vr4, $vr31, $vr27", 4, 0x7126EFE4, 0x00000000, 0x00000000, 0x00000000);
   { VXOR_V(V24, V23, V21); }
   check("vxor.v $vr24, $vr23, $vr21", 4, 0x712756F8, 0x00000000, 0x00000000, 0x00000000);
   { VXOR_V(V28, V25, V29); }
   check("vxor.v $vr28, $vr25, $vr29", 4, 0x7127773C, 0x00000000, 0x00000000, 0x00000000);
   { VORN_V(V15, V3, V18); }
   check("vorn.v $vr15, $vr3, $vr18", 4, 0x7128C86F, 0x00000000, 0x00000000, 0x00000000);
   { VORN_V(V25, V2, V1); }
   check("vorn.v $vr25, $vr2, $vr1", 4, 0x71288459, 0x00000000, 0x00000000, 0x00000000);
   { VFADD_S(V26, V5, V8); }
   check("vfadd.s $vr26, $vr5, $vr8", 4, 0x7130A0BA, 0x00000000, 0x00000000, 0x00000000);
   { VFADD_S(V19, V30, V2); }
   check("vfadd.s $vr19, $vr30, $vr2", 4, 0x71308BD3, 0x00000000, 0x00000000, 0x00000000);
   { VFSUB_S(V21, V23, V10); }
   check("vfsub.s $vr21, $vr23, $vr10", 4, 0x7132AAF5, 0x00000000, 0x00000000, 0x00000000);
   { VFSUB_S(V31, V5, V21); }
   check("vfsub.s $vr31, $vr5, $vr21", 4, 0x7132D4BF, 0x00000000, 0x00000000, 0x00000000);
   { VFMUL_S(V9, V17, V21); }
   check("vfmul.s $vr9, $vr17, $vr21", 4, 0x7138D629, 0x00000000, 0x00000000, 0x00000000);
   { VFMUL_S(V14, V23, V25); }
   check("vfmul.s $vr14, $vr23, $vr25", 4, 0x7138E6EE, 0x00000000, 0x00000000, 0x00000000);
   { VFDIV_S(V4, V4, V3); }
   check("vfdiv.s $vr4, $vr4, $vr3", 4, 0x713A8C84, 0x00000000, 0x00000000, 0x00000000);
   { VFDIV_S(V10, V17, V31); }
   check("vfdiv.s $vr10, $vr17, $vr31", 4, 0x713AFE2A, 0x00000000, 0x00000000, 0x00000000);
   { VFFINT_S_W(V19, V7); }
   check("vffint.s.w $vr19, $vr7", 4, 0x729E00F3, 0x00000000, 0x00000000, 0x00000000);
   { VFFINT_S_W(V13, V9); }
   check("vffint.s.w $vr13, $vr9", 4, 0x729E012D, 0x00000000, 0x00000000, 0x00000000);
   { VFTINTRZ_W_S(V8, V26); }
   check("vftintrz.w.s $vr8, $vr26", 4, 0x729E4B48, 0x00000000, 0x00000000, 0x00000000);
   { VFTINTRZ_W_S(V20, V1); }
   check("vftintrz.w.s $vr20, $vr1", 4, 0x729E4834, 0x00000000, 0x00000000, 0x00000000);
   { VREPLGR2VR_W(V1, R18); }
   check("vreplgr2vr.w $vr1, $r18", 4, 0x729F0A41, 0x00000000, 0x00000000, 0x00000000);
   { VREPLGR2VR_W(V10, R15); }
   check("vreplgr2vr.w $vr10, $r15", 4, 0x729F09EA, 0x00000000, 0x00000000, 0x00000000);
   { VREPLGR2VR_D(V9, R31); }
   check("vreplgr2vr.d $vr9, $r31", 4, 0x729F0FE9, 0x00000000, 0x00000000, 0x00000000);
   { VREPLGR2VR_D(V11, R21); }
   check("vreplgr2vr.d $vr11, $r21", 4, 0x729F0EAB, 0x00000000, 0x00000000, 0x00000000);
   { VINSGR2VR_W(V27, R29, 1); }
   check("vinsgr2vr.w $vr27, $r29, 1", 4, 0x72EBE7BB, 0x00000000, 0x00000000, 0x00000000);
   { VINSGR2VR_W(V16, R17, 1); }
   check("vinsgr2vr.w $vr16, $r17, 1", 4, 0x72EBE630, 0x00000000, 0x00000000, 0x00000000);
   { VINSGR2VR_D(V18, R8, 0); }
   check("vinsgr2vr.d $vr18, $r8, 0", 4, 0x72EBF112, 0x00000000, 0x00000000, 0x00000000);
   { VINSGR2VR_D(V31, R14, 1); }
   check("vinsgr2vr.d $vr31, $r14, 1", 4, 0x72EBF5DF, 0x00000000, 0x00000000, 0x00000000);
   { VPICKVE2GR_WU(R2, V1, 1); }
   check("vpickve2gr.wu $r2, $vr1, 1", 4, 0x72F3E422, 0x00000000, 0x00000000, 0x00000000);
   { VPICKVE2GR_WU(R16, V29, 3); }
   check("vpickve2gr.wu $r16, $vr29, 3", 4, 0x72F3EFB0, 0x00000000, 0x00000000, 0x00000000);
   { VREPLVEI_W(V3, V9, 1); }
   check("vreplvei.w $vr3, $vr9, 1", 4, 0x72F7E523, 0x00000000, 0x00000000, 0x00000000);
   { VREPLVEI_W(V22, V14, 2); }
   check("vreplvei.w $vr22, $vr14, 2", 4, 0x72F7E9D6, 0x00000000, 0x00000000, 0x00000000);
   { VSLLWIL_H_B(V8, V16, 0); }
   check("vsllwil.h.b $vr8, $vr16, 0", 4, 0x73082208, 0x00000000, 0x00000000, 0x00000000);
   { VSLLWIL_H_B(V23, V11, 6); }
   check("vsllwil.h.b $vr23, $vr11, 6", 4, 0x73083977, 0x00000000, 0x00000000, 0x00000000);
   { VSLLWIL_W_H(V12, V22, 12); }
   check("vsllwil.w.h $vr12, $vr22, 12", 4, 0x730872CC, 0x00000000, 0x00000000, 0x00000000);
   { VSLLWIL_W_H(V7, V1, 9); }
   check("vsllwil.w.h $vr7, $vr1, 9", 4, 0x73086427, 0x00000000, 0x00000000, 0x00000000);
   { VSLLWIL_HU_BU(V24, V28, 1); }
   check("vsllwil.hu.bu $vr24, $vr28, 1", 4, 0x730C2798, 0x00000000, 0x00000000, 0x00000000);
   { VSLLWIL_HU_BU(V7, V16, 3); }
   check("vsllwil.hu.bu $vr7, $vr16, 3", 4, 0x730C2E07, 0x00000000, 0x00000000, 0x00000000);
   { VSLLWIL_WU_HU(V10, V25, 6); }
   check("vsllwil.wu.hu $vr10, $vr25, 6", 4, 0x730C5B2A, 0x00000000, 0x00000000, 0x00000000);
   { VSLLWIL_WU_HU(V8, V15, 7); }
   check("vsllwil.wu.hu $vr8, $vr15, 7", 4, 0x730C5DE8, 0x00000000, 0x00000000, 0x00000000);
   { VBITCLRI_W(V9, V25, 18); }
   check("vbitclri.w $vr9, $vr25, 18", 4, 0x7310CB29, 0x00000000, 0x00000000, 0x00000000);
   { VBITCLRI_W(V4, V31, 31); }
   check("vbitclri.w $vr4, $vr31, 31", 4, 0x7310FFE4, 0x00000000, 0x00000000, 0x00000000);
   { VBITREVI_W(V20, V6, 14); }
   check("vbitrevi.w $vr20, $vr6, 14", 4, 0x7318B8D4, 0x00000000, 0x00000000, 0x00000000);
   { VBITREVI_W(V16, V14, 3); }
   check("vbitrevi.w $vr16, $vr14, 3", 4, 0x73188DD0, 0x00000000, 0x00000000, 0x00000000);
   { VSLLI_W(V31, V20, 9); }
   check("vslli.w $vr31, $vr20, 9", 4, 0x732CA69F, 0x00000000, 0x00000000, 0x00000000);
   { VSLLI_W(V30, V13, 3); }
   check("vslli.w $vr30, $vr13, 3", 4, 0x732C8DBE, 0x00000000, 0x00000000, 0x00000000);
   { VSRLI_W(V7, V1, 9); }
   check("vsrli.w $vr7, $vr1, 9", 4, 0x7330A427, 0x00000000, 0x00000000, 0x00000000);
   { VSRLI_W(V14, V2, 3); }
   check("vsrli.w $vr14, $vr2, 3", 4, 0x73308C4E, 0x00000000, 0x00000000, 0x00000000);
   { VSSRANI_H_W(V6, V13, 28); }
   check("vssrani.h.w $vr6, $vr13, 28", 4, 0x7360F1A6, 0x00000000, 0x00000000, 0x00000000);
   { VSSRANI_H_W(V29, V23, 20); }
   check("vssrani.h.w $vr29, $vr23, 20", 4, 0x7360D2FD, 0x00000000, 0x00000000, 0x00000000);
   { VSSRANI_BU_H(V24, V4, 2); }
   check("vssrani.bu.h $vr24, $vr4, 2", 4, 0x73644898, 0x00000000, 0x00000000, 0x00000000);
   { VSSRANI_BU_H(V30, V6, 10); }
   check("vssrani.bu.h $vr30, $vr6, 10", 4, 0x736468DE, 0x00000000, 0x00000000, 0x00000000);
   { VEXTRINS_D(V7, V6, 239); }
   check("vextrins.d $vr7, $vr6, 239", 4, 0x7383BCC7, 0x00000000, 0x00000000, 0x00000000);
   { VEXTRINS_D(V2, V10, 193); }
   check("vextrins.d $vr2, $vr10, 193", 4, 0x73830542, 0x00000000, 0x00000000, 0x00000000);
   { VEXTRINS_W(V27, V12, 169); }
   check("vextrins.w $vr27, $vr12, 169", 4, 0x7386A59B, 0x00000000, 0x00000000, 0x00000000);
   { VEXTRINS_W(V15, V6, 55); }
   check("vextrins.w $vr15, $vr6, 55", 4, 0x7384DCCF, 0x00000000, 0x00000000, 0x00000000);
   { VSHUF4I_W(V1, V3, 143); }
   check("vshuf4i.w $vr1, $vr3, 143", 4, 0x739A3C61, 0x00000000, 0x00000000, 0x00000000);
   { VSHUF4I_W(V3, V12, 215); }
   check("vshuf4i.w $vr3, $vr12, 215", 4, 0x739B5D83, 0x00000000, 0x00000000, 0x00000000);
   { JR(R10); }
   check("jirl $r0, $r10, 0", 4, 0x4C000140, 0x00000000, 0x00000000, 0x00000000);
   { RET(); }
   check("jirl $r0, $r1, 0", 4, 0x4C000020, 0x00000000, 0x00000000, 0x00000000);
   { MOVE(R4, R5); }
   check("or $r4, $r5, $r0", 4, 0x001500A4, 0x00000000, 0x00000000, 0x00000000);
   { LI(R4, (u64)(s64)-2000); }
   check("addi.d $r4, $r0, -2000", 4, 0x02E0C004, 0x00000000, 0x00000000, 0x00000000);
   { LI(R4, 0x12345678); }
   check("lu12i.w $r4, 0x12345; ori $r4, $r4, 0x678", 8, 0x142468A4, 0x0399E084, 0x00000000, 0x00000000);
   { LI(R4, 0xFEDCBA98); }
   check("lu12i.w $r4, -0x1235; ori $r4, $r4, 0xa98; lu32i.d $r4, 0", 12, 0x15FDB964, 0x03AA6084, 0x16000004, 0x00000000);
   { LI(R4, ((u64)0xFEDCBA98 << 32) | 0x76543210); }
   check("lu12i.w $r4, 0x76543; ori $r4, $r4, 0x210; lu32i.d $r4, -0x34568; lu52i.d $r4, $r4, -19", 16, 0x14ECA864, 0x03884084, 0x17975304, 0x033FB484);
   { LI_FLOAT(R4, 1.0f); }
   check("lu12i.w $r4, 0x3f800; ori $r4, $r4, 0", 8, 0x147F0004, 0x03800084, 0x00000000, 0x00000000);
   { QuickFLI(F8, 3.5f, R10); }
   check("lu12i.w $r10, 0x40600; ori $r10, $r10, 0; movgr2fr.w $f8, $r10", 12, 0x1480C00A, 0x0380014A, 0x0114A548, 0x00000000);
   { const FixupBranch f = BLT(R3, R4); const u8 *start = code_ptr - 4; BGE_TO(R5, R6, start); B_TO(start); SetJumpTarget(f); }
   check("blt $r3, $r4, 1f; bge $r5, $r6, 2b; b 2b", 12, 0x60000C64, 0x67FFFCA6, 0x53FFFBFF, 0x00000000);
   { const FixupBranch f = B(); const u8 *start = code_ptr - 4; BEQZ_TO(R8, start); BNEZ_TO(R20, start); SetJumpTarget(f); }
   check("b 1f; beqz $r8, 2b; bnez $r20, 2b", 12, 0x50000C00, 0x43FFFD1F, 0x47FFFA9F, 0x00000000);
   { const FixupBranch f = BEQ(R3, R4); const FixupBranch g = BNE(R5, R6); const FixupBranch h = BLTU(R7, R8); const FixupBranch i = BEQZ(R9); SetJumpTarget(f); SetJumpTarget(g); SetJumpTarget(h); SetJumpTarget(i); }
   check("beq $r3, $r4, 1f; bne $r5, $r6, 1f; bltu $r7, $r8, 1f; beqz $r9, 1f", 16, 0x58001064, 0x5C000CA6, 0x680008E8, 0x40000520);
   { QuickCallFunction(code_ptr + 8, R1); }
   check("bl .+8", 4, 0x54000800, 0x00000000, 0x00000000, 0x00000000);
}
#else
static void test_instructions(void)
{
   { ADD(X11, X31, X5); }
   check("add x11, x31, x5", 4, 0x005F85B3, 0x00000000, 0x00000000, 0x00000000);
   { ADD(X14, X14, X9); }
   check("add x14, x14, x9", 4, 0x00970733, 0x00000000, 0x00000000, 0x00000000);
   { SUB(X27, X18, X4); }
   check("sub x27, x18, x4", 4, 0x40490DB3, 0x00000000, 0x00000000, 0x00000000);
   { SUB(X13, X13, X11); }
   check("sub x13, x13, x11", 4, 0x40B686B3, 0x00000000, 0x00000000, 0x00000000);
   { AND(X2, X3, X14); }
   check("and x2, x3, x14", 4, 0x00E1F133, 0x00000000, 0x00000000, 0x00000000);
   { AND(X14, X14, X11); }
   check("and x14, x14, x11", 4, 0x00B77733, 0x00000000, 0x00000000, 0x00000000);
   { OR(X3, X18, X14); }
   check("or x3, x18, x14", 4, 0x00E961B3, 0x00000000, 0x00000000, 0x00000000);
   { OR(X8, X8, X11); }
   check("or x8, x8, x11", 4, 0x00B46433, 0x00000000, 0x00000000, 0x00000000);
   { XOR(X21, X21, X19); }
   check("xor x21, x21, x19", 4, 0x013ACAB3, 0x00000000, 0x00000000, 0x00000000);
   { XOR(X8, X8, X8); }
   check("xor x8, x8, x8", 4, 0x00844433, 0x00000000, 0x00000000, 0x00000000);
   { ADDW(X8, X2, X18); }
   check("addw x8, x2, x18", 4, 0x0121043B, 0x00000000, 0x00000000, 0x00000000);
   { ADDW(X10, X10, X14); }
   check("addw x10, x10, x14", 4, 0x00E5053B, 0x00000000, 0x00000000, 0x00000000);
   { SUBW(X5, X18, X4); }
   check("subw x5, x18, x4", 4, 0x404902BB, 0x00000000, 0x00000000, 0x00000000);
   { SUBW(X12, X12, X9); }
   check("subw x12, x12, x9", 4, 0x4096063B, 0x00000000, 0x00000000, 0x00000000);
   { ADDI(X19, X19, -509); }
   check("addi x19, x19, -509", 4, 0xE0398993, 0x00000000, 0x00000000, 0x00000000);
   { ADDI(X13, X13, 72); }
   check("addi x13, x13, 72", 4, 0x04868693, 0x00000000, 0x00000000, 0x00000000);
   { ADDIW(X23, X3, -1560); }
   check("addiw x23, x3, -1560", 4, 0x9E818B9B, 0x00000000, 0x00000000, 0x00000000);
   { ADDIW(X11, X11, 88); }
   check("addiw x11, x11, 88", 4, 0x0585859B, 0x00000000, 0x00000000, 0x00000000);
   { ANDI(X18, X14, 525); }
   check("andi x18, x14, 525", 4, 0x20D77913, 0x00000000, 0x00000000, 0x00000000);
   { ANDI(X15, X15, 48); }
   check("andi x15, x15, 48", 4, 0x0307F793, 0x00000000, 0x00000000, 0x00000000);
   { ORI(X10, X8, -576); }
   check("ori x10, x8, -576", 4, 0xDC046513, 0x00000000, 0x00000000, 0x00000000);
   { ORI(X11, X11, 80); }
   check("ori x11, x11, 80", 4, 0x0505E593, 0x00000000, 0x00000000, 0x00000000);
   { SLLI(X10, X17, 32); }
   check("slli x10, x17, 32", 4, 0x02089513, 0x00000000, 0x00000000, 0x00000000);
   { SLLI(X13, X13, 19); }
   check("slli x13, x13, 19", 4, 0x01369693, 0x00000000, 0x00000000, 0x00000000);
   { SRLI(X20, X3, 8); }
   check("srli x20, x3, 8", 4, 0x0081DA13, 0x00000000, 0x00000000, 0x00000000);
   { SRLI(X14, X14, 49); }
   check("srli x14, x14, 49", 4, 0x03175713, 0x00000000, 0x00000000, 0x00000000);
   { SRAI(X11, X5, 60); }
   check("srai x11, x5, 60", 4, 0x43C2D593, 0x00000000, 0x00000000, 0x00000000);
   { SRAI(X15, X15, 3); }
   check("srai x15, x15, 3", 4, 0x4037D793, 0x00000000, 0x00000000, 0x00000000);
   { LW(X31, X22, -1413); }
   check("lw x31, -1413(x22)", 4, 0xA7BB2F83, 0x00000000, 0x00000000, 0x00000000);
   { LW(X13, X13, 96); }
   check("lw x13, 96(x13)", 4, 0x0606A683, 0x00000000, 0x00000000, 0x00000000);
   { LD(X12, X20, 2020); }
   check("ld x12, 2020(x20)", 4, 0x7E4A3603, 0x00000000, 0x00000000, 0x00000000);
   { LD(X15, X9, 112); }
   check("ld x15, 112(x9)", 4, 0x0704B783, 0x00000000, 0x00000000, 0x00000000);
   { FLD(F3, X31, 163); }
   check("fld f3, 163(x31)", 4, 0x0A3FB187, 0x00000000, 0x00000000, 0x00000000);
   { FLD(F15, X15, 8); }
   check("fld f15, 8(x15)", 4, 0x0087B787, 0x00000000, 0x00000000, 0x00000000);
   { SW(X24, X23, 488); }
   check("sw x24, 488(x23)", 4, 0x1F8BA423, 0x00000000, 0x00000000, 0x00000000);
   { SW(X15, X15, 96); }
   check("sw x15, 96(x15)", 4, 0x06F7A023, 0x00000000, 0x00000000, 0x00000000);
   { SD(X13, X29, 794); }
   check("sd x13, 794(x29)", 4, 0x30DEBD23, 0x00000000, 0x00000000, 0x00000000);
   { SD(X8, X8, 48); }
   check("sd x8, 48(x8)", 4, 0x02843823, 0x00000000, 0x00000000, 0x00000000);
   { FSD(F6, X20, -1089); }
   check("fsd f6, -1089(x20)", 4, 0xBA6A3FA7, 0x00000000, 0x00000000, 0x00000000);
   { FSD(F15, X15, 32); }
   check("fsd f15, 32(x15)", 4, 0x02F7B027, 0x00000000, 0x00000000, 0x00000000);
   { SLT(X25, X10, X5); }
   check("slt x25, x10, x5", 4, 0x00552CB3, 0x00000000, 0x00000000, 0x00000000);
   { SLT(X11, X11, X14); }
   check("slt x11, x11, x14", 4, 0x00E5A5B3, 0x00000000, 0x00000000, 0x00000000);
   { SLTU(X30, X28, X16); }
   check("sltu x30, x28, x16", 4, 0x010E3F33, 0x00000000, 0x00000000, 0x00000000);
   { SLTU(X9, X9, X15); }
   check("sltu x9, x9, x15", 4, 0x00F4B4B3, 0x00000000, 0x00000000, 0x00000000);
   { ADD_UW(X13, X18, X9); }
   check("add.uw x13, x18, x9", 4, 0x089906BB, 0x00000000, 0x00000000, 0x00000000);
   { ADD_UW(X10, X10, X12); }
   check("add.uw x10, x10, x12", 4, 0x08C5053B, 0x00000000, 0x00000000, 0x00000000);
   { SLLW(X23, X14, X12); }
   check("sllw x23, x14, x12", 4, 0x00C71BBB, 0x00000000, 0x00000000, 0x00000000);
   { SLLW(X14, X14, X10); }
   check("sllw x14, x14, x10", 4, 0x00A7173B, 0x00000000, 0x00000000, 0x00000000);
   { SRLW(X3, X6, X5); }
   check("srlw x3, x6, x5", 4, 0x005351BB, 0x00000000, 0x00000000, 0x00000000);
   { SRLW(X11, X11, X8); }
   check("srlw x11, x11, x8", 4, 0x0085D5BB, 0x00000000, 0x00000000, 0x00000000);
   { SRAW(X16, X27, X19); }
   check("sraw x16, x27, x19", 4, 0x413DD83B, 0x00000000, 0x00000000, 0x00000000);
   { SRAW(X10, X10, X12); }
   check("sraw x10, x10, x12", 4, 0x40C5553B, 0x00000000, 0x00000000, 0x00000000);
   { RORW(X1, X5, X14); }
   check("rorw x1, x5, x14", 4, 0x60E2D0BB, 0x00000000, 0x00000000, 0x00000000);
   { RORW(X13, X13, X10); }
   check("rorw x13, x13, x10", 4, 0x60A6D6BB, 0x00000000, 0x00000000, 0x00000000);
   { MUL(X23, X28, X17); }
   check("mul x23, x28, x17", 4, 0x031E0BB3, 0x00000000, 0x00000000, 0x00000000);
   { MUL(X8, X8, X14); }
   check("mul x8, x8, x14", 4, 0x02E40433, 0x00000000, 0x00000000, 0x00000000);
   { DIVW(X13, X13, X13); }
   check("divw x13, x13, x13", 4, 0x02D6C6BB, 0x00000000, 0x00000000, 0x00000000);
   { DIVW(X9, X9, X14); }
   check("divw x9, x9, x14", 4, 0x02E4C4BB, 0x00000000, 0x00000000, 0x00000000);
   { DIVUW(X2, X7, X3); }
   check("divuw x2, x7, x3", 4, 0x0233D13B, 0x00000000, 0x00000000, 0x00000000);
   { DIVUW(X11, X11, X10); }
   check("divuw x11, x11, x10", 4, 0x02A5D5BB, 0x00000000, 0x00000000, 0x00000000);
   { REMW(X4, X11, X20); }
   check("remw x4, x11, x20", 4, 0x0345E23B, 0x00000000, 0x00000000, 0x00000000);
   { REMW(X8, X8, X8); }
   check("remw x8, x8, x8", 4, 0x0284643B, 0x00000000, 0x00000000, 0x00000000);
   { REMUW(X19, X5, X18); }
   check("remuw x19, x5, x18", 4, 0x0322F9BB, 0x00000000, 0x00000000, 0x00000000);
   { REMUW(X9, X9, X8); }
   check("remuw x9, x9, x8", 4, 0x0284F4BB, 0x00000000, 0x00000000, 0x00000000);
   { MIN(X3, X28, X7); }
   check("min x3, x28, x7", 4, 0x0A7E41B3, 0x00000000, 0x00000000, 0x00000000);
   { MIN(X14, X14, X12); }
   check("min x14, x14, x12", 4, 0x0AC74733, 0x00000000, 0x00000000, 0x00000000);
   { MAX(X31, X12, X20); }
   check("max x31, x12, x20", 4, 0x0B466FB3, 0x00000000, 0x00000000, 0x00000000);
   { MAX(X13, X13, X9); }
   check("max x13, x13, x9", 4, 0x0A96E6B3, 0x00000000, 0x00000000, 0x00000000);
   { SLTI(X4, X28, 1950); }
   check("slti x4, x28, 1950", 4, 0x79EE2213, 0x00000000, 0x00000000, 0x00000000);
   { SLTI(X15, X15, 64); }
   check("slti x15, x15, 64", 4, 0x0407A793, 0x00000000, 0x00000000, 0x00000000);
   { SLTIU(X10, X3, -868); }
   check("sltiu x10, x3, -868", 4, 0xC9C1B513, 0x00000000, 0x00000000, 0x00000000);
   { SLTIU(X9, X9, 96); }
   check("sltiu x9, x9, 96", 4, 0x0604B493, 0x00000000, 0x00000000, 0x00000000);
   { XORI(X9, X16, -726); }
   check("xori x9, x16, -726", 4, 0xD2A84493, 0x00000000, 0x00000000, 0x00000000);
   { XORI(X8, X8, 72); }
   check("xori x8, x8, 72", 4, 0x04844413, 0x00000000, 0x00000000, 0x00000000);
   { SLLIW(X12, X5, 23); }
   check("slliw x12, x5, 23", 4, 0x0172961B, 0x00000000, 0x00000000, 0x00000000);
   { SLLIW(X8, X8, 21); }
   check("slliw x8, x8, 21", 4, 0x0154141B, 0x00000000, 0x00000000, 0x00000000);
   { SRLIW(X28, X3, 23); }
   check("srliw x28, x3, 23", 4, 0x0171DE1B, 0x00000000, 0x00000000, 0x00000000);
   { SRLIW(X12, X12, 30); }
   check("srliw x12, x12, 30", 4, 0x01E6561B, 0x00000000, 0x00000000, 0x00000000);
   { SRAIW(X6, X12, 25); }
   check("sraiw x6, x12, 25", 4, 0x4196531B, 0x00000000, 0x00000000, 0x00000000);
   { SRAIW(X11, X11, 21); }
   check("sraiw x11, x11, 21", 4, 0x4155D59B, 0x00000000, 0x00000000, 0x00000000);
   { RORIW(X8, X20, 26); }
   check("roriw x8, x20, 26", 4, 0x61AA541B, 0x00000000, 0x00000000, 0x00000000);
   { RORIW(X11, X11, 27); }
   check("roriw x11, x11, 27", 4, 0x61B5D59B, 0x00000000, 0x00000000, 0x00000000);
   { BEXTI(X13, X24, 52); }
   check("bexti x13, x24, 52", 4, 0x4B4C5693, 0x00000000, 0x00000000, 0x00000000);
   { BEXTI(X11, X11, 34); }
   check("bexti x11, x11, 34", 4, 0x4A25D593, 0x00000000, 0x00000000, 0x00000000);
   { CLZW(X16, X12); }
   check("clzw x16, x12", 4, 0x6006181B, 0x00000000, 0x00000000, 0x00000000);
   { CLZW(X8, X8); }
   check("clzw x8, x8", 4, 0x6004141B, 0x00000000, 0x00000000, 0x00000000);
   { SEXT_B(X26, X9); }
   check("sext.b x26, x9", 4, 0x60449D13, 0x00000000, 0x00000000, 0x00000000);
   { SEXT_B(X15, X12); }
   check("sext.b x15, x12", 4, 0x60461793, 0x00000000, 0x00000000, 0x00000000);
   { SEXT_H(X7, X23); }
   check("sext.h x7, x23", 4, 0x605B9393, 0x00000000, 0x00000000, 0x00000000);
   { SEXT_H(X13, X15); }
   check("sext.h x13, x15", 4, 0x60579693, 0x00000000, 0x00000000, 0x00000000);
   { REV8(X26, X30); }
   check("rev8 x26, x30", 4, 0x6B8F5D13, 0x00000000, 0x00000000, 0x00000000);
   { REV8(X13, X13); }
   check("rev8 x13, x13", 4, 0x6B86D693, 0x00000000, 0x00000000, 0x00000000);
   { ZEXT_W(X3, X8); }
   check("zext.w x3, x8", 4, 0x080401BB, 0x00000000, 0x00000000, 0x00000000);
   { ZEXT_W(X9, X11); }
   check("zext.w x9, x11", 4, 0x080584BB, 0x00000000, 0x00000000, 0x00000000);
   { SEXT_W(X16, X7); }
   check("sext.w x16, x7", 4, 0x0003881B, 0x00000000, 0x00000000, 0x00000000);
   { SEXT_W(X13, X11); }
   check("sext.w x13, x11", 4, 0x0005869B, 0x00000000, 0x00000000, 0x00000000);
   { MV(X16, X20); }
   check("mv x16, x20", 4, 0x000A0813, 0x00000000, 0x00000000, 0x00000000);
   { MV(X8, X15); }
   check("mv x8, x15", 4, 0x00078413, 0x00000000, 0x00000000, 0x00000000);
   { NOT(X30, X21); }
   check("not x30, x21", 4, 0xFFFACF13, 0x00000000, 0x00000000, 0x00000000);
   { NOT(X13, X9); }
   check("not x13, x9", 4, 0xFFF4C693, 0x00000000, 0x00000000, 0x00000000);
   { NEG(X27, X22); }
   check("neg x27, x22", 4, 0x41600DB3, 0x00000000, 0x00000000, 0x00000000);
   { NEG(X9, X14); }
   check("neg x9, x14", 4, 0x40E004B3, 0x00000000, 0x00000000, 0x00000000);
   { SEQZ(X26, X23); }
   check("seqz x26, x23", 4, 0x001BBD13, 0x00000000, 0x00000000, 0x00000000);
   { SEQZ(X11, X15); }
   check("seqz x11, x15", 4, 0x0017B593, 0x00000000, 0x00000000, 0x00000000);
   { SNEZ(X29, X6); }
   check("snez x29, x6", 4, 0x00603EB3, 0x00000000, 0x00000000, 0x00000000);
   { SNEZ(X14, X13); }
   check("snez x14, x13", 4, 0x00D03733, 0x00000000, 0x00000000, 0x00000000);
   { LB(X3, X26, 1194); }
   check("lb x3, 1194(x26)", 4, 0x4AAD0183, 0x00000000, 0x00000000, 0x00000000);
   { LB(X15, X14, 96); }
   check("lb x15, 96(x14)", 4, 0x06070783, 0x00000000, 0x00000000, 0x00000000);
   { LBU(X31, X3, -747); }
   check("lbu x31, -747(x3)", 4, 0xD151CF83, 0x00000000, 0x00000000, 0x00000000);
   { LBU(X10, X10, 8); }
   check("lbu x10, 8(x10)", 4, 0x00854503, 0x00000000, 0x00000000, 0x00000000);
   { LH(X5, X19, 1764); }
   check("lh x5, 1764(x19)", 4, 0x6E499283, 0x00000000, 0x00000000, 0x00000000);
   { LH(X10, X15, 88); }
   check("lh x10, 88(x15)", 4, 0x05879503, 0x00000000, 0x00000000, 0x00000000);
   { LHU(X30, X12, -771); }
   check("lhu x30, -771(x12)", 4, 0xCFD65F03, 0x00000000, 0x00000000, 0x00000000);
   { LHU(X10, X8, 8); }
   check("lhu x10, 8(x8)", 4, 0x00845503, 0x00000000, 0x00000000, 0x00000000);
   { LWU(X26, X24, -1207); }
   check("lwu x26, -1207(x24)", 4, 0xB49C6D03, 0x00000000, 0x00000000, 0x00000000);
   { LWU(X10, X14, 112); }
   check("lwu x10, 112(x14)", 4, 0x07076503, 0x00000000, 0x00000000, 0x00000000);
   { SB(X7, X27, -320); }
   check("sb x7, -320(x27)", 4, 0xEC7D8023, 0x00000000, 0x00000000, 0x00000000);
   { SB(X8, X8, 32); }
   check("sb x8, 32(x8)", 4, 0x02840023, 0x00000000, 0x00000000, 0x00000000);
   { SH(X10, X17, -78); }
   check("sh x10, -78(x17)", 4, 0xFAA89923, 0x00000000, 0x00000000, 0x00000000);
   { SH(X13, X13, 72); }
   check("sh x13, 72(x13)", 4, 0x04D69423, 0x00000000, 0x00000000, 0x00000000);
   { FLW(F14, X27, -975); }
   check("flw f14, -975(x27)", 4, 0xC31DA707, 0x00000000, 0x00000000, 0x00000000);
   { FLW(F8, X8, 64); }
   check("flw f8, 64(x8)", 4, 0x04042407, 0x00000000, 0x00000000, 0x00000000);
   { FSW(F22, X19, 1397); }
   check("fsw f22, 1397(x19)", 4, 0x5769AAA7, 0x00000000, 0x00000000, 0x00000000);
   { FSW(F10, X10, 72); }
   check("fsw f10, 72(x10)", 4, 0x04A52427, 0x00000000, 0x00000000, 0x00000000);
   { FADD_S(F17, F1, F28); }
   check("fadd.s f17, f1, f28", 4, 0x01C0F8D3, 0x00000000, 0x00000000, 0x00000000);
   { FADD_S(F15, F10, F8); }
   check("fadd.s f15, f10, f8", 4, 0x008577D3, 0x00000000, 0x00000000, 0x00000000);
   { FSUB_S(F25, F26, F5); }
   check("fsub.s f25, f26, f5", 4, 0x085D7CD3, 0x00000000, 0x00000000, 0x00000000);
   { FSUB_S(F10, F10, F15); }
   check("fsub.s f10, f10, f15", 4, 0x08F57553, 0x00000000, 0x00000000, 0x00000000);
   { FMUL_S(F20, F24, F4); }
   check("fmul.s f20, f24, f4", 4, 0x104C7A53, 0x00000000, 0x00000000, 0x00000000);
   { FMUL_S(F8, F13, F15); }
   check("fmul.s f8, f13, f15", 4, 0x10F6F453, 0x00000000, 0x00000000, 0x00000000);
   { FDIV_S(F26, F25, F4); }
   check("fdiv.s f26, f25, f4", 4, 0x184CFD53, 0x00000000, 0x00000000, 0x00000000);
   { FDIV_S(F8, F11, F11); }
   check("fdiv.s f8, f11, f11", 4, 0x18B5F453, 0x00000000, 0x00000000, 0x00000000);
   { FMADD_S(F9, F2, F25, F4); }
   check("fmadd.s f9, f2, f25, f4", 4, 0x219174C3, 0x00000000, 0x00000000, 0x00000000);
   { FMADD_S(F15, F8, F9, F15); }
   check("fmadd.s f15, f8, f9, f15", 4, 0x789477C3, 0x00000000, 0x00000000, 0x00000000);
   { FSQRT_S(F11, F20); }
   check("fsqrt.s f11, f20", 4, 0x580A75D3, 0x00000000, 0x00000000, 0x00000000);
   { FSQRT_S(F11, F12); }
   check("fsqrt.s f11, f12", 4, 0x580675D3, 0x00000000, 0x00000000, 0x00000000);
   { FMIN_S(F15, F17, F18); }
   check("fmin.s f15, f17, f18", 4, 0x292887D3, 0x00000000, 0x00000000, 0x00000000);
   { FMIN_S(F15, F11, F12); }
   check("fmin.s f15, f11, f12", 4, 0x28C587D3, 0x00000000, 0x00000000, 0x00000000);
   { FMAX_S(F30, F18, F29); }
   check("fmax.s f30, f18, f29", 4, 0x29D91F53, 0x00000000, 0x00000000, 0x00000000);
   { FMAX_S(F11, F15, F10); }
   check("fmax.s f11, f15, f10", 4, 0x28A795D3, 0x00000000, 0x00000000, 0x00000000);
   { FSGNJ_S(F14, F4, F13); }
   check("fsgnj.s f14, f4, f13", 4, 0x20D20753, 0x00000000, 0x00000000, 0x00000000);
   { FSGNJ_S(F15, F13, F9); }
   check("fsgnj.s f15, f13, f9", 4, 0x209687D3, 0x00000000, 0x00000000, 0x00000000);
   { FMV_S(F22, F8); }
   check("fmv.s f22, f8", 4, 0x20840B53, 0x00000000, 0x00000000, 0x00000000);
   { FMV_S(F14, F9); }
   check("fmv.s f14, f9", 4, 0x20948753, 0x00000000, 0x00000000, 0x00000000);
   { FNEG_S(F7, F22); }
   check("fneg.s f7, f22", 4, 0x216B13D3, 0x00000000, 0x00000000, 0x00000000);
   { FNEG_S(F12, F9); }
   check("fneg.s f12, f9", 4, 0x20949653, 0x00000000, 0x00000000, 0x00000000);
   { FABS_S(F29, F25); }
   check("fabs.s f29, f25", 4, 0x219CAED3, 0x00000000, 0x00000000, 0x00000000);
   { FABS_S(F10, F13); }
   check("fabs.s f10, f13", 4, 0x20D6A553, 0x00000000, 0x00000000, 0x00000000);
   { FEQ_S(X5, F9, F29); }
   check("feq.s x5, f9, f29", 4, 0xA1D4A2D3, 0x00000000, 0x00000000, 0x00000000);
   { FEQ_S(X10, F15, F11); }
   check("feq.s x10, f15, f11", 4, 0xA0B7A553, 0x00000000, 0x00000000, 0x00000000);
   { FLT_S(X24, F31, F4); }
   check("flt.s x24, f31, f4", 4, 0xA04F9C53, 0x00000000, 0x00000000, 0x00000000);
   { FLT_S(X14, F15, F10); }
   check("flt.s x14, f15, f10", 4, 0xA0A79753, 0x00000000, 0x00000000, 0x00000000);
   { FLE_S(X22, F27, F8); }
   check("fle.s x22, f27, f8", 4, 0xA08D8B53, 0x00000000, 0x00000000, 0x00000000);
   { FLE_S(X10, F14, F14); }
   check("fle.s x10, f14, f14", 4, 0xA0E70553, 0x00000000, 0x00000000, 0x00000000);
   { FCLASS_S(X11, F14); }
   check("fclass.s x11, f14", 4, 0xE00715D3, 0x00000000, 0x00000000, 0x00000000);
   { FCLASS_S(X11, F13); }
   check("fclass.s x11, f13", 4, 0xE00695D3, 0x00000000, 0x00000000, 0x00000000);
   { FCVT_W_S(X11, F3, ROUND_DOWN); }
   check("fcvt.w.s x11, f3, rdn", 4, 0xC001A5D3, 0x00000000, 0x00000000, 0x00000000);
   { FCVT_W_S(X8, F13, ROUND_UP); }
   check("fcvt.w.s x8, f13, rup", 4, 0xC006B453, 0x00000000, 0x00000000, 0x00000000);
   { FCVT_S_W(F15, X23, ROUND_NEAREST_EVEN); }
   check("fcvt.s.w f15, x23, rne", 4, 0xD00B87D3, 0x00000000, 0x00000000, 0x00000000);
   { FCVT_S_W(F14, X13, ROUND_DOWN); }
   check("fcvt.s.w f14, x13, rdn", 4, 0xD006A753, 0x00000000, 0x00000000, 0x00000000);
   { FMV_X_W(X17, F31); }
   check("fmv.x.w x17, f31", 4, 0xE00F88D3, 0x00000000, 0x00000000, 0x00000000);
   { FMV_X_W(X9, F9); }
   check("fmv.x.w x9, f9", 4, 0xE00484D3, 0x00000000, 0x00000000, 0x00000000);
   { FMV_X_D(X30, F26); }
   check("fmv.x.d x30, f26", 4, 0xE20D0F53, 0x00000000, 0x00000000, 0x00000000);
   { FMV_X_D(X11, F9); }
   check("fmv.x.d x11, f9", 4, 0xE20485D3, 0x00000000, 0x00000000, 0x00000000);
   { FMV_W_X(F3, X9); }
   check("fmv.w.x f3, x9", 4, 0xF00481D3, 0x00000000, 0x00000000, 0x00000000);
   { FMV_W_X(F12, X8); }
   check("fmv.w.x f12, x8", 4, 0xF0040653, 0x00000000, 0x00000000, 0x00000000);
   { JR(X10); }
   check("jr x10", 4, 0x00050067, 0x00000000, 0x00000000, 0x00000000);
   { RET(); }
   check("ret", 4, 0x00008067, 0x00000000, 0x00000000, 0x00000000);
   { FSRM(X11); }
   check("fsrm x11", 4, 0x00259073, 0x00000000, 0x00000000, 0x00000000);
   { FSRMI(ROUND_DOWN); }
   check("fsrmi 2", 4, 0x00215073, 0x00000000, 0x00000000, 0x00000000);
   { FMUL_S_RM(F1, F2, F13, ROUND_UP); }
   check("fmul.s f1, f2, f13, rup", 4, 0x10D130D3, 0x00000000, 0x00000000, 0x00000000);
   { ADDI(R_SP, R_SP, -96); }
   check("addi sp, sp, -96", 4, 0xFA010113, 0x00000000, 0x00000000, 0x00000000);
   { ADDI(X9, R_SP, 0x3F4); }
   check("addi x9, sp, 0x3f4", 4, 0x3F410493, 0x00000000, 0x00000000, 0x00000000);
   { LW(X21, R_SP, 0xF4); }
   check("lw x21, 0xf4(sp)", 4, 0x0F412A83, 0x00000000, 0x00000000, 0x00000000);
   { SW(X21, R_SP, 0xF4); }
   check("sw x21, 0xf4(sp)", 4, 0x0F512A23, 0x00000000, 0x00000000, 0x00000000);
   { LD(X21, R_SP, 0x1F8); }
   check("ld x21, 0x1f8(sp)", 4, 0x1F813A83, 0x00000000, 0x00000000, 0x00000000);
   { SD(X21, R_SP, 0x1F8); }
   check("sd x21, 0x1f8(sp)", 4, 0x1F513C23, 0x00000000, 0x00000000, 0x00000000);
   { FLD(F27, R_SP, 0x140); }
   check("fld f27, 0x140(sp)", 4, 0x14013D87, 0x00000000, 0x00000000, 0x00000000);
   { FSD(F27, R_SP, 0x140); }
   check("fsd f27, 0x140(sp)", 4, 0x15B13027, 0x00000000, 0x00000000, 0x00000000);
   { FLI_S(F3, 0.25f); }
   check("fli.s f3, 0.25", 4, 0xF01401D3, 0x00000000, 0x00000000, 0x00000000);
   { FLI_S(F18, -1.0f); }
   check("fli.s f18, -1.0", 4, 0xF0100953, 0x00000000, 0x00000000, 0x00000000);
   { LI(X10, 5); }
   check("addi x10, x0, 5", 4, 0x00500513, 0x00000000, 0x00000000, 0x00000000);
   { LI(X10, (u64)(s64)-2000); }
   check("addi x10, x0, -2000", 4, 0x83000513, 0x00000000, 0x00000000, 0x00000000);
   { LI(X10, 0x12345678); }
   check("lui x10, 0x12345; addi x10, x10, 0x678", 8, 0x12345537, 0x67850513, 0x00000000, 0x00000000);
   { LI(X10, 0x7FFFFFFF); }
   check("lui x10, 0x80000; addiw x10, x10, -1", 8, 0x80000537, 0xFFF5051B, 0x00000000, 0x00000000);
   { LI(X10, 0xFEDCBA98); }
   check("lui x10, 0x7f6e6; addi x10, x10, -0x2b4; slli x10, x10, 1", 12, 0x7F6E6537, 0xD4C50513, 0x00151513, 0x00000000);
   { LI(X10, 0xFEDCBA99); }
   check("lui x10, 0xfedcc; addi x10, x10, -0x567; zext.w x10, x10", 12, 0xFEDCC537, 0xA9950513, 0x0805053B, 0x00000000);
   { LI(X10, (u64)0x123456 << 30); }
   check("lui x10, 0x48d16; addi x10, x10, -0x800; slli x10, x10, 20", 12, 0x48D16537, 0x80050513, 0x01451513, 0x00000000);
   { LI_FLOAT(X10, 1.0f); }
   check("lui x10, 0x3f800", 4, 0x3F800537, 0x00000000, 0x00000000, 0x00000000);
   { QuickFLI(F8, 3.5f, X10); }
   check("lui x10, 0x40600; fmv.w.x f8, x10", 8, 0x40600537, 0xF0050453, 0x00000000, 0x00000000);
   { const FixupBranch f = BLT(X3, X4); const u8 *start = code_ptr - 4; BGE_TO(X5, X6, start); J_TO(start); SetJumpTarget(f); }
   check("blt x3, x4, 1f; bge x5, x6, 2b; j 2b", 12, 0x0041C663, 0xFE62DEE3, 0xFF9FF06F, 0x00000000);
   { const FixupBranch f = J(); const u8 *start = code_ptr - 4; BEQ_TO(X8, R_ZERO, start); BNE_TO(X20, R_ZERO, start); SetJumpTarget(f); }
   check("j 1f; beqz x8, 2b; bnez x20, 2b", 12, 0x00C0006F, 0xFE040EE3, 0xFE0A1CE3, 0x00000000);
   { const FixupBranch f = BEQ(X3, X4); const FixupBranch g = BNE(X5, X6); const FixupBranch h = BLTU(X7, X8); SetJumpTarget(f); SetJumpTarget(g); SetJumpTarget(h); }
   check("beq x3, x4, 1f; bne x5, x6, 1f; bltu x7, x8, 1f", 12, 0x00418663, 0x00629463, 0x0083E263, 0x00000000);
   { QuickCallFunction(code_ptr + 8, X1); }
   check("jal x1, .+8", 4, 0x008000EF, 0x00000000, 0x00000000, 0x00000000);
}

/* The same where they have a short form */
static void test_short_instructions(void)
{
   { ADD(X14, X14, X9); }
   check("add x14, x14, x9", 2, 0x00009726, 0x00000000, 0x00000000, 0x00000000);
   { SUB(X13, X13, X11); }
   check("sub x13, x13, x11", 2, 0x00008E8D, 0x00000000, 0x00000000, 0x00000000);
   { AND(X14, X14, X11); }
   check("and x14, x14, x11", 2, 0x00008F6D, 0x00000000, 0x00000000, 0x00000000);
   { OR(X8, X8, X11); }
   check("or x8, x8, x11", 2, 0x00008C4D, 0x00000000, 0x00000000, 0x00000000);
   { XOR(X8, X8, X8); }
   check("xor x8, x8, x8", 2, 0x00008C21, 0x00000000, 0x00000000, 0x00000000);
   { ADDW(X10, X10, X14); }
   check("addw x10, x10, x14", 2, 0x00009D39, 0x00000000, 0x00000000, 0x00000000);
   { SUBW(X12, X12, X9); }
   check("subw x12, x12, x9", 2, 0x00009E05, 0x00000000, 0x00000000, 0x00000000);
   { SLLI(X13, X13, 19); }
   check("slli x13, x13, 19", 2, 0x000006CE, 0x00000000, 0x00000000, 0x00000000);
   { SRLI(X14, X14, 49); }
   check("srli x14, x14, 49", 2, 0x00009345, 0x00000000, 0x00000000, 0x00000000);
   { SRAI(X15, X15, 3); }
   check("srai x15, x15, 3", 2, 0x0000878D, 0x00000000, 0x00000000, 0x00000000);
   { LW(X13, X13, 96); }
   check("lw x13, 96(x13)", 2, 0x000052B4, 0x00000000, 0x00000000, 0x00000000);
   { LD(X15, X9, 112); }
   check("ld x15, 112(x9)", 2, 0x000078BC, 0x00000000, 0x00000000, 0x00000000);
   { FLD(F15, X15, 8); }
   check("fld f15, 8(x15)", 2, 0x0000279C, 0x00000000, 0x00000000, 0x00000000);
   { SW(X15, X15, 96); }
   check("sw x15, 96(x15)", 2, 0x0000D3BC, 0x00000000, 0x00000000, 0x00000000);
   { SD(X8, X8, 48); }
   check("sd x8, 48(x8)", 2, 0x0000F800, 0x00000000, 0x00000000, 0x00000000);
   { FSD(F15, X15, 32); }
   check("fsd f15, 32(x15)", 2, 0x0000B39C, 0x00000000, 0x00000000, 0x00000000);
   { MV(X16, X20); }
   check("mv x16, x20", 2, 0x00008852, 0x00000000, 0x00000000, 0x00000000);
   { MV(X8, X15); }
   check("mv x8, x15", 2, 0x0000843E, 0x00000000, 0x00000000, 0x00000000);
   { JR(X10); }
   check("jr x10", 2, 0x00008502, 0x00000000, 0x00000000, 0x00000000);
   { RET(); }
   check("ret", 2, 0x00008082, 0x00000000, 0x00000000, 0x00000000);
   { ADDI(R_SP, R_SP, -96); }
   check("addi sp, sp, -96", 2, 0x0000711D, 0x00000000, 0x00000000, 0x00000000);
   { ADDI(X9, R_SP, 0x3F4); }
   check("addi x9, sp, 0x3f4", 2, 0x00001FC4, 0x00000000, 0x00000000, 0x00000000);
   { LW(X21, R_SP, 0xF4); }
   check("lw x21, 0xf4(sp)", 2, 0x00005ADE, 0x00000000, 0x00000000, 0x00000000);
   { SW(X21, R_SP, 0xF4); }
   check("sw x21, 0xf4(sp)", 2, 0x0000DBD6, 0x00000000, 0x00000000, 0x00000000);
   { LD(X21, R_SP, 0x1F8); }
   check("ld x21, 0x1f8(sp)", 2, 0x00007AFE, 0x00000000, 0x00000000, 0x00000000);
   { SD(X21, R_SP, 0x1F8); }
   check("sd x21, 0x1f8(sp)", 2, 0x0000FFD6, 0x00000000, 0x00000000, 0x00000000);
   { FLD(F27, R_SP, 0x140); }
   check("fld f27, 0x140(sp)", 2, 0x00002D96, 0x00000000, 0x00000000, 0x00000000);
   { FSD(F27, R_SP, 0x140); }
   check("fsd f27, 0x140(sp)", 2, 0x0000A2EE, 0x00000000, 0x00000000, 0x00000000);
   { LI(X10, 5); }
   check("addi x10, x0, 5", 2, 0x00004515, 0x00000000, 0x00000000, 0x00000000);
   { LI(X10, 0x7FFFFFFF); }
   check("lui x10, 0x80000; addiw x10, x10, -1", 6, 0x80000537, 0x0000357D, 0x00000000, 0x00000000);
   { LI(X10, 0xFEDCBA98); }
   check("lui x10, 0x7f6e6; addi x10, x10, -0x2b4; slli x10, x10, 1", 10, 0x7F6E6537, 0xD4C50513, 0x00000506, 0x00000000);
   { LI(X10, (u64)0x123456 << 30); }
   check("lui x10, 0x48d16; addi x10, x10, -0x800; slli x10, x10, 20", 10, 0x48D16537, 0x80050513, 0x00000552, 0x00000000);
   { const FixupBranch f = BLT(X3, X4); const u8 *start = code_ptr - 4; BGE_TO(X5, X6, start); J_TO(start); SetJumpTarget(f); }
   check("blt x3, x4, 1f; bge x5, x6, 2b; j 2b", 10, 0x0041C563, 0xFE62DEE3, 0x0000BFE5, 0x00000000);
   { const FixupBranch f = J(); const u8 *start = code_ptr - 4; BEQ_TO(X8, R_ZERO, start); BNE_TO(X20, R_ZERO, start); SetJumpTarget(f); }
   check("j 1f; beqz x8, 2b; bnez x20, 2b", 10, 0x00A0006F, 0x1DE3DC75, 0x0000FE0A, 0x00000000);
}
#endif

int main(void)
{
   code_ptr = (u8 *)code;
#ifdef LOONGARCH64_EMITTER
   test_instructions();
   printf("loongarch64emittest: %s, %d instructions\n", failures ? "FAIL" : "ok", checked);
#else
   cpu_info.RiscV_Zba = true;
   test_instructions();
   cpu_info.RiscV_C = true;
   test_short_instructions();
   printf("riscvemittest: %s, %d instructions\n", failures ? "FAIL" : "ok", checked);
#endif
   return failures ? 1 : 0;
}
