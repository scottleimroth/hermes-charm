/* See fw_manifest.h. */
#include "fw_manifest.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "mbedtls/base64.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"

const char *fwm_res_str(fwm_res_t r)
{
    switch (r) {
    case FWM_OK: return "ok";
    case FWM_BAD_JSON: return "bad manifest JSON";
    case FWM_BAD_FIELD: return "bad manifest field";
    case FWM_WRONG_PROJECT: return "image is not hermes_charm";
    case FWM_NOT_NEWER: return "not newer than this firmware";
    case FWM_BLOCKED: return "this version was rolled back before";
    case FWM_TOO_BIG: return "image too big for the update slot";
    case FWM_BAD_SIG: return "signature invalid";
    }
    return "?";
}

static bool parse3(const char *s, long v[3])
{
    for (int i = 0; i < 3; i++) {
        if (!isdigit((unsigned char)*s)) return false;
        char *end;
        v[i] = strtol(s, &end, 10);
        if (end - s > 5) return false;
        s = end;
        if (i < 2) { if (*s != '.') return false; s++; }
    }
    return *s == 0;
}

int fw_version_cmp(const char *a, const char *b)
{
    long x[3], y[3];
    if (!a || !b || !parse3(a, x) || !parse3(b, y)) return -100;
    for (int i = 0; i < 3; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

static bool copy_str(const cJSON *o, const char *key, char *dst, size_t n, bool allow_empty)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!cJSON_IsString(it) || !it->valuestring) return false;
    size_t len = strlen(it->valuestring);
    if (len >= n || (!allow_empty && len == 0)) return false;
    memcpy(dst, it->valuestring, len + 1);
    return true;
}

static bool printable_no_bar(const char *s)
{
    for (; *s; s++)
        if (*s < 0x20 || *s > 0x7e || *s == '|') return false;
    return true;
}

static bool is_hex64(const char *s)
{
    if (strlen(s) != 64) return false;
    for (; *s; s++)
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f'))) return false;
    return true;
}

fwm_res_t fw_manifest_parse(const char *json, fw_manifest_t *m)
{
    memset(m, 0, sizeof *m);
    cJSON *o = cJSON_Parse(json);
    if (!cJSON_IsObject(o)) { cJSON_Delete(o); return FWM_BAD_JSON; }
    fwm_res_t r = FWM_BAD_FIELD;
    char sig_b64[160];
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(o, "size");
    if (!copy_str(o, "project", m->project, sizeof m->project, false)) goto out;
    if (!copy_str(o, "version", m->version, sizeof m->version, false)) goto out;
    if (!copy_str(o, "sha256", m->sha256, sizeof m->sha256, false) || !is_hex64(m->sha256)) goto out;
    if (!copy_str(o, "notes", m->notes, sizeof m->notes, true) || !printable_no_bar(m->notes)) goto out;
    if (!printable_no_bar(m->project) || !printable_no_bar(m->version)) goto out;
    if (!copy_str(o, "sig", sig_b64, sizeof sig_b64, false)) goto out;
    if (!cJSON_IsNumber(size) || size->valuedouble < 1024 || size->valuedouble > 16.0 * 1024 * 1024) goto out;
    m->size = (uint32_t)size->valuedouble;
    if ((double)m->size != size->valuedouble) goto out;
    if (mbedtls_base64_decode(m->sig, sizeof m->sig, &m->sig_len, (const unsigned char *)sig_b64,
                              strlen(sig_b64)) != 0 || m->sig_len < 8) goto out;
    r = FWM_OK;
out:
    cJSON_Delete(o);
    return r;
}

int fw_manifest_canonical(const fw_manifest_t *m, char *out, size_t n)
{
    int k = snprintf(out, n, "hermes-charm-fw|1|%s|%s|%lu|%s|%s", m->project, m->version,
                     (unsigned long)m->size, m->sha256, m->notes);
    return (k < 0 || (size_t)k >= n) ? -1 : k;
}

bool fw_sig_verify(const uint8_t *pub_der, size_t pub_len, const uint8_t *msg, size_t msg_len,
                   const uint8_t *sig, size_t sig_len)
{
    uint8_t h[32];
    if (mbedtls_sha256(msg, msg_len, h, 0) != 0) return false;
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    bool ok = mbedtls_pk_parse_public_key(&pk, pub_der, pub_len) == 0
              && mbedtls_pk_can_do(&pk, MBEDTLS_PK_ECKEY)
              && mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, h, sizeof h, sig, sig_len) == 0;
    mbedtls_pk_free(&pk);
    return ok;
}

fwm_res_t fw_manifest_check(const fw_manifest_t *m, const char *running, const char *blocked,
                            uint32_t slot_size, const uint8_t *pub_der, size_t pub_len)
{
    if (strcmp(m->project, FW_PROJECT) != 0) return FWM_WRONG_PROJECT;
    int c = fw_version_cmp(m->version, running);
    if (c == -100) return FWM_BAD_FIELD;
    if (c <= 0) return FWM_NOT_NEWER;
    if (blocked && blocked[0] && strcmp(blocked, m->version) == 0) return FWM_BLOCKED;
    if (m->size > slot_size) return FWM_TOO_BIG;
    char msg[320];
    int n = fw_manifest_canonical(m, msg, sizeof msg);
    if (n < 0) return FWM_BAD_FIELD;
    if (!fw_sig_verify(pub_der, pub_len, (const uint8_t *)msg, (size_t)n, m->sig, m->sig_len)) return FWM_BAD_SIG;
    return FWM_OK;
}

bool fw_image_head_ok(const uint8_t *head, const char *project, const char *version, char *why, size_t why_n)
{
    uint32_t magic = (uint32_t)head[32] | (uint32_t)head[33] << 8 | (uint32_t)head[34] << 16 | (uint32_t)head[35] << 24;
    char ver[33] = {0}, proj[33] = {0};
    memcpy(ver, head + 48, 32);
    memcpy(proj, head + 80, 32);
    if (head[0] != 0xE9 || magic != 0xABCD5432u) { snprintf(why, why_n, "not an ESP32 app image"); return false; }
    if (strcmp(proj, project) != 0) { snprintf(why, why_n, "image is %.32s, not %s", proj, project); return false; }
    if (strcmp(ver, version) != 0) { snprintf(why, why_n, "image says %.32s, manifest %s", ver, version); return false; }
    return true;
}
