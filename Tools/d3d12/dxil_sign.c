/* dxil_sign: writes a DXIL container's checksum (dxbc_hash.h), which
 * Mesa's spirv2dxil leaves empty and Direct3D 12 checks.
 *   dxil_sign <container>...
 * C89. Build tool only. */
#include <stdio.h>
#include <stdlib.h>
#include "dxbc_hash.h"

int main(int argc, char **argv)
{
   int i;
   for (i = 1; i < argc; i++)
   {
      FILE *f = fopen(argv[i], "rb+");
      unsigned char *d;
      long n;
      if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) < 32 || fseek(f, 0, SEEK_SET))
      {
         fprintf(stderr, "dxil_sign: cannot read %s\n", argv[i]);
         return 1;
      }
      d = (unsigned char *)malloc((size_t)n);
      if (!d || fread(d, 1, (size_t)n, f) != (size_t)n || memcmp(d, "DXBC", 4))
      {
         fprintf(stderr, "dxil_sign: %s is no container\n", argv[i]);
         return 1;
      }
      dxbc_sign(d, (unsigned)n);
      if (fseek(f, 0, SEEK_SET) || fwrite(d, 1, (size_t)n, f) != (size_t)n || fclose(f))
      {
         fprintf(stderr, "dxil_sign: cannot write %s\n", argv[i]);
         return 1;
      }
      free(d);
   }
   return 0;
}
