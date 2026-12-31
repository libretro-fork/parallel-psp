/* The texture cache, on a backend that only counts: when a texture is made, found again and dropped. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include "Core/Config.h"
#include "Core/MemMapC.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/GPU.h"
#include "GPU/GPUState.h"

#define FIRST 0x08800000
#define TEXTURE_BYTES (64 * 64 * 4)

static int failures, builds, releases, unbinds;
static const TexCacheEntry *bound;
static SamplerCacheKey sampler;

#define CHECK(x) do { if (!(x)) { printf("texcachetest:%d: %s\n", __LINE__, #x); failures++; } } while (0)

static void bind(texture_cache_t *tc, TexCacheEntry *entry) { (void)tc; bound = entry; }
static void unbind(texture_cache_t *tc) { (void)tc; bound = NULL; unbinds++; }
static void set_sampler(texture_cache_t *tc, const SamplerCacheKey *key) { (void)tc; sampler = *key; }

static void build(texture_cache_t *tc, TexCacheEntry *entry)
{
   (void)tc;
   builds++;
   CHECK(!entry->texture);
   entry->texture = &builds;
}

static void release(texture_cache_t *tc, TexCacheEntry *entry, bool reuse)
{
   (void)tc;
   (void)reuse;
   CHECK(entry->texture == &builds);
   entry->texture = NULL;
   releases++;
}

static void set_texture(u32 addr, GETextureFormat format)
{
   gstate.texformat = ((u32)GE_CMD_TEXFORMAT << 24) | format;
   gstate.texmode = (u32)GE_CMD_TEXMODE << 24;
   gstate.texsize[0] = ((u32)GE_CMD_TEXSIZE0 << 24) | (6 << 8) | 6;
   gstate.texbufwidth[0] = ((u32)GE_CMD_TEXBUFWIDTH0 << 24) | ((addr >> 8) & 0x0F0000) | 64;
   gstate.texaddr[0] = ((u32)GE_CMD_TEXADDR0 << 24) | (addr & 0xFFFFF0);
}

static TexCacheEntry *use(texture_cache_t *tc, u32 addr, GETextureFormat format)
{
   TextureApplyResult result;

   set_texture(addr, format);
   result = texture_cache_apply(tc, true);
   CHECK(result.entry && !result.framebuffer && bound == result.entry);
   if (result.entry)
      texture_cache_apply_sampler(tc, &result, false, false);
   return result.entry;
}

static bool sorted(const TexCacheNode *nodes)
{
   size_t i;

   for (i = 1; i < RBUF_LEN(nodes); i++)
      if (nodes[i - 1].key >= nodes[i].key)
         return false;
   return true;
}

static void test_changes(texture_cache_t *tc)
{
   u32 *texels = (u32 *)GetPointerWriteUnchecked(FIRST);
   TexCacheEntry *first, *second;

   texels[0] = 1;
   first = use(tc, FIRST, GE_TFMT_8888);
   CHECK(builds == 1 && use(tc, FIRST, GE_TFMT_8888) == first && builds == 1);

   /* Without a sync nobody looks, with one the hash tells. */
   texels[0] = 2;
   CHECK(use(tc, FIRST, GE_TFMT_8888) == first && builds == 1);
   gstate_c.textureSyncTimeDomain++;
   second = use(tc, FIRST, GE_TFMT_8888);
   CHECK(second != first && builds == 2 && releases == 0 && RBUF_LEN(tc->second) == 1);

   /* What it was before is still there. */
   texels[0] = 1;
   gstate_c.textureSyncTimeDomain++;
   CHECK(use(tc, FIRST, GE_TFMT_8888) == first && builds == 2 && RBUF_LEN(tc->second) == 1);
   CHECK(RBUF_LEN(tc->cache) == 1);

   /* A write is as good as a sync, if it is near. */
   use(tc, FIRST, GE_TFMT_8888);
   texels[0] = 2;
   texture_cache_invalidate(tc, FIRST + TEXTURE_BYTES * 4, 64, GPU_INVALIDATE_HINT);
   CHECK(use(tc, FIRST, GE_TFMT_8888) == first);
   texture_cache_invalidate(tc, FIRST, 64, GPU_INVALIDATE_HINT);
   CHECK(use(tc, FIRST, GE_TFMT_8888) == second && builds == 2);

   /* In another format it isn't the same, and nothing is there where there is no memory. */
   use(tc, FIRST, GE_TFMT_5650);
   CHECK(builds == 3 && releases == 1 && RBUF_LEN(tc->cache) == 1);
   set_texture(0, GE_TFMT_8888);
   CHECK(!texture_cache_apply(tc, true).entry && !bound && unbinds == 1);
}

static void test_many(texture_cache_t *tc)
{
   TexCacheEntry *entries[200];
   int i, before;

   texture_cache_clear(tc, true);
   CHECK(releases == builds && RBUF_LEN(tc->cache) == 0 && RBUF_LEN(tc->second) == 0);
   builds = releases = 0;

   /* In an order that isn't that of the addresses */
   for (i = 0; i < 200; i++)
      entries[i] = use(tc, FIRST + (i * 77 % 200) * TEXTURE_BYTES, GE_TFMT_8888);
   CHECK(builds == 200 && RBUF_LEN(tc->cache) == 200 && sorted(tc->cache));
   for (i = 0; i < 200; i++)
      CHECK(use(tc, FIRST + (i * 77 % 200) * TEXTURE_BYTES, GE_TFMT_8888) == entries[i]);
   CHECK(builds == 200);

   /* Entries are taken again. */
   before = (int)RBUF_LEN(tc->blocks);
   texture_cache_clear(tc, true);
   for (i = 0; i < 200; i++)
      use(tc, FIRST + i * TEXTURE_BYTES, GE_TFMT_8888);
   CHECK((int)RBUF_LEN(tc->blocks) == before);

   /* What isn't used goes after a while, once there is much. */
   for (i = 0; i < 1000; i++)
   {
      gpuStats.totals.numFlips++;
      texture_cache_start_frame(tc);
      use(tc, FIRST, GE_TFMT_8888);
      if (i == 100)
         CHECK(RBUF_LEN(tc->cache) == 200);
   }
   CHECK(sorted(tc->cache));
   before = (int)RBUF_LEN(tc->cache);
   texture_cache_relieve(tc, use(tc, FIRST, GE_TFMT_8888));
   CHECK((int)RBUF_LEN(tc->cache) <= before && RBUF_LEN(tc->cache) >= 1);
   CHECK(use(tc, FIRST, GE_TFMT_8888) == tc->cache[0].entry);
}

static void test_samplers(texture_cache_t *tc)
{
   gstate.texfilter = ((u32)GE_CMD_TEXFILTER << 24) | 0x000101;
   gstate.texwrap = ((u32)GE_CMD_TEXWRAP << 24) | 0x000100;
   use(tc, FIRST, GE_TFMT_8888);
   CHECK((sampler.flags & (SAMPLER_MIN_LINEAR | SAMPLER_MAG_LINEAR)) == (SAMPLER_MIN_LINEAR | SAMPLER_MAG_LINEAR));
   CHECK((sampler.flags & (SAMPLER_CLAMP_S | SAMPLER_CLAMP_T)) == SAMPLER_CLAMP_T);
   gstate.texfilter = (u32)GE_CMD_TEXFILTER << 24;
   gstate.texwrap = ((u32)GE_CMD_TEXWRAP << 24) | 0x000001;
   use(tc, FIRST, GE_TFMT_8888);
   CHECK(!(sampler.flags & (SAMPLER_MIN_LINEAR | SAMPLER_MAG_LINEAR)));
   CHECK((sampler.flags & (SAMPLER_CLAMP_S | SAMPLER_CLAMP_T)) == SAMPLER_CLAMP_S);
   CHECK(sizeof(SamplerCacheKey) == 8);
}

int main(void)
{
   static const texture_cache_ops_t ops = { NULL, bind, unbind, build, release, set_sampler };
   static texture_cache_t cache;
   static framebuffer_manager_t framebuffers;

   g_MemorySize = RAM_NORMAL_SIZE;
   if (!mem_map_init(false))
   {
      printf("texcachetest: no memory map: FAIL\n");
      return 1;
   }
   g_Config.iTexFiltering = TEX_FILTER_AUTO;
   gstate_c.textureSyncTimeDomain = 1;
   cache.ops = &ops;
   texture_cache_init(&cache, NULL, NULL);
   cache.framebuffers = &framebuffers;
   texture_cache_config_changed(&cache);

   test_changes(&cache);
   test_many(&cache);
   test_samplers(&cache);

   texture_cache_clear(&cache, false);
   texture_cache_free(&cache);
   mem_map_shutdown();
   printf("texcachetest: %s\n", failures ? "FAIL" : "ok");
   return failures != 0;
}
