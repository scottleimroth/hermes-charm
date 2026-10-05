/* Bridge JSON -> model. Portable (cJSON only) so it is unit-tested on the host
 * against real bridge responses (firmware/test). */
#pragma once
#include <stddef.h>
#include "model.h"

/* UTF-8 -> what the built-in Montserrat fonts can draw (ASCII). Smart quotes, dashes,
 * ellipsis are mapped; other non-ASCII becomes '?'. Always NUL-terminates. */
void charm_sanitize_text(const char *in, char *out, size_t cap);

bool charm_parse_agents(const char *json, agent_info_t out[CHARM_AGENT_COUNT], int *cursor);
bool charm_parse_inbox(const char *json, inbox_item_t *items, int max, int *n, int *cursor);
bool charm_parse_thread(const char *json, int agent_idx, thread_t *out);
/* returns the "detail" string of an error body if present */
bool charm_parse_detail(const char *json, char *out, size_t cap);
