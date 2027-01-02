/* A PSP program for disc.sh, on a disc: reads a file in all ways there are and looks at every word, which has its own
 * place in the file in it. */

typedef unsigned char u8;
typedef unsigned int  u32;
typedef long long     s64;

int sceIoOpen(const char *path, int flags, int mode);
int sceIoClose(int fd);
int sceIoRead(int fd, void *data, u32 size);
int sceIoReadAsync(int fd, void *data, u32 size);
int sceIoWaitAsync(int fd, s64 *result);
int sceIoPollAsync(int fd, s64 *result);
int sceIoLseek32(int fd, int offset, int whence);
int sceIoWrite(int fd, const void *data, u32 size);
int sceDisplayWaitVblankStart(void);

#define FILE_BYTES (2 << 20)
#define ROOM       (1 << 20)

static u32 memory[(ROOM + 64) / 4] __attribute__((aligned(64)));
static u32 other[65536 / 4];
static int bad;

static void say(const char *text)
{
   u32 size = 0;
   while (text[size])
      size++;
   sceIoWrite(1, text, size);
}

static void look(const u32 *at, u32 from, u32 bytes)
{
   u32 i;
   for (i = 0; i < bytes / 4; i++)
      if (at[i] != ((from / 4 + i) * 2654435761u & 0xFFFF))
      {
         bad++;
         return;
      }
}

static void expect(int good)
{
   bad += !good;
}

static u32 seed = 1;
static u32 next_random(u32 below)
{
   seed = seed * 1664525u + 1013904223u;
   /* clang checks a division with an instruction that the PSP does not have. */
   return (u32)((unsigned long long)(seed >> 8) * below >> 24);
}

static void round_of_reads(int file, int second, int disc)
{
   /* video memory, and main memory without the cache */
   u32 *const vram     = (u32 *)0x04100000;
   u32 *const uncached = (u32 *)((u32)memory | 0x40000000);
   s64 result;
   u32 from, bytes;
   int i;

   for (i = 0; i < 12; i++)
   {
      bytes = (4 << next_random(19)) & ~3u;
      from  = next_random(FILE_BYTES - bytes) & ~3u;
      expect(sceIoLseek32(file, from, 0) == (int)from);
      expect(sceIoRead(file, (i & 1) ? uncached : memory, bytes) == (int)bytes);
      look(memory, from, bytes);
   }

   /* Two at once, and the game goes on with something else */
   from = next_random(FILE_BYTES - ROOM) & ~3u;
   sceIoLseek32(file, from, 0);
   sceIoLseek32(second, 1000, 0);
   expect(sceIoReadAsync(file, memory, ROOM) == 0);
   expect(sceIoReadAsync(second, other, sizeof(other)) == 0);
   while (sceIoPollAsync(file, &result) == 1)
      sceDisplayWaitVblankStart();
   expect(result == ROOM);
   look(memory, from, ROOM);
   expect(sceIoWaitAsync(second, &result) >= 0 && result == sizeof(other));
   look(other, 1000, sizeof(other));

   sceIoLseek32(file, 4096, 0);
   expect(sceIoRead(file, vram, 300000) == 300000);
   look(vram, 4096, 300000);

   /* To the end, and past it */
   sceIoLseek32(file, FILE_BYTES - 1000, 0);
   expect(sceIoRead(file, memory, 70000) == 1000);
   look(memory, FILE_BYTES - 1000, 1000);

   /* The whole disc, by the sector */
   sceIoLseek32(disc, 16, 0);
   expect(sceIoRead(disc, memory, 40) == 40 && ((u8 *)memory)[1] == 'C' && ((u8 *)memory)[5] == '1');
}

void start(void)
{
   const int file   = sceIoOpen("disc0:/PSP_GAME/USRDIR/DATA.BIN", 1, 0);
   const int second = sceIoOpen("disc0:/PSP_GAME/USRDIR/DATA.BIN", 1, 0);
   const int disc   = sceIoOpen("umd0:", 1, 0);
   int rounds       = 0;

   say("disc started\n");
   expect(file > 0 && second > 0 && disc > 0);
   for (;;)
   {
      round_of_reads(file, second, disc);
      if (bad)
         say("disc is bad\n");
      else if (++rounds == 5)
         say("disc is good\n");
      bad = 0;
      sceDisplayWaitVblankStart();
   }
}
