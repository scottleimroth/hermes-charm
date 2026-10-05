/* Shared data model between the network side and the UI.
 * Pure C, no ESP-IDF deps: also compiled by the desktop simulator (firmware/sim). */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define CHARM_AGENT_COUNT   7   /* dial size; extra break-glass agents stay off the dial by default */
#define CHARM_THREAD_MAX    6
#define CHARM_MSG_TEXT_MAX  1200
#define CHARM_ID_MAX        16
#define CHARM_NAME_MAX      24
#define CHARM_APPROVAL_ID_MAX 48

typedef enum {
    HEALTH_UNKNOWN = 0,
    HEALTH_READY,
    HEALTH_FAILED,
    HEALTH_UNCONFIGURED,
} agent_health_t;

typedef struct {
    char id[CHARM_ID_MAX];
    char name[CHARM_NAME_MAX];
    char ring[16];        /* compact ring label; full name shows in the centre */
    int  unread;
    bool needs_you;
    bool break_glass;
    bool busy;
    agent_health_t health;
} agent_info_t;

typedef struct {
    int  id;
    bool from_agent;
    char kind[12];        /* message|question|approval|reply|info|error */
    char text[CHARM_MSG_TEXT_MAX];
} thread_msg_t;

typedef struct {
    int  agent_idx;
    bool busy;            /* agent is thinking */
    int  n_msgs;
    thread_msg_t msgs[CHARM_THREAD_MAX];   /* oldest -> newest */
    bool has_approval;
    bool approval_high;   /* high risk => hold-to-confirm */
    char approval_id[CHARM_APPROVAL_ID_MAX];
} thread_t;

typedef struct {
    int  id;
    int  agent_idx;
    bool needs_you;
    char kind[12];
    char text[CHARM_MSG_TEXT_MAX];
} inbox_item_t;

typedef enum {
    LINK_BOOT = 0,
    LINK_NO_WIFI,
    LINK_WIFI_ONLY,        /* Wi-Fi up, bridge not reached yet */
    LINK_BRIDGE_OK,
    LINK_BRIDGE_DOWN,
    LINK_AUTH_FAIL,        /* 401: wrong charm key or device not allowlisted */
    LINK_PIN_MISMATCH,     /* TLS fingerprint changed: possible MITM */
    LINK_NO_KEY,           /* Wi-Fi set (e.g. over USB) but no bridge key yet: no bridge traffic */
} link_state_t;

typedef struct {
    link_state_t link;
    int  battery_pct;     /* -1 = no battery */
    bool charging;
    bool insecure_http;   /* bridge URL is plain http:// (bring-up only) */
} charm_status_t;

/* Fixed dial order (example ids; change to match your agents.yaml). Names/badges are refreshed from the bridge. */
/* break_glass is never hard-coded here: it comes from the bridge (agent/thread JSON). */
static const struct { const char *id, *name, *ring; } CHARM_DIAL[CHARM_AGENT_COUNT] = {
    {"mail", "Mail", "Mail"},
    {"research", "Research", "Research"},
    {"coder", "Coder", "Coder"},
    {"home", "Home", "Home"},
    {"notes", "Notes", "Notes"},
    {"writer", "Writer", "Writer"},
    {"ops", "Ops", "Ops"},
};

static inline int charm_agent_index(const char *id)
{
    for (int i = 0; i < CHARM_AGENT_COUNT; i++) {
        const char *a = CHARM_DIAL[i].id, *b = id;
        while (*a && *a == *b) { a++; b++; }
        if (*a == 0 && *b == 0) return i;
    }
    return -1;
}
