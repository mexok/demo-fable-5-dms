#include "dms.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* ---------------- string buffer ---------------- */

void sb_init(sbuf *b) { b->data = malloc(256); b->data[0] = 0; b->len = 0; b->cap = 256; }
void sb_free(sbuf *b) { free(b->data); b->data = NULL; b->len = b->cap = 0; }

static void sb_grow(sbuf *b, size_t need)
{
    if (b->len + need + 1 <= b->cap) return;
    while (b->cap < b->len + need + 1) b->cap *= 2;
    b->data = realloc(b->data, b->cap);
}

void sb_append(sbuf *b, const char *s, size_t n)
{
    sb_grow(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

void sb_puts(sbuf *b, const char *s) { sb_append(b, s, strlen(s)); }

void sb_printf(sbuf *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    sb_grow(b, (size_t)n);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    b->len += (size_t)n;
}

void sb_jstr(sbuf *b, const char *s)
{
    if (!s) { sb_puts(b, "null"); return; }
    sb_puts(b, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"':  sb_puts(b, "\\\""); break;
        case '\\': sb_puts(b, "\\\\"); break;
        case '\n': sb_puts(b, "\\n");  break;
        case '\r': sb_puts(b, "\\r");  break;
        case '\t': sb_puts(b, "\\t");  break;
        default:
            if (*p < 0x20) sb_printf(b, "\\u%04x", *p);
            else sb_append(b, (const char *)p, 1);
        }
    }
    sb_puts(b, "\"");
}

/* ---------------- SHA-256 ---------------- */

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    unsigned char buf[64];
    size_t buflen;
} sha256_ctx;

static const uint32_t K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

#define ROR(x,n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha256_block(sha256_ctx *c, const unsigned char *p)
{
    uint32_t w[64], a, b, d, e, f, g, h, t1, t2, cc;
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[i*4] << 24 | (uint32_t)p[i*4+1] << 16 |
               (uint32_t)p[i*4+2] << 8 | p[i*4+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i-15],7) ^ ROR(w[i-15],18) ^ (w[i-15] >> 3);
        uint32_t s1 = ROR(w[i-2],17) ^ ROR(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    a = c->state[0]; b = c->state[1]; cc = c->state[2]; d = c->state[3];
    e = c->state[4]; f = c->state[5]; g = c->state[6]; h = c->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ROR(e,6) ^ ROR(e,11) ^ ROR(e,25);
        uint32_t ch = (e & f) ^ (~e & g);
        t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = ROR(a,2) ^ ROR(a,13) ^ ROR(a,22);
        uint32_t mj = (a & b) ^ (a & cc) ^ (b & cc);
        t2 = S0 + mj;
        h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->state[0] += a; c->state[1] += b; c->state[2] += cc; c->state[3] += d;
    c->state[4] += e; c->state[5] += f; c->state[6] += g; c->state[7] += h;
}

void sha256_hex(const void *data, size_t len, char out[65])
{
    sha256_ctx c = { .state = {
        0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
        0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 }, .bitlen = 0, .buflen = 0 };
    const unsigned char *p = data;
    c.bitlen = (uint64_t)len * 8;
    while (len >= 64) { sha256_block(&c, p); p += 64; len -= 64; }
    memcpy(c.buf, p, len);
    c.buflen = len;
    c.buf[c.buflen++] = 0x80;
    if (c.buflen > 56) {
        memset(c.buf + c.buflen, 0, 64 - c.buflen);
        sha256_block(&c, c.buf);
        c.buflen = 0;
    }
    memset(c.buf + c.buflen, 0, 56 - c.buflen);
    for (int i = 0; i < 8; i++)
        c.buf[56 + i] = (unsigned char)(c.bitlen >> (56 - i * 8));
    sha256_block(&c, c.buf);
    for (int i = 0; i < 8; i++)
        snprintf(out + i * 8, 9, "%08x", c.state[i]);
}

/* ---------------- random hex ---------------- */

void rand_hex(char *out, size_t nbytes)
{
    FILE *f = fopen("/dev/urandom", "rb");
    for (size_t i = 0; i < nbytes; i++) {
        int byte = f ? fgetc(f) : (rand() & 0xff);
        snprintf(out + i * 2, 3, "%02x", byte & 0xff);
    }
    if (f) fclose(f);
}

/* ---------------- base64 decode ---------------- */

unsigned char *b64_decode(const char *in, size_t *outlen)
{
    static signed char tbl[256];
    static int init = 0;
    if (!init) {
        const char *alpha = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        memset(tbl, -1, sizeof tbl);
        for (int i = 0; i < 64; i++) tbl[(unsigned char)alpha[i]] = (signed char)i;
        init = 1;
    }
    size_t inlen = strlen(in);
    unsigned char *out = malloc(inlen / 4 * 3 + 4);
    if (!out) return NULL;
    size_t o = 0;
    unsigned int acc = 0;
    int nbits = 0;
    for (size_t i = 0; i < inlen; i++) {
        unsigned char ch = (unsigned char)in[i];
        if (ch == '=' || ch == '\n' || ch == '\r' || ch == ' ') continue;
        signed char v = tbl[ch];
        if (v < 0) { free(out); return NULL; }
        acc = (acc << 6) | (unsigned int)v;
        nbits += 6;
        if (nbits >= 8) {
            nbits -= 8;
            out[o++] = (unsigned char)((acc >> nbits) & 0xff);
        }
    }
    *outlen = o;
    return out;
}
