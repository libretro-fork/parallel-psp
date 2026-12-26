/* A PSP program for dialog.sh: opens a message dialog and looks at what it draws,
 * which only the software renderer leaves in video memory. */

typedef unsigned char u8;
typedef unsigned int  u32;

#define VRAM 0x44000000

int sceIoWrite(int fd, const void *data, u32 size);
int sceDisplayWaitVblankStart(void);
int sceDisplaySetFrameBuf(void *top, int stride, int format, int sync);
int sceGeListEnQueue(const void *list, void *stall, int cbid, void *arg);
int sceGeDrawSync(int type);
int sceUtilityMsgDialogInitStart(void *request);
int sceUtilityMsgDialogShutdownStart(void);
int sceUtilityMsgDialogUpdate(int speed);
int sceUtilityMsgDialogGetStatus(void);

/* The frame buffer, for whatever is drawn next: address, stride and format, and the whole screen as its region */
static const u32 screen[] __attribute__((aligned(16))) =
{
   0x9C000000, 0x9D040200, 0xD2000003, 0x15000000, 0x16043DDF, 0xD4000000, 0xD5043DDF, 0x4C000000, 0x0F000000, 0x0C000000
};

static struct
{
   u32  size;
   int  language, swap, priorities[4], result, reserved[4];
   int  dialog_result, type;
   u32  error;
   char text[512];
   u32  options, pressed;
} request __attribute__((aligned(16)));

typedef char size_check[sizeof(request) == 580 ? 1 : -1];

static void say(const char *text)
{
   u32 size = 0;
   while (text[size])
      size++;
   sceIoWrite(1, text, size);
}

static void clear(void)
{
   volatile u32 *vram = (volatile u32 *)VRAM;
   int i;
   for (i = 0; i < 512 * 272; i++)
      vram[i] = 0;
}

/* How often a line isn't the same as the one above it, where the text is: three for a block with a shadow, and more
 * for letters */
static int changes(void)
{
   const u32 *vram = (const u32 *)VRAM;
   int count = 0;
   int x, y;
   for (y = 121; y < 150; y++)
   {
      for (x = 210; x < 270; x++)
         if (vram[y * 512 + x] != vram[(y - 1) * 512 + x])
            break;
      count += x < 270;
   }
   return count;
}

void start(void)
{
   static const char text[] = "SSSS";
   int i, status;

   sceGeListEnQueue(screen, 0, -1, 0);
   sceGeDrawSync(0);
   sceDisplaySetFrameBuf((void *)0x04000000, 512, 3, 1);

   request.size          = 580;
   request.language      = 1;
   request.priorities[0] = 0x11;
   request.priorities[1] = 0x13;
   request.priorities[2] = 0x12;
   request.priorities[3] = 0x10;
   request.type          = 1;
   for (i = 0; text[i]; i++)
      request.text[i] = text[i];
   say(sceUtilityMsgDialogInitStart(&request) == 0 ? "dialog started\n" : "dialog didn't start\n");

   for (i = 0; i < 100; i++)
   {
      clear();
      status = sceUtilityMsgDialogGetStatus();
      if (status == 2)
         sceUtilityMsgDialogUpdate(1);
      sceGeDrawSync(0);
      sceDisplayWaitVblankStart();
   }
   i = changes();
   say(i >= 10 ? "letters\n" : i ? "blocks\n" : "nothing\n");
   for (;;)
      sceDisplayWaitVblankStart();
}
