/* Host tests for the USB provisioning parser (usb_prov_parse.c). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "usb_prov_parse.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
                      else printf("  ok  %s\n", #c); } while (0)

static void b64(const char *in, char *out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = strlen(in), o = 0;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned char)in[i] << 16;
        if (i + 1 < n) v |= (unsigned char)in[i + 1] << 8;
        if (i + 2 < n) v |= (unsigned char)in[i + 2];
        out[o++] = t[(v >> 18) & 63];
        out[o++] = t[(v >> 12) & 63];
        out[o++] = i + 1 < n ? t[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? t[v & 63] : '=';
    }
    out[o] = 0;
}

static const char *parse_json(const char *json, charm_prov_t *p)
{
    static char enc[2048];
    b64(json, enc);
    return charm_prov_parse(enc, p);
}

int main(void)
{
    charm_prov_t p;
    const char *arg;
    char m[40], enc[2048], line[2200];

    printf("classify\n");
    CHECK(charm_prov_classify("I (123) wifi: hello", &arg) == PROV_LINE_IGNORE);
    CHECK(charm_prov_classify("CHARM-WIFI PING", &arg) == PROV_LINE_PING);
    CHECK(charm_prov_classify("CHARM-WIFI PING\r", &arg) == PROV_LINE_PING);
    CHECK(charm_prov_classify("CHARM-WIFIX", &arg) == PROV_LINE_BAD);
    CHECK(charm_prov_classify("CHARM-WIFI ", &arg) == PROV_LINE_BAD);
    CHECK(charm_prov_classify("CHARM-WIFI not base64!", &arg) == PROV_LINE_BAD);
    CHECK(charm_prov_classify("CHARM-WIFI eyJhIjoxfQ==", &arg) == PROV_LINE_PAYLOAD && !strcmp(arg, "eyJhIjoxfQ=="));
    memset(enc, 'A', 700); enc[700] = 0;
    snprintf(line, sizeof line, "CHARM-WIFI %s", enc);
    CHECK(charm_prov_classify(line, &arg) == PROV_LINE_BAD);   /* payload > CHARM_PROV_B64_MAX */

    printf("base64\n");
    unsigned char out[32];
    CHECK(charm_b64_decode("aGk=", 4, out, sizeof out) == 2 && out[0] == 'h' && out[1] == 'i');
    CHECK(charm_b64_decode("aGk", 3, out, sizeof out) == 2);       /* unpadded ok */
    CHECK(charm_b64_decode("a", 1, out, sizeof out) == -1);
    CHECK(charm_b64_decode("a$==", 4, out, sizeof out) == -1);
    CHECK(charm_b64_decode("aGVsbG8gd29ybGQ=", 16, out, 4) == -1);  /* output cap */

    printf("valid payloads\n");
    CHECK(parse_json("{\"ssid\":\"MyHomeWiFi\",\"password\":\"correct horse\"}", &p) == NULL);
    CHECK(!strcmp(p.ssid, "MyHomeWiFi") && !strcmp(p.pass, "correct horse") && !p.has_key && !p.has_url);
    CHECK(parse_json("{\"ssid\":\"Cafe\",\"password\":\"\"}", &p) == NULL && p.pass[0] == 0);   /* open network */
    CHECK(parse_json("{\"ssid\":\"S\",\"password\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}", &p) == NULL);
    CHECK(parse_json("{\"ssid\":\"House\",\"password\":\"12345678\",\"bridge_url\":\" https://bridge.example:8443/ \","
                     "\"charm_key\":\"0123456789abcdef0123456789abcdef\",\"cert_fp\":\"AB:CD\"}", &p) == NULL);
    CHECK(p.has_url && !strcmp(p.bridge_url, "https://bridge.example:8443"));
    CHECK(p.has_key && p.has_fp && !strcmp(p.cert_fp_raw, "AB:CD"));
    CHECK(parse_json("{\"ssid\":\"Caf\xC3\xA9 5G\",\"password\":\"p@ss w0rd!\"}", &p) == NULL);   /* UTF-8 SSID */
    CHECK(parse_json("{\"ssid\":\"12345678901234567890123456789012\",\"password\":\"12345678\"}", &p) == NULL);

    printf("bridge-only update (keeps saved Wi-Fi)\n");
    CHECK(parse_json("{\"bridge_url\":\"https://bridge.example:8443\",\"charm_key\":\"0123456789abcdef0123456789abcdef\","
                     "\"cert_fp\":\"B8:4F\"}", &p) == NULL);
    CHECK(!p.has_wifi && p.has_url && p.has_key && p.has_fp && p.ssid[0] == 0);
    CHECK(parse_json("{\"charm_key\":\"0123456789abcdef0123456789abcdef\"}", &p) == NULL && !p.has_wifi && p.has_key);
    CHECK(parse_json("{\"ssid\":\"Home\",\"password\":\"12345678\"}", &p) == NULL && p.has_wifi);
    CHECK(!strcmp(parse_json("{}", &p), "ssid-missing"));
    CHECK(!strcmp(parse_json("{\"password\":\"12345678\",\"charm_key\":\"0123456789abcdef0123456789abcdef\"}", &p), "ssid-missing"));
    CHECK(!strcmp(parse_json("{\"charm_key\":\"short\"}", &p), "key-short"));

    printf("rejected payloads (and wiped)\n");
    CHECK(!strcmp(parse_json("{\"password\":\"12345678\"}", &p), "ssid-missing"));
    CHECK(!strcmp(parse_json("{\"ssid\":\"\",\"password\":\"12345678\"}", &p), "ssid-missing"));
    CHECK(!strcmp(parse_json("{\"ssid\":\"123456789012345678901234567890123\",\"password\":\"12345678\"}", &p), "ssid-too-long"));
    CHECK(!strcmp(parse_json("{\"ssid\":\"a\\nb\",\"password\":\"12345678\"}", &p), "ssid-bad-chars"));
    CHECK(!strcmp(parse_json("{\"ssid\":\"x\"}", &p), "password-missing"));
    CHECK(!strcmp(parse_json("{\"ssid\":\"x\",\"password\":\"short\"}", &p), "password-length"));
    CHECK(p.ssid[0] == 0 && p.pass[0] == 0);   /* wiped on failure */
    CHECK(!strcmp(parse_json("{\"ssid\":\"x\",\"password\":\"0123456789012345678901234567890123456789012345678901234567890123x\"}", &p), "password-length"));
    CHECK(!strcmp(parse_json("{\"ssid\":\"x\",\"password\":\"zz23456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}", &p), "password-length"));
    CHECK(!strcmp(parse_json("{\"ssid\":\"x\",\"password\":\"tab\\there12\"}", &p), "password-bad-chars"));
    CHECK(!strcmp(parse_json("{\"ssid\":7,\"password\":\"12345678\"}", &p), "ssid-too-long"));
    CHECK(!strcmp(parse_json("[1,2]", &p), "bad-json"));
    CHECK(!strcmp(parse_json("not json", &p), "bad-json"));
    CHECK(!strcmp(parse_json("{\"ssid\":\"x\",\"password\":\"12345678\",\"bridge_url\":\"ftp://x\"}", &p), "url-bad"));
    CHECK(!strcmp(parse_json("{\"ssid\":\"x\",\"password\":\"12345678\",\"charm_key\":\"short\"}", &p), "key-short"));
    CHECK(!strcmp(charm_prov_parse("@@@@", &p), "bad-base64"));
    memset(enc, 'A', 601); enc[601] = 0;
    CHECK(!strcmp(charm_prov_parse(enc, &p), "too-long"));

    printf("mask\n");
    charm_mask_ssid("MyHomeWiFi", m, sizeof m);
    CHECK(!strcmp(m, "M***i (10 chars)"));
    CHECK(strstr(m, "HomeWiF") == NULL);
    charm_mask_ssid("ab", m, sizeof m);
    CHECK(!strcmp(m, "** (2 chars)"));
    charm_mask_ssid("", m, sizeof m);
    CHECK(!strcmp(m, "(none)"));

    printf(fails ? "FAILURES: %d\n" : "ALL PASS\n", fails);
    return fails != 0;
}
