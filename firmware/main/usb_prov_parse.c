#include "usb_prov_parse.h"
#include <stdio.h>
#include <string.h>
#include "cJSON.h"

static void wipe(void *p, size_t n)
{
    volatile unsigned char *v = p;
    while (n--) *v++ = 0;
}

static int b64v(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;   /* accept url-safe too */
    if (c == '/' || c == '_') return 63;
    return -1;
}

int charm_b64_decode(const char *in, size_t n, unsigned char *out, size_t cap)
{
    while (n && in[n - 1] == '=') n--;
    if (n % 4 == 1) return -1;
    size_t o = 0;
    unsigned acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        int v = b64v((unsigned char)in[i]);
        if (v < 0) return -1;
        acc = (acc << 6) | (unsigned)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (o >= cap) return -1;
            out[o++] = (unsigned char)((acc >> bits) & 0xFF);
        }
    }
    return (int)o;
}

prov_line_t charm_prov_classify(const char *line, const char **arg)
{
    const size_t pl = strlen(CHARM_PROV_PREFIX);
    while (*line == ' ' || *line == '\t') line++;
    if (strncmp(line, CHARM_PROV_PREFIX, pl) != 0) return PROV_LINE_IGNORE;
    const char *p = line + pl;
    if (*p != ' ') return PROV_LINE_BAD;
    while (*p == ' ') p++;
    size_t n = strlen(p);
    while (n && (p[n - 1] == ' ' || p[n - 1] == '\r')) n--;
    if (n == 4 && !strncmp(p, "PING", 4)) return PROV_LINE_PING;
    if (n == 0 || n > CHARM_PROV_B64_MAX) return PROV_LINE_BAD;
    for (size_t i = 0; i < n; i++)
        if (b64v((unsigned char)p[i]) < 0 && p[i] != '=') return PROV_LINE_BAD;
    if (arg) *arg = p;
    return PROV_LINE_PAYLOAD;
}

/* copy a JSON string member; returns 1 ok, 0 absent, -1 wrong type/too long */
static int take(const cJSON *o, const char *k, char *dst, size_t cap)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, k);
    if (!it || cJSON_IsNull(it)) return 0;
    if (!cJSON_IsString(it) || !it->valuestring) return -1;
    size_t n = strlen(it->valuestring);
    if (n >= cap) return -1;
    memcpy(dst, it->valuestring, n + 1);
    return 1;
}

static void trim(char *s)
{
    size_t n = strlen(s), i = 0;
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = 0;
    while (s[i] == ' ' || s[i] == '\t') i++;
    if (i) memmove(s, s + i, n - i + 1);
}

const char *charm_prov_parse(const char *b64, charm_prov_t *out)
{
    memset(out, 0, sizeof *out);
    size_t n = strlen(b64);
    while (n && (b64[n - 1] == ' ' || b64[n - 1] == '\r')) n--;
    if (n == 0 || n > CHARM_PROV_B64_MAX) return "too-long";
    unsigned char json[CHARM_PROV_JSON_MAX + 1];
    int jl = charm_b64_decode(b64, n, json, CHARM_PROV_JSON_MAX);
    if (jl <= 0) { wipe(json, sizeof json); return "bad-base64"; }
    json[jl] = 0;
    if (memchr(json, 0, (size_t)jl)) { wipe(json, sizeof json); return "bad-json"; }
    cJSON *root = cJSON_ParseWithLength((const char *)json, (size_t)jl);
    wipe(json, sizeof json);
    if (!root || !cJSON_IsObject(root)) { cJSON_Delete(root); return "bad-json"; }

    const char *err = NULL;
    int rs = take(root, "ssid", out->ssid, sizeof out->ssid);
    int rp = take(root, "password", out->pass, sizeof out->pass);
    if (rs < 0) err = "ssid-too-long";
    else if (rp < 0) err = "password-length";
    else if (rs == 1 && rp == 0) err = "password-missing";      /* explicit "" = open network */
    else if (rs == 0 && rp == 1) err = "ssid-missing";
    out->has_wifi = rs == 1;
    if (!err && take(root, "bridge_url", out->bridge_url, sizeof out->bridge_url) < 0) err = "url-too-long";
    if (!err && take(root, "charm_key", out->charm_key, sizeof out->charm_key) < 0) err = "key-too-long";
    if (!err && take(root, "cert_fp", out->cert_fp_raw, sizeof out->cert_fp_raw) < 0) err = "fp-bad";
    /* wipe cJSON's copies of the secrets before freeing */
    const char *sk[] = {"password", "charm_key", "ssid"};
    for (int i = 0; i < 3; i++) {
        cJSON *it = cJSON_GetObjectItemCaseSensitive(root, sk[i]);
        if (cJSON_IsString(it) && it->valuestring) wipe(it->valuestring, strlen(it->valuestring));
    }
    cJSON_Delete(root);
    if (err) goto fail;

    trim(out->bridge_url);
    trim(out->charm_key);
    trim(out->cert_fp_raw);
    out->has_url = out->bridge_url[0] != 0;
    out->has_key = out->charm_key[0] != 0;
    out->has_fp = out->cert_fp_raw[0] != 0;
    if (!out->has_wifi && !out->has_url && !out->has_key && !out->has_fp) { err = "ssid-missing"; goto fail; }
    /* SSID: 1..32 bytes, no control characters */
    size_t sl = strlen(out->ssid);
    if (out->has_wifi && sl == 0) { err = "ssid-missing"; goto fail; }
    for (size_t i = 0; i < sl; i++)
        if ((unsigned char)out->ssid[i] < 0x20 || out->ssid[i] == 0x7F) { err = "ssid-bad-chars"; goto fail; }
    /* password: "" (open), 8..63 printable ASCII, or 64 hex digits (raw PSK) */
    size_t pl = strlen(out->pass);
    if (pl != 0 && (pl < 8 || pl > 64)) { err = "password-length"; goto fail; }
    for (size_t i = 0; i < pl; i++) {
        unsigned char c = (unsigned char)out->pass[i];
        if (c < 0x20 || c > 0x7E) { err = "password-bad-chars"; goto fail; }
        if (pl == 64 && !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            err = "password-length"; goto fail;
        }
    }
    if (out->has_url) {
        if (strncmp(out->bridge_url, "https://", 8) != 0 && strncmp(out->bridge_url, "http://", 7) != 0) {
            err = "url-bad"; goto fail;
        }
        size_t ul = strlen(out->bridge_url);
        while (ul && out->bridge_url[ul - 1] == '/') out->bridge_url[--ul] = 0;
    }
    if (out->has_key && strlen(out->charm_key) < 24) { err = "key-short"; goto fail; }
    return NULL;
fail:
    wipe(out, sizeof *out);
    return err;
}

void charm_mask_ssid(const char *ssid, char *out, size_t cap)
{
    size_t n = strlen(ssid);
    if (n == 0) snprintf(out, cap, "(none)");
    else if (n <= 2) snprintf(out, cap, "** (%u chars)", (unsigned)n);
    else {
        char a = ssid[0], b = ssid[n - 1];
        if ((unsigned char)a < 0x20 || (unsigned char)a > 0x7E) a = '?';
        if ((unsigned char)b < 0x20 || (unsigned char)b > 0x7E) b = '?';
        snprintf(out, cap, "%c***%c (%u chars)", a, b, (unsigned)n);
    }
}
