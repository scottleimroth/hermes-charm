#include "json_parse.h"
#include <string.h>
#include <stdio.h>
#include "cJSON.h"

void charm_sanitize_text(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)(in ? in : "");
    if (!cap) return;
    while (*p && n + 1 < cap) {
        unsigned c = *p;
        if (c < 0x80) {
            if (c == '\n' || (c >= 0x20 && c != 0x7f)) out[n++] = (char)c;
            else if (c == '\t') out[n++] = ' ';
            p++;
            continue;
        }
        unsigned cp = 0; int len = 0;
        if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
        else { p++; out[n++] = '?'; continue; }
        int ok = 1;
        for (int i = 1; i < len; i++) {
            if ((p[i] & 0xC0) != 0x80) { ok = 0; break; }
            cp = (cp << 6) | (p[i] & 0x3F);
        }
        if (!ok) { p++; out[n++] = '?'; continue; }
        p += len;
        const char *rep = "?";
        switch (cp) {
        case 0x2018: case 0x2019: case 0x201B: case 0x2032: rep = "'"; break;
        case 0x201C: case 0x201D: case 0x201E: case 0x2033: rep = "\""; break;
        case 0x2013: case 0x2014: case 0x2212: rep = "-"; break;
        case 0x2026: rep = "..."; break;
        case 0x00A0: case 0x2009: case 0x200A: case 0x202F: rep = " "; break;
        case 0x2022: case 0x00B7: rep = "*"; break;
        case 0x00B0: rep = " deg"; break;
        case 0x2192: rep = "->"; break;
        case 0x2713: case 0x2714: case 0x2705: rep = "[ok]"; break;
        case 0x200B: case 0xFE0F: rep = ""; break;
        case 0x00E9: rep = "e"; break;
        default: rep = (cp >= 0x1F000) ? "" : "?"; break;   /* drop emoji */
        }
        size_t rl = strlen(rep);
        if (n + rl + 1 >= cap) break;
        memcpy(out + n, rep, rl);
        n += rl;
    }
    out[n] = 0;
}

static void copy_str(const cJSON *o, const char *key, char *out, size_t cap)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsString(v) && v->valuestring) charm_sanitize_text(v->valuestring, out, cap);
    else if (cap) out[0] = 0;
}

static int get_int(const cJSON *o, const char *key, int dflt)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? (int)v->valuedouble : dflt;
}

static bool get_bool(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsTrue(v);
}

static agent_health_t parse_health(const char *s)
{
    if (!strcmp(s, "ready")) return HEALTH_READY;
    if (!strcmp(s, "failed")) return HEALTH_FAILED;
    if (!strcmp(s, "unconfigured")) return HEALTH_UNCONFIGURED;
    return HEALTH_UNKNOWN;
}

bool charm_parse_agents(const char *json, agent_info_t out[CHARM_AGENT_COUNT], int *cursor)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    for (int i = 0; i < CHARM_AGENT_COUNT; i++) {
        memset(&out[i], 0, sizeof out[i]);
        snprintf(out[i].id, sizeof out[i].id, "%s", CHARM_DIAL[i].id);
        snprintf(out[i].name, sizeof out[i].name, "%s", CHARM_DIAL[i].name);
        snprintf(out[i].ring, sizeof out[i].ring, "%s", CHARM_DIAL[i].ring);
        out[i].break_glass = false;
    }
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "agents");
    bool ok = cJSON_IsArray(arr);
    const cJSON *a;
    cJSON_ArrayForEach(a, arr) {
        char id[CHARM_ID_MAX], health[16];
        copy_str(a, "id", id, sizeof id);
        int idx = charm_agent_index(id);
        if (idx < 0) continue;   /* unknown ids never appear on the dial */
        agent_info_t *o = &out[idx];
        char name[CHARM_NAME_MAX];
        copy_str(a, "name", name, sizeof name);
        if (name[0]) snprintf(o->name, sizeof o->name, "%s", name);
        o->unread = get_int(a, "unread", 0);
        o->needs_you = get_bool(a, "needs_you");
        o->busy = get_bool(a, "busy");
        o->break_glass = get_bool(a, "break_glass");
        copy_str(a, "health", health, sizeof health);
        o->health = parse_health(health);
    }
    if (cursor) *cursor = get_int(root, "cursor", -1);
    cJSON_Delete(root);
    return ok;
}

bool charm_parse_inbox(const char *json, inbox_item_t *items, int max, int *n, int *cursor)
{
    *n = 0;
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "items");
    bool ok = cJSON_IsArray(arr);
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        if (*n >= max) break;
        char agent[CHARM_ID_MAX];
        copy_str(it, "agent", agent, sizeof agent);
        inbox_item_t *o = &items[*n];
        memset(o, 0, sizeof *o);
        o->id = get_int(it, "id", 0);
        o->agent_idx = charm_agent_index(agent);
        o->needs_you = get_bool(it, "needs_you");
        copy_str(it, "kind", o->kind, sizeof o->kind);
        copy_str(it, "text", o->text, sizeof o->text);
        if (o->agent_idx >= 0) (*n)++;
    }
    if (cursor) *cursor = get_int(root, "cursor", *cursor);
    cJSON_Delete(root);
    return ok;
}

bool charm_parse_thread(const char *json, int agent_idx, thread_t *out)
{
    memset(out, 0, sizeof *out);
    out->agent_idx = agent_idx;
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    const cJSON *msgs = cJSON_GetObjectItemCaseSensitive(root, "messages");
    bool ok = cJSON_IsArray(msgs);
    int total = cJSON_GetArraySize(msgs);
    int skip = total > CHARM_THREAD_MAX ? total - CHARM_THREAD_MAX : 0;
    const cJSON *m;
    int i = 0;
    cJSON_ArrayForEach(m, msgs) {
        if (i++ < skip) continue;
        thread_msg_t *o = &out->msgs[out->n_msgs++];
        char dir[8];
        o->id = get_int(m, "id", 0);
        copy_str(m, "direction", dir, sizeof dir);
        o->from_agent = strcmp(dir, "agent") == 0;
        copy_str(m, "kind", o->kind, sizeof o->kind);
        copy_str(m, "text", o->text, sizeof o->text);
    }
    out->busy = get_bool(root, "busy");
    const cJSON *pa = cJSON_GetObjectItemCaseSensitive(root, "pending_approval");
    if (cJSON_IsObject(pa)) {
        copy_str(pa, "id", out->approval_id, sizeof out->approval_id);
        out->has_approval = out->approval_id[0] != 0;
        out->approval_high = get_bool(pa, "hold_to_confirm");
        char risk[8];
        copy_str(pa, "risk", risk, sizeof risk);
        if (!strcmp(risk, "high")) out->approval_high = true;   /* fail safe: either flag => hold */
        /* break-glass agent (bridge config flag): always hold-to-confirm, whatever "risk" says */
        const cJSON *ag = cJSON_GetObjectItemCaseSensitive(root, "agent");
        char warn[16];
        copy_str(root, "warning", warn, sizeof warn);
        if ((cJSON_IsObject(ag) && get_bool(ag, "break_glass")) || !strcmp(warn, "break-glass"))
            out->approval_high = true;
    }
    cJSON_Delete(root);
    return ok;
}

bool charm_parse_detail(const char *json, char *out, size_t cap)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) return false;
    copy_str(root, "detail", out, cap);
    cJSON_Delete(root);
    return out[0] != 0;
}
