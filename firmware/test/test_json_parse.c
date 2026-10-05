/* Host unit test: firmware JSON parser vs. real bridge responses (fixtures written by
 * bridge/scripts/e2e_mock.py). Run: python3 firmware/test/run_host_tests.py */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "json_parse.h"

static char *slurp(const char *dir, const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = calloc(1, n + 1);
    fread(b, 1, n, f);
    fclose(f);
    return b;
}

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } \
                      else printf("  ok  %s\n", #c); } while (0)

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "fixtures";
    static agent_info_t ag[CHARM_AGENT_COUNT];
    static inbox_item_t items[10];
    static thread_t th;
    int cursor = -1, n = 0;
    char out[64];

    printf("sanitize\n");
    charm_sanitize_text("Nightly backup finished \xE2\x80\x94 all green \xE2\x9C\x85", out, sizeof out);
    CHECK(strcmp(out, "Nightly backup finished - all green [ok]") == 0);
    charm_sanitize_text("\xE2\x80\x9CHi\xE2\x80\x9D it\xE2\x80\x99s 5\xC2\xB0 \xF0\x9F\x98\x80!", out, sizeof out);
    CHECK(strcmp(out, "\"Hi\" it's 5 deg !") == 0);
    charm_sanitize_text("bad \xC3 utf8", out, sizeof out);
    CHECK(strstr(out, "bad ") == out);
    charm_sanitize_text("0123456789", out, 6);
    CHECK(strcmp(out, "01234") == 0);          /* uses the whole buffer, NUL-terminated */
    { char d[8]; charm_sanitize_text("agent", d, sizeof d); CHECK(strcmp(d, "agent") == 0); }

    printf("agents.json\n");
    char *j = slurp(dir, "agents.json");
    CHECK(charm_parse_agents(j, ag, &cursor));
    CHECK(cursor > 0);
    CHECK(CHARM_AGENT_COUNT == 7);
    CHECK(strcmp(ag[0].name, "Mail") == 0 && strcmp(ag[6].name, "Ops") == 0);
    CHECK(strcmp(ag[5].name, "Writer") == 0 && strcmp(ag[5].ring, "Writer") == 0);
    CHECK(strcmp(ag[6].ring, "Ops") == 0);
    CHECK(charm_agent_index("offdial") == -1);   /* not on the charm */
    for (int i = 0; i < CHARM_AGENT_COUNT; i++) CHECK(!ag[i].break_glass);
    CHECK(ag[0].health == HEALTH_READY);
    CHECK(!ag[6].needs_you);                /* ops approval was answered during the e2e run */
    free(j);

    printf("inbox.json\n");
    j = slurp(dir, "inbox.json");
    cursor = 0;
    CHECK(charm_parse_inbox(j, items, 10, &n, &cursor));
    CHECK(n == 3);
    CHECK(items[0].agent_idx == 6 && items[0].needs_you);   /* ops */
    CHECK(items[1].agent_idx == 3 && items[1].needs_you);   /* home */
    CHECK(items[2].agent_idx == 2 && !items[2].needs_you);  /* coder fyi */
    CHECK(strcmp(items[2].text, "Nightly backup finished - all green [ok]") == 0);
    CHECK(cursor == items[2].id);
    free(j);

    printf("thread_ops_pending.json\n");
    j = slurp(dir, "thread_ops_pending.json");
    CHECK(charm_parse_thread(j, 6, &th));
    CHECK(th.has_approval && th.approval_high);
    CHECK(strncmp(th.approval_id, "ap_", 3) == 0);
    CHECK(th.n_msgs >= 1 && th.msgs[th.n_msgs - 1].from_agent);
    free(j);

    printf("thread_coder_reply.json\n");
    j = slurp(dir, "thread_coder_reply.json");
    CHECK(charm_parse_thread(j, 2, &th));
    CHECK(!th.has_approval && !th.busy);
    CHECK(!th.msgs[th.n_msgs - 2].from_agent && strcmp(th.msgs[th.n_msgs - 2].text, "Why?") == 0);
    CHECK(th.msgs[th.n_msgs - 1].from_agent && strstr(th.msgs[th.n_msgs - 1].text, "coder mock"));
    free(j);

    printf("break-glass flag from bridge config\n");
    /* break_glass comes from the bridge; synthetic off-dial IDs are ignored */
    CHECK(charm_parse_agents("{\"cursor\":9,\"agents\":[{\"id\":\"notes\",\"name\":\"Notes\",\"break_glass\":true},"
                             "{\"id\":\"offdial\",\"name\":\"Ops\",\"break_glass\":true,\"needs_you\":true}]}",
                             ag, &cursor));
    CHECK(ag[4].break_glass && strcmp(ag[4].name, "Notes") == 0);
    CHECK(!ag[6].break_glass && !ag[6].needs_you);  /* off-dial flags must not affect Ops */
    /* a lying "risk: low" on a break-glass agent still needs hold (agent flag or warning) */
    CHECK(charm_parse_thread("{\"agent\":{\"id\":\"notes\",\"break_glass\":true},\"messages\":[],"
                             "\"pending_approval\":{\"id\":\"ap_b\",\"risk\":\"low\",\"hold_to_confirm\":false}}", 4, &th));
    CHECK(th.has_approval && th.approval_high);
    CHECK(charm_parse_thread("{\"warning\":\"break-glass\",\"messages\":[],"
                             "\"pending_approval\":{\"id\":\"ap_c\",\"risk\":\"low\",\"hold_to_confirm\":false}}", 4, &th));
    CHECK(th.approval_high);
    /* ordinary agent, low risk: no hold */
    CHECK(charm_parse_thread("{\"agent\":{\"id\":\"notes\",\"break_glass\":false},\"warning\":null,\"messages\":[],"
                             "\"pending_approval\":{\"id\":\"ap_d\",\"risk\":\"low\",\"hold_to_confirm\":false}}", 4, &th));
    CHECK(th.has_approval && !th.approval_high);

    printf("hostile input\n");
    CHECK(!charm_parse_thread("not json", 1, &th));
    CHECK(charm_parse_agents("{\"agents\":[{\"id\":\"unknown-agent\",\"name\":\"Ops\",\"needs_you\":true}]}", ag, &cursor));
    for (int i = 0; i < CHARM_AGENT_COUNT; i++) CHECK(!ag[i].needs_you && !ag[i].break_glass);
    /* either flag set => hold (fail safe) */
    CHECK(charm_parse_thread("{\"messages\":[],\"pending_approval\":{\"id\":\"ap_x\",\"risk\":\"high\",\"hold_to_confirm\":false}}", 1, &th));
    CHECK(th.approval_high);
    printf("ALL PASS\n");
    return 0;
}
