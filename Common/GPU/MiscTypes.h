#pragma once

/* What the draw contexts tell the draw engines */

/* The state of the last pass, or of the last command buffer, is gone. */
#define INVALIDATE_RENDER_PASS_STATE    1
#define INVALIDATE_COMMAND_BUFFER_STATE 2

typedef void (*InvalidationCallback)(void *user, int flags);
