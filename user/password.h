#ifndef XII_PASSWORD_H
#define XII_PASSWORD_H

#define PW_ITER 100000
#define PW_TEXT(n) #n
#define PW_STRING(n) PW_TEXT(n)

struct pwsha { uint h[8]; unsigned long long bits; uchar buf[64]; uint used; };

static inline uint pwrot(uint x, int n) { return (x >> n) | (x << (32 - n)); }

static inline void pwcompress(struct pwsha *s, const uchar *p)
{
    static const uint k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    uint w[64];
    for (int i = 0; i < 16; i++)
        w[i] = (uint)p[i*4] << 24 | (uint)p[i*4+1] << 16 | (uint)p[i*4+2] << 8 | p[i*4+3];
    for (int i = 16; i < 64; i++) {
        uint a = w[i-15], b = w[i-2];
        w[i] = w[i-16] + (pwrot(a,7) ^ pwrot(a,18) ^ (a >> 3)) + w[i-7]
             + (pwrot(b,17) ^ pwrot(b,19) ^ (b >> 10));
    }
    uint a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    uint e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint t1 = h + (pwrot(e,6) ^ pwrot(e,11) ^ pwrot(e,25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
        uint t2 = (pwrot(a,2) ^ pwrot(a,13) ^ pwrot(a,22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static inline void pwsha_init(struct pwsha *s)
{
    static const uint h[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                               0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    for (int i = 0; i < 8; i++) s->h[i] = h[i];
    s->bits = 0; s->used = 0;
}

static inline void pwsha_update(struct pwsha *s, const void *data, uint n)
{
    const uchar *p = data;
    s->bits += (unsigned long long)n * 8;
    while (n) {
        uint m = 64 - s->used;
        if (m > n) m = n;
        for (uint i = 0; i < m; i++) s->buf[s->used + i] = p[i];
        s->used += m; p += m; n -= m;
        if (s->used == 64) { pwcompress(s, s->buf); s->used = 0; }
    }
}

static inline void pwsha_final(struct pwsha *s, uchar out[32])
{
    unsigned long long bits = s->bits;
    uchar pad = 0x80;
    pwsha_update(s, &pad, 1);
    pad = 0;
    while (s->used != 56) pwsha_update(s, &pad, 1);
    uchar len[8];
    for (int i = 0; i < 8; i++) len[i] = (uchar)(bits >> (56 - i * 8));
    pwsha_update(s, len, 8);
    for (int i = 0; i < 8; i++) {
        out[i*4] = s->h[i] >> 24; out[i*4+1] = s->h[i] >> 16;
        out[i*4+2] = s->h[i] >> 8; out[i*4+3] = s->h[i];
    }
}

static inline void pwhex(const uchar *in, uint n, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (uint i = 0; i < n; i++) { out[i*2] = digits[in[i] >> 4]; out[i*2+1] = digits[in[i] & 15]; }
    out[n*2] = 0;
}

static inline int pwdigit(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static inline int pwunhex(const char *in, uint n, uchar *out)
{
    for (uint i = 0; i < n; i++) {
        int a = pwdigit(in[i*2]), b = pwdigit(in[i*2+1]);
        if (a < 0 || b < 0) return -1;
        out[i] = (uchar)(a << 4 | b);
    }
    return 0;
}

static inline void pwdigest(const char *pass, const char *salt, uint iter, uchar out[32])
{
    struct pwsha s;
    uchar prev[32], next[32];
    pwsha_init(&s);
    pwsha_update(&s, salt, len(salt));
    pwsha_update(&s, ":", 1);
    pwsha_update(&s, pass, len(pass));
    pwsha_final(&s, prev);
    for (uint i = 0; i < iter; i++) {
        pwsha_init(&s);
        pwsha_update(&s, prev, 32);
        pwsha_update(&s, salt, len(salt));
        pwsha_final(&s, next);
        for (int j = 0; j < 32; j++) prev[j] = next[j];
    }
    for (int j = 0; j < 32; j++) out[j] = prev[j];
}

static inline int pwmkhash(const char *pass, const char *salt, char *out, uint cap)
{
    uchar sum[32]; char hex[65];
    pwdigest(pass, salt, PW_ITER, sum);
    pwhex(sum, 32, hex);
    int n = 0;
    const char *parts[4] = { "$ksha", PW_STRING(PW_ITER), salt, hex };
    for (int i = 0; i < 4; i++) {
        const char *p = parts[i];
        if (i) { if (n + 1 >= (int)cap) return -1; out[n++] = '$'; }
        while (*p) { if (n + 1 >= (int)cap) return -1; out[n++] = *p++; }
    }
    out[n] = 0;
    return 0;
}

static inline int pwcheck(const char *pass, const char *stored)
{
    const char *tag = "$ksha$";
    for (int i = 0; i < 6; i++) if (stored[i] != tag[i]) return -1;
    const char *p = stored + 6;
    uint iter = 0;
    while (*p >= '0' && *p <= '9') { iter = iter * 10 + (uint)(*p - '0'); p++; if (iter > 1000000u) return -1; }
    if (*p++ != '$' || !iter) return -1;
    const char *salt = p;
    while (*p && *p != '$') p++;
    if (*p != '$') return -1;
    uint saltlen = (uint)(p - salt); p++;
    if (saltlen != 16 || len(p) != 64) return -1;
    char saltbuf[17];
    for (uint i = 0; i < 16; i++) saltbuf[i] = salt[i];
    saltbuf[16] = 0;
    uchar sum[32], want[32];
    if (pwunhex(p, 32, want) < 0) return -1;
    pwdigest(pass, saltbuf, iter, sum);
    uchar diff = 0;
    for (int i = 0; i < 32; i++) diff |= sum[i] ^ want[i];
    return diff ? -1 : 0;
}

static inline void pwsalt(char out[17])
{
    uchar raw[8];
    if (S(GETENTROPY, raw, sizeof(raw), 0) < 0) {
        uint seed = (uint)S(MONOTICKS,0,0,0) ^ ((uint)S(GETPID,0,0,0) << 16) ^ 0x9e3779b9u;
        for (int i = 0; i < 8; i++) { seed = seed * 1103515245u + 12345u; raw[i] = (uchar)(seed >> 16); }
    }
    pwhex(raw, 8, out);
}

#endif
