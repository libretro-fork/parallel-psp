#include <string.h>

#include "Common/Data/Format/SnappyDecode.h"

size_t snappy_decode(uint8_t *out, size_t out_size,
      const uint8_t *in, size_t in_size)
{
   const uint8_t *end   = in + in_size;
   size_t         total = 0;
   size_t         pos   = 0;
   unsigned       shift = 0;

   /* The length, in groups of seven bits. */
   for (;;)
   {
      if (in == end || shift > 28)
         return 0;
      total |= (size_t)(*in & 0x7f) << shift;
      shift += 7;
      if (!(*in++ & 0x80))
         break;
   }
   if (total > out_size)
      return 0;

   while (in < end)
   {
      const unsigned tag    = *in++;
      size_t         len    = (tag >> 2) + 1;
      size_t         offset = 0;

      if (!(tag & 3))
      {
         if (len > 60)
         {
            size_t bytes = len - 60;
            size_t i;
            if ((size_t)(end - in) < bytes)
               return 0;
            len = 0;
            for (i = 0; i < bytes; i++)
               len |= (size_t)in[i] << (8 * i);
            in += bytes;
            if (len >= total - pos)
               return 0;
            len++;
         }
         if (len > (size_t)(end - in) || len > total - pos)
            return 0;
         memcpy(out + pos, in, len);
         in  += len;
         pos += len;
         continue;
      }

      switch (tag & 3)
      {
         case 1:
            if (end - in < 1)
               return 0;
            len    = ((tag >> 2) & 7) + 4;
            offset = ((size_t)(tag >> 5) << 8) | in[0];
            in    += 1;
            break;
         case 2:
            if (end - in < 2)
               return 0;
            offset = (size_t)in[0] | ((size_t)in[1] << 8);
            in    += 2;
            break;
         default:
            if (end - in < 4)
               return 0;
            offset = (size_t)in[0] | ((size_t)in[1] << 8)
               | ((size_t)in[2] << 16) | ((size_t)in[3] << 24);
            in    += 4;
            break;
      }
      if (!offset || offset > pos || len > total - pos)
         return 0;

      if (offset >= len)
      {
         memcpy(out + pos, out + pos - offset, len);
         pos += len;
      }
      else /* The copy reads what it writes. */
      {
         for (; len; len--, pos++)
            out[pos] = out[pos - offset];
      }
   }
   return pos == total ? pos : 0;
}
