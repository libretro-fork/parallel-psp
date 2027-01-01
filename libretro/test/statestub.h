/* Save states for tests of single modules: in state, state_size bytes of it. */

#include <string.h>
#include "Common/Serialize/Serializer.h"

#ifndef STATE_BYTES
#define STATE_BYTES 65536
#endif
static u8 state[STATE_BYTES];
static size_t state_at;
static size_t state_size;
static bool loading, state_bad;

int state_section(PointerWrap *p, const char *title, int min_ver, int ver)
{
	char found[16];
	memset(found, 0, sizeof(found));
	strncpy(found, title, sizeof(found));
	state_do(p, found, sizeof(found));
	if (memcmp(found, title, strlen(title) < 16 ? strlen(title) : 16))
		state_bad = true;
	state_do(p, &ver, sizeof(ver));
	return ver < min_ver ? 0 : ver;
}
void state_section_end(PointerWrap *p, const char *title) { (void)p; (void)title; }
void state_do(PointerWrap *p, void *data, size_t size)
{
	(void)p;
	/* As in the core, nothing is read of a bad one. */
	if (state_bad || size > (loading ? state_size : sizeof(state)) - state_at)
	{
		state_bad = true;
		return;
	}
	if (loading)
		memcpy(data, state + state_at, size);
	else
		memcpy(state + state_at, data, size);
	state_at += size;
}
int state_count(PointerWrap *p, int count, size_t elem_size)
{
	state_do(p, &count, sizeof(count));
	if (loading && (count < 0 || (size_t)count > (state_size - state_at) / elem_size))
	{
		state_bad = true;
		return 0;
	}
	return count;
}
u8 *state_lend(PointerWrap *p, size_t size)
{
	(void)p;
	if (state_bad || size > (loading ? state_size : sizeof(state)) - state_at)
	{
		state_bad = true;
		return NULL;
	}
	state_at += size;
	return state + state_at - size;
}
void state_string(PointerWrap *p, char *text, size_t size)
{
	const int len = state_count(p, loading ? 0 : (int)strlen(text) + 1, 1);
	if (loading && (size_t)len > size)
	{
		state_bad = true;
		return;
	}
	state_do(p, text, len);
}
void state_time(PointerWrap *p, struct tm *t) { state_do(p, t, sizeof(*t)); }
void state_fail(PointerWrap *p) { (void)p; state_bad = true; }
bool state_failed(const PointerWrap *p) { (void)p; return state_bad; }
bool state_loading(const PointerWrap *p) { (void)p; return loading; }
void state_skip(PointerWrap *p, size_t size)
{
	(void)p;
	if (size > state_size - state_at)
		state_bad = true;
	else
		state_at += size;
}
size_t state_remaining(const PointerWrap *p) { (void)p; return state_size - state_at; }
size_t state_offset(const PointerWrap *p) { (void)p; return state_at; }
void state_write(PointerWrap *p, void *data, size_t size) { (void)p; (void)data; (void)size; loading = false; }
