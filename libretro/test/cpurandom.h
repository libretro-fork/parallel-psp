/* Random code, and what the interpreter makes of it. After cpustub.h */

#include "Core/MIPS/MIPSAnalyst.h"

#define CODE  RAM
#define DATA  0x08900000
#define STOP  0x08800800
#define COUNT 12

/* For a sum alone: small numbers that aren't 0, so that nothing is rounded */
static bool whole_numbers;

/* What an assembler makes. Others have results too, but the jits don't get them right. */
static bool good_encoding(u32 op)
{
   const int n = GetNumVectorElements(GetVecSize(op));

   if (op >> 26 == 0)
   {
      const int rs = (op >> 21) & 31, sa = (op >> 6) & 31;

      switch (op & 63)
      {
         case 0: case 3: return rs == 0;
         case 2: return rs <= 1;
         case 4: case 7: return sa == 0;
         case 6: return sa <= 1;
         default: return true;
      }
   }
   /* The table takes 0x18 for 0x20. */
   if (op >> 26 == 31 && (op & 63) == 0x18)
      return false;
   switch (mips_op_compile(op))
   {
      /* ext and ins of bits that aren't there */
      case COMPILE_Special3: return op & 4 ? ((op >> 11) & 31) >= ((op >> 6) & 31) : ((op >> 11) & 31) + ((op >> 6) & 31) < 32;
      case COMPILE_VDot: case COMPILE_VScl: case COMPILE_VHdp: case COMPILE_VRot: case COMPILE_Vhoriz: return n >= 2;
      case COMPILE_VCrs: return n == 3;
      case COMPILE_Mftv: return (op & 0xFF) < 128 + VFPU_CTRL_MAX;
      case COMPILE_VCrossQuat: return n >= 3;
      case COMPILE_VDet: return n == 2;
      case COMPILE_VIdt: case COMPILE_Vbfy: return n == 2 || n == 4;
      case COMPILE_Vcmov: return (op & 0x70000) != 0x70000;
      case COMPILE_Vx2i: return op & 0x20000 ? n <= 2 : n == 1;
      case COMPILE_Vi2x: return op & 0x20000 ? n == 2 || n == 4 : n == 4;
      case COMPILE_Vh2f: return n <= 2;
      case COMPILE_ColorConv: return n == 4;
      default: return true;
   }
}

/* A sum of nothing but -0 is 0 for the interpreter and -0 for the others, and it multiplies infinities by the 0
 * of an element that isn't there. */
static bool adds_up(u32 op)
{
   switch (mips_op_compile(op))
   {
      case COMPILE_VDot: case COMPILE_VHdp: case COMPILE_Vhoriz: case COMPILE_VDet: case COMPILE_VCrossQuat:
      case COMPILE_Vmmul: case COMPILE_Vtfm:
         return true;
      default:
         return false;
   }
}

static bool has_zero_or_nan(const MIPSState *mips)
{
   int i;

   for (i = 0; i < 128; i++)
   {
      if (!(mips->vi[i] & 0x7FFFFFFF) || (mips->vi[i] & 0x7F800000) == 0x7F800000)
         return true;
   }
   return false;
}

/* Sums that a jit may round another way: they are tested with whole numbers alone. */
static bool rounds_differently(u32 op)
{
#if defined(FUSED_ADDS)
   return adds_up(op);
#elif defined(OTHER_DOT_ORDER)
   return (mips_op_compile(op) == COMPILE_VDot || mips_op_compile(op) == COMPILE_Vhoriz) && GetVecSize(op) == V_Quad;
#else
   (void)op;
   return false;
#endif
}

/* All that adds up but vavg, which multiplies by a third for one */
static bool stays_whole(u32 op)
{
   return adds_up(op) && (mips_op_compile(op) != COMPILE_Vhoriz || ((op >> 16) & 0x1F) != 7);
}

static bool can_test(u32 op)
{
   const u64 flags = mips_op_flags(op);

   /* The core's own, those that go elsewhere, and what isn't of the CPU alone */
   if (MIPS_IS_EMUHACK(op) || !mips_op_function(op) || (flags & (DELAYSLOT | BAD_INSTRUCTION)) || op >> 26 == 0x2F || mips_is_syscall(op))
      return false;
   if ((op & 0xFC00003F) == 13 || op >> 26 == 63 || mips_op_compile(op) == COMPILE_NONE)
      return false;
   if (!whole_numbers && rounds_differently(op))
      return false;
   /* mfc0 and mtc0: those registers would still be what the interpreter made of them. */
   if (op >> 26 == 16 && ((op >> 21) & 31) != 10 && ((op >> 21) & 31) != 14)
      return false;
   /* mfic and mtic, the same with whether there are interrupts */
   if (op >> 26 == 28 && ((op & 63) == 36 || (op & 63) == 38))
      return false;
   if (!good_encoding(op))
      return false;
   /* ctc1: the rounding mode is another test's. vrnds sets the state of the random numbers, vrnd changes it. */
   return (op & 0xFFE00000) != 0x44C00000;
}

/* Those that read or write memory do so from gp, near by and aligned where they have to be. */
static u32 random_op(void)
{
   u32 op;

   do
      op = next_random();
   while (!can_test(op));
   if (mips_op_flags(op) & (IN_MEM | OUT_MEM))
   {
      const u32 what = op >> 26;
      u32 keep = 0x7F0;

      if (what == 32 || what == 34 || what == 36 || what == 38 || what == 40 || what == 42 || what == 46)
         keep = 0x7FF;
      else if (what >= 50 && what != 56 && what != 57)
         keep = 0x7F3;
      op = (op & 0xFC1F0000) | (MIPS_REG_GP << 21) | (op & keep);
   }
   return op;
}

static MIPSState after_reset;

static void random_registers(MIPSState *mips, bool zeros)
{
   static const u32 special[] = { 0, 0x80000000, 0x3F800000, 0xBF800000, 0x3F000000, 1, 0x4F000000 };
   int i;

   *mips = after_reset;
   for (i = 1; i < 32; i++)
      mips->r[i] = DATA + (next_random() & 0x7FFF0);
   for (i = 0; i < 32 + 128; i++)
   {
      const u32 r = next_random();
      const u32 value = r & 3 ? 0x3C000000 + (next_random() & 0x87FFFFFF) : special[zeros ? (r >> 2) % 7 : 2 + (r >> 2) % 5];

      if (i < 32)
         mips->fi[i] = value;
      else
         mips->vi[i - 32] = value;
      if (whole_numbers && i >= 32)
         mips->v[i - 32] = (float)((int)(r >> 8 & 63) + 1) * (r & 1 ? 1.0f : -1.0f);
   }
   mips->hi = next_random();
   mips->lo = next_random();
   mips->fpcond = next_random() & 1;
   mips->vfpuCtrl[VFPU_CTRL_CC] = next_random() & 0x3F;
   mips->pc = CODE;
   mips->r[MIPS_REG_GP] = DATA;
   mips->r[MIPS_REG_RA] = STOP;
}

/* NaNs may be other ones, and only the lowest bit of the FPU condition counts. */
static bool same_float(u32 a, u32 b)
{
   return a == b || ((a & 0x7FFFFFFF) > 0x7F800000 && (b & 0x7FFFFFFF) > 0x7F800000);
}

static bool same_state(const MIPSState *a, const MIPSState *b)
{
   int i;

   for (i = 0; i < 32; i++)
   {
      if (a->r[i] != b->r[i] || !same_float(a->fi[i], b->fi[i]))
         return false;
   }
   for (i = 0; i < 128; i++)
   {
      if (!same_float(a->vi[i], b->vi[i]))
         return false;
   }
   for (i = 0; i < 16; i++)
   {
      if (a->vfpuCtrl[i] != b->vfpuCtrl[i])
         return false;
   }
   return a->hi == b->hi && a->lo == b->lo && !((a->fpcond ^ b->fpcond) & 1) && a->fcr31 == b->fcr31;
}

#define DATA_SIZE 0x810

typedef struct
{
   u32 ops[COUNT];
   int count;
   u32 size;
   MIPSState start, want;
   u8 before[DATA_SIZE], wanted[DATA_SIZE];
} random_code_t;

static random_code_t code;

/* Call this first. */
static void random_data(void)
{
   int i;

   mips_reset(CPU_CORE_INTERPRETER);
   after_reset = mipsr4k;
   for (i = 0; i < DATA_SIZE; i += 4)
      WriteUnchecked_U32(0x3C000000 + (next_random() & 0x87FFFFFF), DATA + i);
}

/* Code that went wrong once */
static const u32 known_code[][2] =
{
   { 0xDCF06790, 0xD043FDB1 }, /* vbfy2.q with an S prefix */
   { 0xDECF9DC3, 0xF396186D }, /* vmzero.t with a D prefix */
   { 0xDE453DF9, 0xF393CE2F }, /* vmidt.t with a D prefix */
   { 0x02010750, 0xBB800692 }, /* mfhi to the zero register, and swr from it */
};
#define KNOWN_CODE ((int)(sizeof(known_code) / sizeof(known_code[0])))

/* The i-th code: known_code or up to COUNT random instructions, and jr ra, to be started with code.start and code.before */
static void make_code(int i)
{
   /* vpfxs, vpfxt and vpfxd, jr ra */
   const u32 last[5] = { 0xDC0000E4, 0xDD0000E4, 0xDE000000, MIPS_MAKE_JR_RA(), 0 };
   u8 *data = GetPointerWriteUnchecked(DATA);
   const u32 *known = i < KNOWN_CODE ? known_code[i] : NULL;
   const int count  = known ? 2 : 1 + i % COUNT;
   const bool zeros = (i & 4) != 0;

   whole_numbers = count == 1 && (next_random() & 1);
   random_registers(&mipsr4k, zeros);
   code.count = count;
   code.start = mipsr4k;
   memcpy(code.before, data, DATA_SIZE);
   for (i = 0; i < count; )
   {
      u32 op;

      do
         op = known ? known[i] : random_op();
      while (whole_numbers && !stays_whole(op));

      code.want = mipsr4k;
      memcpy(code.wanted, data, DATA_SIZE);
      mips_interpret(&mipsr4k, op);
      /* Only the interpreter has a prefix's write mask for lv.q too, and the flag of a division by 0. */
      if (mipsr4k.r[MIPS_REG_GP] != DATA || mipsr4k.r[MIPS_REG_RA] != STOP || mipsr4k.fcr31 != code.want.fcr31 || (adds_up(op) && has_zero_or_nan(&mipsr4k)) || (op >> 26 == 0x36 && code.want.vfpuCtrl[VFPU_CTRL_DPREFIX] & 0xF00))
      {
         mipsr4k = code.want;
         memcpy(data, code.wanted, DATA_SIZE);
      }
      else
         code.ops[i++] = op;
   }
   /* The default prefixes: if a block leaves others, a jit doesn't rely on them from then on. */
   for (i = 0; i < 3; i++)
      mips_interpret(&mipsr4k, last[i]);
   code.want = mipsr4k;
   memcpy(code.wanted, data, DATA_SIZE);
   code.size = (count + 5) * 4;

   for (i = 0; i < count; i++)
      WriteUnchecked_U32(code.ops[i], CODE + i * 4);
   for (i = 0; i < 5; i++)
      WriteUnchecked_U32(last[i], CODE + (count + i) * 4);
}

static void random_code_start(void)
{
   mipsr4k = code.start;
   memcpy(GetPointerWriteUnchecked(DATA), code.before, DATA_SIZE);
}

/* What is in the registers and in memory now, and says what is wrong */
static bool random_code_good(const char *how)
{
   const u8 *data = GetPointerUnchecked(DATA);
   int i;

   if (same_state(&mipsr4k, &code.want) && !memcmp(data, code.wanted, DATA_SIZE))
      return true;
   printf("other results of");
   for (i = 0; i < code.count; i++)
      printf(" %08x", code.ops[i]);
   printf(" %s\n", how);
   for (i = 0; i < 32; i++)
   {
      if (mipsr4k.r[i] != code.want.r[i])
         printf("   r%d %08x, not %08x\n", i, mipsr4k.r[i], code.want.r[i]);
   }
   for (i = 0; i < 32; i++)
   {
      if (!same_float(mipsr4k.fi[i], code.want.fi[i]))
         printf("   f%d %08x, not %08x\n", i, mipsr4k.fi[i], code.want.fi[i]);
   }
   for (i = 0; i < 128; i++)
   {
      if (!same_float(mipsr4k.vi[voffset[i]], code.want.vi[voffset[i]]))
         printf("   v%d %08x, not %08x\n", i, mipsr4k.vi[voffset[i]], code.want.vi[voffset[i]]);
   }
   for (i = 0; i < 16; i++)
   {
      if (mipsr4k.vfpuCtrl[i] != code.want.vfpuCtrl[i])
         printf("   ctrl%d %08x, not %08x\n", i, mipsr4k.vfpuCtrl[i], code.want.vfpuCtrl[i]);
   }
   if (memcmp(data, code.wanted, DATA_SIZE))
      printf("   memory\n");
   if (mipsr4k.hi != code.want.hi || mipsr4k.lo != code.want.lo || ((mipsr4k.fpcond ^ code.want.fpcond) & 1) || mipsr4k.fcr31 != code.want.fcr31)
      printf("   hi %08x lo %08x cond %x fcr31 %x, not %08x %08x %x %x\n", mipsr4k.hi, mipsr4k.lo, mipsr4k.fpcond, mipsr4k.fcr31, code.want.hi, code.want.lo, code.want.fpcond, code.want.fcr31);
   return false;
}
