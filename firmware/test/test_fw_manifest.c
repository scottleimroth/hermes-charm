/* host test: fw_manifest.c against throwaway-key fixtures from make_fw_fixtures.py */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fw_manifest.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static const char *dir;

static size_t slurp(const char *name, uint8_t *buf, size_t cap)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "rb");
    if (!f) { printf("missing %s\n", p); exit(2); }
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = 0;
    return n;
}

static uint8_t pub[256];
static size_t pub_len;

static fwm_res_t run(const char *name, uint32_t slot)
{
    char json[2048], fn[64];
    snprintf(fn, sizeof fn, "%s.json", name);
    slurp(fn, (uint8_t *)json, sizeof json);
    fw_manifest_t m;
    fwm_res_t r = fw_manifest_parse(json, &m);
    if (r != FWM_OK) return r;
    return fw_manifest_check(&m, "1.1.0", "", slot, pub, pub_len);
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    dir = argv[1];
    pub_len = slurp("pub.der", pub, sizeof pub);

    CHECK(fw_version_cmp("1.1.0", "1.0.4") > 0);
    CHECK(fw_version_cmp("1.0.10", "1.0.9") > 0);
    CHECK(fw_version_cmp("1.1.0", "1.1.0") == 0);
    CHECK(fw_version_cmp("2.0.0", "10.0.0") < 0);
    CHECK(fw_version_cmp("1.1", "1.1.0") == -100);
    CHECK(fw_version_cmp("1.1.0-rc", "1.1.0") == -100);
    CHECK(fw_version_cmp("", "1.1.0") == -100);

    CHECK(run("good", 0x500000) == FWM_OK);
    CHECK(run("old", 0x500000) == FWM_NOT_NEWER);
    CHECK(run("same", 0x500000) == FWM_NOT_NEWER);
    CHECK(run("other_project", 0x500000) == FWM_WRONG_PROJECT);
    CHECK(run("wrong_key", 0x500000) == FWM_BAD_SIG);
    CHECK(run("tampered_notes", 0x500000) == FWM_BAD_SIG);
    CHECK(run("tampered_size", 0x500000) == FWM_BAD_SIG);
    CHECK(run("tampered_version", 0x500000) == FWM_BAD_SIG);
    CHECK(run("big", 4096) == FWM_TOO_BIG);
    CHECK(run("big", 0x500000) == FWM_OK);
    CHECK(run("bar_notes", 0x500000) == FWM_BAD_FIELD);
    CHECK(run("notjson", 0x500000) == FWM_BAD_JSON);

    /* blocked (rolled-back) version */
    char json[2048];
    slurp("good.json", (uint8_t *)json, sizeof json);
    fw_manifest_t m;
    CHECK(fw_manifest_parse(json, &m) == FWM_OK);
    CHECK(fw_manifest_check(&m, "1.1.0", "1.1.1", 0x500000, pub, pub_len) == FWM_BLOCKED);
    CHECK(fw_manifest_check(&m, "1.1.0", "1.1.0", 0x500000, pub, pub_len) == FWM_OK);
    char canon[320];
    CHECK(fw_manifest_canonical(&m, canon, sizeof canon) > 0);
    CHECK(strncmp(canon, "hermes-charm-fw|1|hermes_charm|1.1.1|4096|", 41) == 0);

    /* image head */
    uint8_t img[4096];
    slurp("good.img", img, sizeof img);
    char why[96];
    CHECK(fw_image_head_ok(img, "hermes_charm", "1.1.1", why, sizeof why));
    CHECK(!fw_image_head_ok(img, "hermes_charm", "1.1.2", why, sizeof why));
    CHECK(strstr(why, "manifest 1.1.2") != NULL);
    slurp("other_project.img", img, sizeof img);
    CHECK(!fw_image_head_ok(img, "hermes_charm", "2.0.0", why, sizeof why));
    img[0] = 0;
    CHECK(!fw_image_head_ok(img, "other_fw", "2.0.0", why, sizeof why));

    /* field validation */
    CHECK(fw_manifest_parse("{\"project\":\"hermes_charm\",\"version\":\"1.1.1\",\"size\":4096,"
                            "\"sha256\":\"ABC\",\"notes\":\"\",\"sig\":\"AAAAAAAAAAAA\"}", &m) == FWM_BAD_FIELD);
    CHECK(fw_manifest_parse("{\"project\":\"hermes_charm\",\"version\":\"1.1.1\",\"size\":4096.5,"
                            "\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\","
                            "\"notes\":\"\",\"sig\":\"AAAAAAAAAAAA\"}", &m) == FWM_BAD_FIELD);
    CHECK(fw_manifest_parse("[]", &m) == FWM_BAD_JSON);

    printf("%s (%d failures)\n", fails ? "FAILED" : "all fw_manifest tests passed", fails);
    return fails != 0;
}
