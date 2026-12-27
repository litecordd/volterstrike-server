/* Volter Strike - local server.
   Serves the browser game (VolterStrike.html) over HTTP and relays LAN multiplayer traffic
   between browsers over WebSocket, so friends on the same Wi-Fi / LAN just open the address.

   Windows:  VolterStrikeServer.exe            (x86_64-w64-mingw32-gcc ... -lws2_32 -lshell32)
   macOS:    cc -O2 vs_server.c -o vs_server   (VolterStrikeServer.command does this)
   Linux:    cc -O2 vs_server.c -o vs_server

   Options:  --port N   (default 8080)   --no-browser

   Relay protocol (binary WebSocket messages, first byte = type):
     client -> server  'H' info        host a room            -> 'h' u16 room
                       'U' info        update room info (host)
                       'J' u16 room    join a room            -> 'j' u8 ok, u16 peer   (host gets 'c' u16 peer)
                       'D' u16 peer .. data (host: to peer, client: to host)
                       'Q' [mode]      quick match: join the fullest open quick-match room
                                       -> 'j' like 'J', or 'n' = no room, host one yourself ('H')
     server -> client  'd' u16 peer .. data
                       'c' u16 peer    new peer in your room (host)
                       'x' u16 peer    peer left (host) / room closed (client, peer 0)
   Room info: name|mode|map|players|inMatch|quick|maxPlayers
   HTTP:  /            the game
          /rooms       JSON list of rooms, LAN addresses, port, players connected (GET or POST)
          /api/...     online accounts (POST, JSON body): register, login, me, update,
                       friends, friend_add, friend_remove, user, admin, logout
   Accounts are stored in accounts.txt next to the server (passwords salted + hashed, SHA-256). */
#ifdef _WIN32
#define _CRT_RAND_S
#define FD_SETSIZE 512
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
typedef int socklen_t;
#define CLOSESOCK closesocket
static int sock_err(void) { return WSAGetLastError(); }
#define WOULD_BLOCK(e) ((e) == WSAEWOULDBLOCK)
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <limits.h>
#include <stdlib.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#define CLOSESOCK close
static int sock_err(void) { return errno; }
#define WOULD_BLOCK(e) ((e) == EAGAIN || (e) == EWOULDBLOCK || (e) == EINTR)
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <time.h>
#include <ctype.h>

#define MAX_CONN 400
#define MAX_ROOMS 64
#define GAME_FILE "VolterStrike.html"

typedef struct {
    SOCKET s; int used;
    int ws;                          /* 1 after the WebSocket upgrade */
    unsigned char* in; size_t inLen, inCap;
    unsigned char* out; size_t outLen, outCap, outOff;
    int closeAfterFlush;
    int role;                        /* 0 none, 1 room host, 2 room client */
    int room;                        /* room slot */
    int peer;                        /* peer id (clients) */
    char ip[48];
    time_t opened, lastActive;
    unsigned char* frag; size_t fragLen, fragCap; int fragOp;
} Conn;

typedef struct { int used, id, host, nextPeer; char info[200]; } Room;

static Conn C[MAX_CONN];
static Room R[MAX_ROOMS];
static int nextRoomId = 1;
static int g_port = 8080;
static char g_dir[4096];
static char g_ips[8][48]; static int g_ipCount;

/* ------------------------------------------------------------------ log */
#ifdef VS_EMBED
static volatile int g_stop;
static int g_quiet = 1;
#else
static int g_quiet;
#endif
static int g_public;
static char g_data[4096];   /* folder for accounts.txt (default: next to the server; --data DIR or VS_DATA) */
static void logf_(const char* fmt, ...)
{
    if (g_quiet) return;
    time_t t = time(NULL); struct tm* tm = localtime(&t);
    printf("[%02d:%02d:%02d] ", tm->tm_hour, tm->tm_min, tm->tm_sec);
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n"); fflush(stdout);
}

/* ------------------------------------------------------------------ SHA-1 + base64 (WebSocket handshake) */
typedef struct { uint32_t h[5]; uint64_t len; unsigned char buf[64]; size_t n; } Sha1;
#define ROL(v, b) (((v) << (b)) | ((v) >> (32 - (b))))
static void sha1_block(Sha1* s, const unsigned char* p)
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 80; i++) w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 80; i++)
    {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = ROL(a, 5) + f + e + k + w[i];
        e = d; d = c; c = ROL(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}
static void sha1(const unsigned char* data, size_t len, unsigned char out[20])
{
    Sha1 s = {{0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0}, 0, {0}, 0};
    s.len = len;
    while (len >= 64) { sha1_block(&s, data); data += 64; len -= 64; }
    unsigned char tail[128]; memset(tail, 0, sizeof tail);
    memcpy(tail, data, len); tail[len] = 0x80;
    size_t tl = len + 1 + 8 <= 64 ? 64 : 128;
    uint64_t bits = s.len * 8;
    for (int i = 0; i < 8; i++) tail[tl - 1 - i] = (unsigned char)(bits >> (i * 8));
    sha1_block(&s, tail); if (tl == 128) sha1_block(&s, tail + 64);
    for (int i = 0; i < 5; i++) { out[i * 4] = s.h[i] >> 24; out[i * 4 + 1] = s.h[i] >> 16; out[i * 4 + 2] = s.h[i] >> 8; out[i * 4 + 3] = s.h[i]; }
}
static void base64(const unsigned char* p, size_t n, char* out)
{
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3)
    {
        uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        out[o++] = T[(v >> 18) & 63]; out[o++] = T[(v >> 12) & 63];
        out[o++] = i + 1 < n ? T[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < n ? T[v & 63] : '=';
    }
    out[o] = 0;
}

/* ------------------------------------------------------------------ buffers */
static int buf_add(unsigned char** b, size_t* len, size_t* cap, const void* d, size_t n)
{
    if (*len + n > *cap)
    {
        size_t nc = *cap ? *cap : 4096;
        while (nc < *len + n) nc *= 2;
        unsigned char* nb = (unsigned char*)realloc(*b, nc);
        if (!nb) return 0;
        *b = nb; *cap = nc;
    }
    memcpy(*b + *len, d, n); *len += n;
    return 1;
}
static size_t pending(Conn* c) { return c->outLen - c->outOff; }
static void send_raw(Conn* c, const void* d, size_t n)
{
    if (c->outOff > 0 && c->outOff == c->outLen) c->outOff = c->outLen = 0;
    buf_add(&c->out, &c->outLen, &c->outCap, d, n);
}
static void ws_send(Conn* c, int op, const unsigned char* d, size_t n)
{
    unsigned char h[10]; size_t hl;
    h[0] = (unsigned char)(0x80 | op);
    if (n < 126) { h[1] = (unsigned char)n; hl = 2; }
    else if (n < 65536) { h[1] = 126; h[2] = (unsigned char)(n >> 8); h[3] = (unsigned char)n; hl = 4; }
    else { h[1] = 127; for (int i = 0; i < 8; i++) h[2 + i] = (unsigned char)((uint64_t)n >> (56 - 8 * i)); hl = 10; }
    send_raw(c, h, hl); if (n) send_raw(c, d, n);
}
/* game packets are unreliable anyway: drop them for a peer that cannot keep up instead of buffering forever */
static void ws_send_data(Conn* c, char type, int peer, const unsigned char* d, size_t n)
{
    if (!c->used || !c->ws || pending(c) > (1u << 20)) return;
    unsigned char tmp[3 + 65536];
    if (n > 65536) return;
    tmp[0] = (unsigned char)type; tmp[1] = (unsigned char)(peer & 255); tmp[2] = (unsigned char)(peer >> 8);
    if (n) memcpy(tmp + 3, d, n);
    ws_send(c, 2, tmp, n + 3);
}

/* ------------------------------------------------------------------ rooms */
static Room* room_by_id(int id) { for (int i = 0; i < MAX_ROOMS; i++) if (R[i].used && R[i].id == id) return &R[i]; return NULL; }
static void clean_info(char* dst, const unsigned char* src, size_t n, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < cap; i++) { unsigned char ch = src[i]; if (ch < 32 || ch == '"' || ch == '\\') ch = ' '; dst[o++] = (char)ch; }
    dst[o] = 0;
}
/* field k of "name|mode|map|players|inMatch|quick|max" (or -1) */
static int info_field(const char* info, int k)
{
    const char* p = info;
    for (int i = 0; i < k; i++) { p = strchr(p, '|'); if (!p) return -1; p++; }
    if (!*p || *p == '|') return -1;
    return atoi(p);
}
static int room_clients(int slot)
{
    int n = 0;
    for (int i = 0; i < MAX_CONN; i++) if (C[i].used && C[i].role == 2 && C[i].room == slot) n++;
    return n;
}
static void join_room(int ci, Room* r);
static void room_close(int slot)
{
    Room* r = &R[slot];
    if (!r->used) return;
    for (int i = 0; i < MAX_CONN; i++)
        if (C[i].used && C[i].role == 2 && C[i].room == slot)
        {
            ws_send_data(&C[i], 'x', 0, NULL, 0);
            C[i].role = 0; C[i].closeAfterFlush = 1;
        }
    logf_("Room %d closed", r->id);
    r->used = 0;
}

static void conn_close(int ci)
{
    Conn* c = &C[ci];
    if (!c->used) return;
    if (c->role == 1) { for (int i = 0; i < MAX_ROOMS; i++) if (R[i].used && R[i].host == ci) room_close(i); }
    else if (c->role == 2 && R[c->room].used)
    {
        Conn* h = &C[R[c->room].host];
        ws_send_data(h, 'x', c->peer, NULL, 0);
        logf_("%s left room %d", c->ip, R[c->room].id);
    }
    CLOSESOCK(c->s);
    free(c->in); free(c->out); free(c->frag);
    memset(c, 0, sizeof *c);
}

static void relay_msg(int ci, const unsigned char* d, size_t n)
{
    Conn* c = &C[ci];
    if (n < 1) return;
    switch (d[0])
    {
    case 'H':
    {
        if (c->role) return;
        int slot = -1;
        for (int i = 0; i < MAX_ROOMS; i++) if (!R[i].used) { slot = i; break; }
        if (slot < 0) return;
        Room* r = &R[slot];
        memset(r, 0, sizeof *r);
        r->used = 1; r->id = nextRoomId++; if (nextRoomId > 60000) nextRoomId = 1;
        r->host = ci; r->nextPeer = 1;
        clean_info(r->info, d + 1, n - 1, sizeof r->info);
        c->role = 1; c->room = slot;
        unsigned char rep[3] = {'h', (unsigned char)(r->id & 255), (unsigned char)(r->id >> 8)};
        ws_send(c, 2, rep, 3);
        char nm[64]; snprintf(nm, sizeof nm, "%s", r->info); char* bar = strchr(nm, '|'); if (bar) *bar = 0;
        logf_("%s created room %d (host: %s)", c->ip, r->id, nm);
        break;
    }
    case 'U':
        if (c->role == 1 && R[c->room].used) clean_info(R[c->room].info, d + 1, n - 1, sizeof R[c->room].info);
        break;
    case 'J':
    {
        if (c->role || n < 3) return;
        int id = d[1] | d[2] << 8;
        Room* r = room_by_id(id);
        if (!r || room_clients((int)(r - R)) >= 15)
        {
            unsigned char rep[4] = {'j', 0, 0, 0};
            ws_send(c, 2, rep, 4);
            return;
        }
        join_room(ci, r);
        break;
    }
    case 'Q':
    {
        /* quick match: the open quick room with the most players (same mode if asked) */
        if (c->role) return;
        int want = n > 1 ? atoi((const char*)d + 1) : -1;
        if (n > 1 && (d[1] < '0' || d[1] > '9')) want = -1;
        int best = -1, bestPl = -1;
        for (int i = 0; i < MAX_ROOMS; i++)
        {
            if (!R[i].used || info_field(R[i].info, 5) != 1 || info_field(R[i].info, 4) != 0) continue;
            int pl = info_field(R[i].info, 3), mx = info_field(R[i].info, 6);
            if (mx <= 0) mx = 8;
            if (pl < 1) pl = 1;
            if (pl >= mx || room_clients(i) + 1 >= mx) continue;
            if (want >= 0 && info_field(R[i].info, 1) != want) continue;
            if (pl > bestPl) { bestPl = pl; best = i; }
        }
        if (best >= 0) { logf_("%s quick match -> room %d", c->ip, R[best].id); join_room(ci, &R[best]); }
        else { unsigned char rep[1] = {'n'}; ws_send(c, 2, rep, 1); logf_("%s quick match: no open room, hosting", c->ip); }
        break;
    }
    case 'D':
    {
        if (n < 3) return;
        int peer = d[1] | d[2] << 8;
        if (c->role == 1)
        {
            for (int i = 0; i < MAX_CONN; i++)
                if (C[i].used && C[i].role == 2 && C[i].room == c->room && C[i].peer == peer) { ws_send_data(&C[i], 'd', 0, d + 3, n - 3); break; }
        }
        else if (c->role == 2 && R[c->room].used)
            ws_send_data(&C[R[c->room].host], 'd', c->peer, d + 3, n - 3);
        break;
    }
    }
}


static void join_room(int ci, Room* r)
{
    Conn* c = &C[ci];
    c->role = 2; c->room = (int)(r - R); c->peer = r->nextPeer++;
    if (r->nextPeer > 60000) r->nextPeer = 1;
    unsigned char rep[4] = {'j', 1, (unsigned char)(c->peer & 255), (unsigned char)(c->peer >> 8)};
    ws_send(c, 2, rep, 4);
    ws_send_data(&C[r->host], 'c', c->peer, NULL, 0);
    logf_("%s joined room %d", c->ip, r->id);
}

/* ------------------------------------------------------------------ SHA-256 (password hashing) */
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
#define ROR(v, b) (((v) >> (b)) | ((v) << (32 - (b))))
static void sha256_block(uint32_t h[8], const unsigned char* p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++)
    {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++)
    {
        uint32_t S1 = ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25), ch = (e & f) ^ (~e & g), t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22), mj = (a & b) ^ (a & c) ^ (b & c), t2 = S0 + mj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}
static void sha256(const unsigned char* data, size_t len, unsigned char out[32])
{
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    size_t total = len;
    while (len >= 64) { sha256_block(h, data); data += 64; len -= 64; }
    unsigned char tail[128]; memset(tail, 0, sizeof tail);
    memcpy(tail, data, len); tail[len] = 0x80;
    size_t tl = len + 1 + 8 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)total * 8;
    for (int i = 0; i < 8; i++) tail[tl - 1 - i] = (unsigned char)(bits >> (i * 8));
    sha256_block(h, tail); if (tl == 128) sha256_block(h, tail + 64);
    for (int i = 0; i < 8; i++) { out[i * 4] = h[i] >> 24; out[i * 4 + 1] = h[i] >> 16; out[i * 4 + 2] = h[i] >> 8; out[i * 4 + 3] = h[i]; }
}
static void to_hex(const unsigned char* p, int n, char* out) { static const char* H = "0123456789abcdef"; for (int i = 0; i < n; i++) { out[i * 2] = H[p[i] >> 4]; out[i * 2 + 1] = H[p[i] & 15]; } out[n * 2] = 0; }
static void random_bytes(unsigned char* p, int n)
{
#ifdef _WIN32
    for (int i = 0; i < n; i++) { unsigned int v = 0; if (rand_s(&v) != 0) v = (unsigned)rand() ^ (unsigned)time(NULL) * 2654435761u; p[i] = (unsigned char)v; }
#else
    FILE* f = fopen("/dev/urandom", "rb");
    size_t got = f ? fread(p, 1, (size_t)n, f) : 0;
    if (f) fclose(f);
    for (size_t i = got; i < (size_t)n; i++) p[i] = (unsigned char)(rand() ^ (int)time(NULL));
#endif
}
static void hash_password(const char* salt, const char* pass, char out[65])
{
    unsigned char h[32]; char buf[256];
    snprintf(buf, sizeof buf, "%s:%s:volterstrike", salt, pass);
    sha256((const unsigned char*)buf, strlen(buf), h);
    for (int i = 0; i < 4000; i++)
    {
        unsigned char tmp[32 + 64]; size_t sl = strlen(salt); if (sl > 64) sl = 64;
        memcpy(tmp, h, 32); memcpy(tmp + 32, salt, sl);
        sha256(tmp, 32 + sl, h);
    }
    to_hex(h, 32, out);
}

/* ------------------------------------------------------------------ JSON helpers (flat objects) */
static const char* jfind(const char* js, const char* key)
{
    char pat[64]; snprintf(pat, sizeof pat, "\"%s\"", key);
    const char* p = js;
    while ((p = strstr(p, pat)) != NULL)
    {
        const char* q = p + strlen(pat);
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        if (*q == ':') { q++; while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++; return q; }
        p++;
    }
    return NULL;
}
static int jstr(const char* js, const char* key, char* out, int cap)
{
    const char* q = jfind(js, key);
    out[0] = 0;
    if (!q || *q != '"') return 0;
    q++; int o = 0;
    while (*q && *q != '"' && o < cap - 1)
    {
        if (*q == '\\' && q[1])
        {
            q++;
            if (*q == 'n') out[o++] = ' ';
            else if (*q == 'u' && q[1] && q[2] && q[3] && q[4])
            {
                unsigned v = (unsigned)strtoul((char[]){q[1], q[2], q[3], q[4], 0}, NULL, 16); q += 4;
                if (v < 0x80) out[o++] = (char)v;
                else if (v < 0x800 && o < cap - 2) { out[o++] = (char)(0xC0 | (v >> 6)); out[o++] = (char)(0x80 | (v & 63)); }
                else if (o < cap - 3) { out[o++] = (char)(0xE0 | (v >> 12)); out[o++] = (char)(0x80 | ((v >> 6) & 63)); out[o++] = (char)(0x80 | (v & 63)); }
            }
            else out[o++] = *q;
            q++;
        }
        else out[o++] = *q++;
    }
    out[o] = 0;
    return 1;
}
static int jnum(const char* js, const char* key, long* out)
{
    const char* q = jfind(js, key);
    if (!q) return 0;
    if (*q == '"') q++;
    if (!(*q == '-' || (*q >= '0' && *q <= '9'))) return 0;
    *out = strtol(q, NULL, 10);
    return 1;
}

/* ------------------------------------------------------------------ accounts */
#define MAX_ACC 4096
#define MAX_FRIENDS 64
#define MAX_SESS 8192
typedef struct {
    int used;
    char id[20], name[20], salt[24], hash[65];
    int elo, verified, icon, skin, wins, matches;
    long long created;
    char friends[MAX_FRIENDS][20]; int nFriends;
    time_t lastSeen;
} Account;
typedef struct { char token[40]; int acc; } Session;
static Account* ACC;
static int nAcc;
static Session SESS[MAX_SESS];
static int nSess;

static int ci_eq(const char* a, const char* b)
{
    for (; *a && *b; a++, b++) if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return 0;
    return *a == *b;
}
static int is_admin(const Account* a) { return ci_eq(a->name, "VERZET") || ci_eq(a->name, "ITZ_SOLV1X"); }
static int acc_by_id(const char* id) { for (int i = 0; i < nAcc; i++) if (ACC[i].used && !strcmp(ACC[i].id, id)) return i; return -1; }
static int acc_by_name(const char* n) { for (int i = 0; i < nAcc; i++) if (ACC[i].used && ci_eq(ACC[i].name, n)) return i; return -1; }

static void acc_save(void)
{
    char path[4200], tmp[4210];
    snprintf(path, sizeof path, "%saccounts.txt", g_data[0] ? g_data : g_dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE* f = fopen(tmp, "w");
    if (!f) { logf_("WARNING: cannot write %s", path); return; }
    fprintf(f, "# Volter Strike accounts - do not edit while the server runs\n");
    for (int i = 0; i < nAcc; i++)
    {
        Account* a = &ACC[i];
        if (!a->used) continue;
        fprintf(f, "A\t%s\t%s\t%s\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%lld\t", a->id, a->name, a->salt, a->hash, a->elo, a->verified, a->icon, a->skin, a->wins, a->matches, a->created);
        for (int k = 0; k < a->nFriends; k++) fprintf(f, "%s%s", k ? "," : "", a->friends[k]);
        fprintf(f, "\n");
    }
    for (int i = 0; i < nSess; i++) if (SESS[i].acc >= 0 && ACC[SESS[i].acc].used) fprintf(f, "S\t%s\t%s\n", SESS[i].token, ACC[SESS[i].acc].id);
    fclose(f);
    remove(path);
    if (rename(tmp, path) != 0) logf_("WARNING: cannot replace %s", path);
}
static void acc_load(void)
{
    ACC = (Account*)calloc(MAX_ACC, sizeof(Account));
    char path[4200]; snprintf(path, sizeof path, "%saccounts.txt", g_data[0] ? g_data : g_dir);
    FILE* f = fopen(path, "r");
    if (!f) return;
    static char line[8192];
    while (fgets(line, sizeof line, f))
    {
        size_t L = strlen(line); while (L && (line[L - 1] == '\n' || line[L - 1] == '\r')) line[--L] = 0;
        char* fld[16]; int nf = 0; char* p = line;
        fld[nf++] = p;
        for (; *p && nf < 16; p++) if (*p == '\t') { *p = 0; fld[nf++] = p + 1; }
        if (!strcmp(fld[0], "A") && nf >= 12 && nAcc < MAX_ACC)
        {
            Account* a = &ACC[nAcc++]; memset(a, 0, sizeof *a);
            a->used = 1;
            snprintf(a->id, sizeof a->id, "%s", fld[1]); snprintf(a->name, sizeof a->name, "%s", fld[2]);
            snprintf(a->salt, sizeof a->salt, "%s", fld[3]); snprintf(a->hash, sizeof a->hash, "%s", fld[4]);
            a->elo = atoi(fld[5]); a->verified = atoi(fld[6]); a->icon = atoi(fld[7]); a->skin = atoi(fld[8]);
            a->wins = atoi(fld[9]); a->matches = atoi(fld[10]); a->created = atoll(fld[11]);
            if (nf >= 13 && fld[12][0])
            {
                char* q = fld[12];
                while (q && *q && a->nFriends < MAX_FRIENDS)
                {
                    char* c = strchr(q, ','); if (c) *c = 0;
                    if (*q) snprintf(a->friends[a->nFriends++], 20, "%s", q);
                    q = c ? c + 1 : NULL;
                }
            }
        }
        else if (!strcmp(fld[0], "S") && nf >= 3 && nSess < MAX_SESS)
        {
            int ai = acc_by_id(fld[2]);
            if (ai >= 0) { snprintf(SESS[nSess].token, sizeof SESS[nSess].token, "%s", fld[1]); SESS[nSess].acc = ai; nSess++; }
        }
    }
    fclose(f);
}
static int session_acc(const char* body)
{
    char tok[64];
    if (!jstr(body, "token", tok, sizeof tok) || !tok[0]) return -1;
    for (int i = 0; i < nSess; i++) if (SESS[i].acc >= 0 && !strcmp(SESS[i].token, tok)) { ACC[SESS[i].acc].lastSeen = time(NULL); return SESS[i].acc; }
    return -1;
}
static void new_session(int ai, char* tokOut)
{
    unsigned char r[16]; random_bytes(r, 16); to_hex(r, 16, tokOut);
    if (nSess >= MAX_SESS) { memmove(SESS, SESS + 1, sizeof(Session) * (MAX_SESS - 1)); nSess--; }
    snprintf(SESS[nSess].token, sizeof SESS[nSess].token, "%s", tokOut); SESS[nSess].acc = ai; nSess++;
}
static int valid_name(const char* n)
{
    size_t L = strlen(n);
    if (L < 3 || L > 16 || n[0] == ' ' || n[L - 1] == ' ') return 0;
    for (size_t i = 0; i < L; i++) { unsigned char c = (unsigned char)n[i]; if (c < 32 || c == '"' || c == '\\' || c == '|' || c == ',' || c == 127) return 0; }
    return 1;
}
static int valid_id(const char* n)
{
    size_t L = strlen(n);
    if (L < 1 || L > 16) return 0;
    for (size_t i = 0; i < L; i++) { unsigned char c = (unsigned char)n[i]; if (c <= 32 || c >= 127 || c == '"' || c == '\\' || c == '|' || c == ',') return 0; }
    return 1;
}
static int is_online(const Account* a) { return a->lastSeen && time(NULL) - a->lastSeen < 75; }
static int level_of(int elo) { static const int lim[9] = {800, 950, 1100, 1250, 1400, 1550, 1700, 1850, 2000}; int L = 1; for (int i = 0; i < 9; i++) if (elo > lim[i]) L = i + 2; return L; }
static size_t acc_json(char* o, size_t cap, const Account* a, int priv)
{
    return (size_t)snprintf(o, cap, "{\"id\":\"%s\",\"name\":\"%s\",\"elo\":%d,\"level\":%d,\"verified\":%d,\"icon\":%d,\"skin\":%d,\"wins\":%d,\"matches\":%d,\"online\":%d,\"admin\":%d}",
                            a->id, a->name, a->elo, level_of(a->elo), a->verified, a->icon, a->skin, a->wins, a->matches, is_online(a), priv ? is_admin(a) : 0);
}
#define G_OUTCAP 262144
static char g_out[G_OUTCAP];
static const char* fail(const char* msg) { snprintf(g_out, G_OUTCAP, "{\"ok\":0,\"error\":\"%s\"}", msg); return g_out; }
static const char* ok_account(int ai, const char* token)
{
    size_t o = (size_t)snprintf(g_out, G_OUTCAP, "{\"ok\":1,");
    if (token) o += (size_t)snprintf(g_out + o, G_OUTCAP - o, "\"token\":\"%s\",", token);
    o += (size_t)snprintf(g_out + o, G_OUTCAP - o, "\"account\":");
    o += acc_json(g_out + o, G_OUTCAP - o, &ACC[ai], 1);
    snprintf(g_out + o, G_OUTCAP - o, "}");
    return g_out;
}

static const char* api(const char* path, const char* body, const char* ip)
{
    long v;
    if (!strcmp(path, "/api/ping"))
    {
        int online = 0; for (int i = 0; i < nAcc; i++) if (ACC[i].used && is_online(&ACC[i])) online++;
        int rooms = 0, conns = 0;
        for (int i = 0; i < MAX_ROOMS; i++) if (R[i].used) rooms++;
        for (int i = 0; i < MAX_CONN; i++) if (C[i].used && C[i].ws) conns++;
        snprintf(g_out, G_OUTCAP, "{\"ok\":1,\"vs\":1,\"accounts\":%d,\"online\":%d,\"rooms\":%d,\"connected\":%d}", nAcc, online, rooms, conns);
        return g_out;
    }
    if (!strcmp(path, "/api/register"))
    {
        char name[64], pass[80];
        jstr(body, "name", name, sizeof name); jstr(body, "password", pass, sizeof pass);
        if (!valid_name(name)) return fail("NAME MUST BE 3-16 CHARACTERS");
        if (strlen(pass) < 4 || strlen(pass) > 40) return fail("PASSWORD MUST BE 4-40 CHARACTERS");
        if (acc_by_name(name) >= 0) return fail("THIS NAME IS ALREADY TAKEN");
        if (nAcc >= MAX_ACC) return fail("SERVER IS FULL");
        Account* a = &ACC[nAcc]; memset(a, 0, sizeof *a);
        /* random free ID between 100 and 100000 */
        for (int t = 0; t < 100000; t++)
        {
            unsigned char r[4]; random_bytes(r, 4);
            unsigned n = 100 + ((unsigned)r[0] | (unsigned)r[1] << 8 | (unsigned)r[2] << 16) % 99901u;
            char id[20]; snprintf(id, sizeof id, "%u", n);
            if (acc_by_id(id) < 0) { snprintf(a->id, sizeof a->id, "%s", id); break; }
        }
        if (!a->id[0]) return fail("NO FREE IDS LEFT");
        a->used = 1;
        snprintf(a->name, sizeof a->name, "%s", name);
        unsigned char sr[8]; random_bytes(sr, 8); to_hex(sr, 8, a->salt);
        hash_password(a->salt, pass, a->hash);
        a->elo = 650; a->created = (long long)time(NULL); a->lastSeen = time(NULL);
        if (jnum(body, "icon", &v)) a->icon = (int)(v < 0 ? 0 : v > 63 ? 63 : v);
        if (jnum(body, "skin", &v)) a->skin = (int)(v & 0xFFFF);
        int ai = nAcc++;
        char tok[40]; new_session(ai, tok);
        acc_save();
        logf_("New online account: %s (ID %s) from %s", a->name, a->id, ip);
        return ok_account(ai, tok);
    }
    if (!strcmp(path, "/api/login"))
    {
        char login[64], pass[80];
        jstr(body, "login", login, sizeof login); jstr(body, "password", pass, sizeof pass);
        int ai = acc_by_name(login); if (ai < 0) ai = acc_by_id(login);
        if (ai < 0) return fail("ACCOUNT NOT FOUND");
        char h[65]; hash_password(ACC[ai].salt, pass, h);
        if (strcmp(h, ACC[ai].hash)) return fail("WRONG PASSWORD");
        char tok[40]; new_session(ai, tok);
        ACC[ai].lastSeen = time(NULL);
        acc_save();
        logf_("%s logged in from %s", ACC[ai].name, ip);
        return ok_account(ai, tok);
    }
    int me = session_acc(body);
    if (me < 0) return fail("NOT LOGGED IN");
    Account* A0 = &ACC[me];
    if (!strcmp(path, "/api/me")) return ok_account(me, NULL);
    if (!strcmp(path, "/api/logout"))
    {
        char tok[64]; jstr(body, "token", tok, sizeof tok);
        for (int i = 0; i < nSess; i++) if (!strcmp(SESS[i].token, tok)) SESS[i].acc = -1;
        acc_save();
        snprintf(g_out, G_OUTCAP, "{\"ok\":1}"); return g_out;
    }
    if (!strcmp(path, "/api/update"))
    {
        int changed = 0;
        if (jnum(body, "icon", &v)) { A0->icon = (int)(v < 0 ? 0 : v > 63 ? 63 : v); changed = 1; }
        if (jnum(body, "skin", &v)) { A0->skin = (int)(v & 0xFFFF); changed = 1; }
        if (jnum(body, "elo_delta", &v)) { if (v > 1500) v = 1500; if (v < -1500) v = -1500; A0->elo += (int)v; if (A0->elo < 1) A0->elo = 1; changed = 1; }
        if (jnum(body, "wins", &v) && v > 0 && v < 10) { A0->wins += (int)v; changed = 1; }
        if (jnum(body, "matches", &v) && v > 0 && v < 10) { A0->matches += (int)v; changed = 1; }
        if (changed) acc_save();
        return ok_account(me, NULL);
    }
    if (!strcmp(path, "/api/friends"))
    {
        size_t o = (size_t)snprintf(g_out, G_OUTCAP, "{\"ok\":1,\"friends\":[");
        int first = 1;
        for (int k = 0; k < A0->nFriends; k++)
        {
            int fi = acc_by_id(A0->friends[k]);
            if (fi < 0) continue;
            o += (size_t)snprintf(g_out + o, G_OUTCAP - o, "%s", first ? "" : ",");
            o += acc_json(g_out + o, G_OUTCAP - o, &ACC[fi], 0);
            first = 0;
        }
        snprintf(g_out + o, G_OUTCAP - o, "]}");
        return g_out;
    }
    if (!strcmp(path, "/api/friend_add") || !strcmp(path, "/api/friend_remove") || !strcmp(path, "/api/user"))
    {
        char id[64]; jstr(body, "id", id, sizeof id);
        int ti = acc_by_id(id);
        if (ti < 0) { int byName = acc_by_name(id); ti = byName; }
        if (!strcmp(path, "/api/user"))
        {
            if (ti < 0) return fail("NO PLAYER WITH THIS ID");
            size_t o = (size_t)snprintf(g_out, G_OUTCAP, "{\"ok\":1,\"user\":");
            o += acc_json(g_out + o, G_OUTCAP - o, &ACC[ti], 0);
            snprintf(g_out + o, G_OUTCAP - o, "}");
            return g_out;
        }
        if (!strcmp(path, "/api/friend_add"))
        {
            if (ti < 0) return fail("NO PLAYER WITH THIS ID");
            if (ti == me) return fail("THAT IS YOUR OWN ID");
            for (int k = 0; k < A0->nFriends; k++) if (!strcmp(A0->friends[k], ACC[ti].id)) return fail("ALREADY IN YOUR FRIEND LIST");
            if (A0->nFriends >= MAX_FRIENDS) return fail("FRIEND LIST IS FULL (64)");
            snprintf(A0->friends[A0->nFriends++], 20, "%s", ACC[ti].id);
            acc_save();
            logf_("%s added %s as a friend", A0->name, ACC[ti].name);
            snprintf(g_out, G_OUTCAP, "{\"ok\":1}"); return g_out;
        }
        for (int k = 0; k < A0->nFriends; k++)
            if (!strcmp(A0->friends[k], id) || (ti >= 0 && !strcmp(A0->friends[k], ACC[ti].id)))
            {
                memmove(A0->friends[k], A0->friends[k + 1], (size_t)(A0->nFriends - k - 1) * 20);
                A0->nFriends--; acc_save();
                snprintf(g_out, G_OUTCAP, "{\"ok\":1}"); return g_out;
            }
        return fail("NOT IN YOUR FRIEND LIST");
    }
    if (!strcmp(path, "/api/admin"))
    {
        char phrase[64], action[24], target[64];
        jstr(body, "phrase", phrase, sizeof phrase); jstr(body, "action", action, sizeof action); jstr(body, "target", target, sizeof target);
        if (!is_admin(A0) || strcmp(phrase, "V3RZ3TS0LV1X")) { logf_("Refused admin request from %s (%s)", A0->name, ip); return fail("ACCESS DENIED"); }
        int ti = acc_by_id(target);
        if (ti < 0) return fail("NO PLAYER WITH THIS ID");
        Account* T = &ACC[ti];
        if (!strcmp(action, "setid"))
        {
            char nid[64]; jstr(body, "value", nid, sizeof nid);
            if (!valid_id(nid)) return fail("ID: 1-16 LETTERS, DIGITS OR SYMBOLS, NO SPACES");
            if (acc_by_id(nid) >= 0) return fail("THIS ID IS ALREADY USED");
            char old[20]; snprintf(old, sizeof old, "%s", T->id);
            snprintf(T->id, sizeof T->id, "%s", nid);
            for (int i = 0; i < nAcc; i++) for (int k = 0; k < ACC[i].nFriends; k++) if (!strcmp(ACC[i].friends[k], old)) snprintf(ACC[i].friends[k], 20, "%s", nid);
            logf_("ADMIN %s changed ID %s -> %s (%s)", A0->name, old, nid, T->name);
        }
        else if (!strcmp(action, "verify"))
        {
            T->verified = jnum(body, "value", &v) ? (v != 0) : 1;
            logf_("ADMIN %s %s the verified badge of %s", A0->name, T->verified ? "gave" : "removed", T->name);
        }
        else if (!strcmp(action, "elo"))
        {
            if (!jnum(body, "value", &v) || v < -100000 || v > 100000) return fail("TYPE AN AMOUNT OF ELO");
            T->elo += (int)v; if (T->elo < 1) T->elo = 1; if (T->elo > 100000) T->elo = 100000;
            logf_("ADMIN %s gave %ld ELO to %s (now %d)", A0->name, v, T->name, T->elo);
        }
        else return fail("UNKNOWN ACTION");
        acc_save();
        size_t o = (size_t)snprintf(g_out, G_OUTCAP, "{\"ok\":1,\"user\":");
        o += acc_json(g_out + o, G_OUTCAP - o, T, 0);
        snprintf(g_out + o, G_OUTCAP - o, "}");
        return g_out;
    }
    return fail("UNKNOWN REQUEST");
}

/* ------------------------------------------------------------------ HTTP */
static int ci_prefix(const char* s, const char* p) { while (*p) { if (tolower((unsigned char)*s) != tolower((unsigned char)*p)) return 0; s++; p++; } return 1; }
static int header_value(const char* req, const char* name, char* out, size_t cap)
{
    const char* p = strstr(req, "\r\n");
    while (p && p[2] != '\r')
    {
        p += 2;
        if (ci_prefix(p, name) && p[strlen(name)] == ':')
        {
            const char* v = p + strlen(name) + 1;
            while (*v == ' ' || *v == '\t') v++;
            size_t o = 0;
            while (*v && *v != '\r' && o + 1 < cap) out[o++] = *v++;
            out[o] = 0;
            return 1;
        }
        p = strstr(p, "\r\n");
    }
    return 0;
}
static int ci_contains(const char* hay, const char* needle)
{
    for (; *hay; hay++) if (ci_prefix(hay, needle)) return 1;
    return 0;
}
static void http_reply(Conn* c, const char* status, const char* type, const void* body, size_t n)
{
    char h[512];
    int hl = snprintf(h, sizeof h, "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\nCache-Control: no-cache, no-store\r\n"
                      "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET, POST, OPTIONS\r\nAccess-Control-Allow-Headers: Content-Type\r\n"
                      "Connection: close\r\n\r\n", status, type, (unsigned long)n);
    send_raw(c, h, (size_t)hl);
    if (n) send_raw(c, body, n);
    c->closeAfterFlush = 1;
}
static void serve_game(Conn* c, int headOnly)
{
    char path[4200]; snprintf(path, sizeof path, "%s%s", g_dir, GAME_FILE);
    FILE* f = fopen(path, "rb");
    if (!f) { snprintf(path, sizeof path, "%sServer/%s", g_dir, GAME_FILE); f = fopen(path, "rb"); }
    if (!f)
    {
        const char* msg = "<h1>VolterStrike.html not found</h1><p>Put VolterStrike.html in the same folder as the server.</p>";
        http_reply(c, "404 Not Found", "text/html; charset=utf-8", msg, strlen(msg));
        return;
    }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char* b = (char*)malloc((size_t)n + 1);
    size_t got = b ? fread(b, 1, (size_t)n, f) : 0;
    fclose(f);
    if (headOnly) { char h[256]; int hl = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n", (unsigned long)got); send_raw(c, h, (size_t)hl); c->closeAfterFlush = 1; }
    else http_reply(c, "200 OK", "text/html; charset=utf-8", b, got);
    free(b);
    if (!headOnly) logf_("%s opened the game", c->ip);
}
/* a ready file next to the server (the Yandex Games zip made by make_yandex.py) */
static void serve_file(Conn* c, const char* name, const char* type)
{
    char path[4200]; snprintf(path, sizeof path, "%s%s", g_dir, name);
    FILE* f = fopen(path, "rb");
    if (!f) { http_reply(c, "404 Not Found", "text/plain", "404", 3); return; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char* b = (char*)malloc((size_t)n + 1);
    size_t got = b ? fread(b, 1, (size_t)n, f) : 0;
    fclose(f);
    http_reply(c, "200 OK", type, b, got);
    free(b);
    logf_("%s downloaded %s", c->ip, name);
}
static void serve_rooms(Conn* c)
{
    char* j = (char*)malloc(65536); size_t o = 0;
    o += (size_t)snprintf(j + o, 65536 - o, "{\"vs\":1,\"port\":%d,\"ips\":[", g_port);
    for (int i = 0; i < g_ipCount; i++) o += (size_t)snprintf(j + o, 65536 - o, "%s\"%s\"", i ? "," : "", g_ips[i]);
    o += (size_t)snprintf(j + o, 65536 - o, "],\"rooms\":[");
    int first = 1;
    for (int i = 0; i < MAX_ROOMS; i++)
        if (R[i].used)
        {
            o += (size_t)snprintf(j + o, 65536 - o, "%s{\"id\":%d,\"info\":\"%s\"}", first ? "" : ",", R[i].id, R[i].info);
            first = 0;
        }
    int conns = 0;
    for (int i = 0; i < MAX_CONN; i++) if (C[i].used && C[i].ws) conns++;
    o += (size_t)snprintf(j + o, 65536 - o, "],\"connected\":%d}", conns);
    http_reply(c, "200 OK", "application/json", j, o);
    free(j);
}
static void handle_http(int ci)
{
    Conn* c = &C[ci];
    unsigned char* end = NULL;
    for (size_t i = 3; i < c->inLen; i++) if (c->in[i - 3] == '\r' && c->in[i - 2] == '\n' && c->in[i - 1] == '\r' && c->in[i] == '\n') { end = c->in + i + 1; break; }
    if (!end) { if (c->inLen > 16384) conn_close(ci); return; }
    size_t hlen = (size_t)(end - c->in);
    char* req = (char*)malloc(hlen + 1); memcpy(req, c->in, hlen); req[hlen] = 0;
    char clen[32]; size_t blen = 0;
    if (header_value(req, "Content-Length", clen, sizeof clen)) blen = (size_t)strtoul(clen, NULL, 10);
    if (blen > 65536) { free(req); conn_close(ci); return; }
    if (c->inLen < hlen + blen) { free(req); return; }      /* wait for the whole body */
    char* body = (char*)malloc(blen + 1); memcpy(body, c->in + hlen, blen); body[blen] = 0;
    memmove(c->in, c->in + hlen + blen, c->inLen - hlen - blen); c->inLen -= hlen + blen;
    char method[16] = {0}, path[512] = {0};
    sscanf(req, "%15s %511s", method, path);
    char* q = strchr(path, '?'); if (q) *q = 0;
    char up[64], key[128];
    if (!strcmp(path, "/ws") && header_value(req, "Upgrade", up, sizeof up) && ci_contains(up, "websocket") && header_value(req, "Sec-WebSocket-Key", key, sizeof key))
    {
        char cat[256]; snprintf(cat, sizeof cat, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
        unsigned char dg[20]; sha1((const unsigned char*)cat, strlen(cat), dg);
        char acc[64]; base64(dg, 20, acc);
        char h[256];
        int hl = snprintf(h, sizeof h, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", acc);
        send_raw(c, h, (size_t)hl);
        c->ws = 1;
    }
    else if (!strcmp(method, "OPTIONS")) http_reply(c, "204 No Content", "text/plain", NULL, 0);
    else if (!strncmp(path, "/api/", 5))
    {
        const char* r = api(path, body, c->ip);
        http_reply(c, "200 OK", "application/json", r, strlen(r));
    }
    else if (!strcmp(path, "/rooms")) serve_rooms(c);
    else if (strcmp(method, "GET") && strcmp(method, "HEAD")) http_reply(c, "405 Method Not Allowed", "text/plain", "405", 3);
    else if (!strcmp(path, "/") || !strcmp(path, "/index.html") || !strcmp(path, "/" GAME_FILE)) serve_game(c, !strcmp(method, "HEAD"));
    else if (!strcmp(path, "/rooms")) serve_rooms(c);
    else if (!strcmp(path, "/favicon.ico")) http_reply(c, "204 No Content", "image/x-icon", NULL, 0);
    else if (!strcmp(path, "/VolterStrike_Yandex.zip")) serve_file(c, "VolterStrike_Yandex.zip", "application/zip");
    else http_reply(c, "404 Not Found", "text/plain", "404", 3);
    free(req); free(body);
}

/* ------------------------------------------------------------------ WebSocket frames */
static void handle_ws(int ci)
{
    for (;;)
    {
        Conn* c = &C[ci];
        if (!c->used || c->inLen < 2) return;
        unsigned char* p = c->in;
        int fin = p[0] & 0x80, op = p[0] & 0x0F, masked = p[1] & 0x80;
        uint64_t len = p[1] & 0x7F; size_t hl = 2;
        if (len == 126) { if (c->inLen < 4) return; len = (uint64_t)p[2] << 8 | p[3]; hl = 4; }
        else if (len == 127) { if (c->inLen < 10) return; len = 0; for (int i = 0; i < 8; i++) len = len << 8 | p[2 + i]; hl = 10; }
        if (!masked || len > (1u << 20)) { conn_close(ci); return; }
        if (c->inLen < hl + 4 + len) { if (c->inLen > (2u << 20)) conn_close(ci); return; }
        unsigned char* mk = p + hl; unsigned char* d = p + hl + 4;
        for (uint64_t i = 0; i < len; i++) d[i] ^= mk[i & 3];
        size_t total = hl + 4 + (size_t)len;
        if (op == 0x8) { ws_send(c, 0x8, NULL, 0); c->closeAfterFlush = 1; c->inLen = 0; return; }
        else if (op == 0x9) ws_send(c, 0xA, d, (size_t)len);
        else if (op == 0x1 || op == 0x2 || op == 0x0)
        {
            if (op != 0 && fin) relay_msg(ci, d, (size_t)len);
            else
            {
                if (op != 0) { c->fragLen = 0; c->fragOp = op; }
                if (c->fragLen + len > (1u << 20)) { conn_close(ci); return; }
                buf_add(&c->frag, &c->fragLen, &c->fragCap, d, (size_t)len);
                if (fin) { relay_msg(ci, c->frag, c->fragLen); c->fragLen = 0; }
            }
        }
        c = &C[ci];
        if (!c->used) return;
        memmove(c->in, c->in + total, c->inLen - total); c->inLen -= total;
    }
}

/* ------------------------------------------------------------------ network setup */
static void set_nonblock(SOCKET s)
{
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
    int one = 1; setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof one);
}
static void find_ips(void)
{
    g_ipCount = 0;
#ifdef _WIN32
    char hn[256];
    if (gethostname(hn, sizeof hn) == 0)
    {
        struct addrinfo hints, *res = NULL, *a;
        memset(&hints, 0, sizeof hints); hints.ai_family = AF_INET;
        if (getaddrinfo(hn, NULL, &hints, &res) == 0)
        {
            for (a = res; a && g_ipCount < 8; a = a->ai_next)
            {
                struct sockaddr_in* sa = (struct sockaddr_in*)a->ai_addr;
                const char* s = inet_ntoa(sa->sin_addr);
                if (strncmp(s, "127.", 4) && strncmp(s, "169.254.", 8)) snprintf(g_ips[g_ipCount++], 48, "%s", s);
            }
            freeaddrinfo(res);
        }
    }
#else
    struct ifaddrs *ifa = NULL, *i;
    if (getifaddrs(&ifa) == 0)
    {
        for (i = ifa; i && g_ipCount < 8; i = i->ifa_next)
        {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET || (i->ifa_flags & IFF_LOOPBACK)) continue;
            const char* s = inet_ntoa(((struct sockaddr_in*)i->ifa_addr)->sin_addr);
            if (strncmp(s, "169.254.", 8)) snprintf(g_ips[g_ipCount++], 48, "%s", s);
        }
        freeifaddrs(ifa);
    }
#endif
    /* home / office networks first (192.168.x, 10.x, 172.16-31.x), virtual adapters last */
    for (int i = 0; i < g_ipCount; i++)
        for (int j = i + 1; j < g_ipCount; j++)
        {
            int ri = !strncmp(g_ips[i], "192.168.", 8) ? 0 : !strncmp(g_ips[i], "10.", 3) ? 1 : !strncmp(g_ips[i], "172.", 4) ? 2 : 3;
            int rj = !strncmp(g_ips[j], "192.168.", 8) ? 0 : !strncmp(g_ips[j], "10.", 3) ? 1 : !strncmp(g_ips[j], "172.", 4) ? 2 : 3;
            if (rj < ri) { char t[48]; memcpy(t, g_ips[i], 48); memcpy(g_ips[i], g_ips[j], 48); memcpy(g_ips[j], t, 48); }
        }
}
static void exe_dir(const char* argv0)
{
    g_dir[0] = 0;
#ifdef _WIN32
    (void)argv0;
    GetModuleFileNameA(NULL, g_dir, sizeof g_dir - 1);
    char* s = strrchr(g_dir, '\\'); if (s) s[1] = 0; else g_dir[0] = 0;
#else
    char tmp[PATH_MAX];
    if (realpath(argv0, tmp)) snprintf(g_dir, sizeof g_dir, "%s", tmp);
    else snprintf(g_dir, sizeof g_dir, "%s", argv0);
    char* s = strrchr(g_dir, '/'); if (s) s[1] = 0; else snprintf(g_dir, sizeof g_dir, "./");
#endif
}
#ifndef VS_EMBED
static void open_browser(const char* url)
{
#ifdef _WIN32
    ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
#elif defined(__APPLE__)
    char cmd[300]; snprintf(cmd, sizeof cmd, "open '%s' >/dev/null 2>&1 &", url); if (system(cmd)) {}
#else
    if (getenv("DISPLAY") || getenv("WAYLAND_DISPLAY")) { char cmd[300]; snprintf(cmd, sizeof cmd, "xdg-open '%s' >/dev/null 2>&1 &", url); if (system(cmd)) {} }
#endif
}
static void wait_key(void)
{
#ifdef _WIN32
    printf("\nPress Enter to close this window..."); fflush(stdout); getchar();
#endif
}
#endif

static SOCKET g_ls = INVALID_SOCKET;
/* listen on g_port (or the next free port of 20); 0 = failed */
static int server_listen(void)
{
    int port = g_port;
    for (int tries = 0; tries < 20; tries++, port++)
    {
        g_ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (g_ls == INVALID_SOCKET) break;
#ifndef _WIN32
        int one = 1; setsockopt(g_ls, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof one);
#endif
        struct sockaddr_in a; memset(&a, 0, sizeof a);
        a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons((uint16_t)port);
        if (bind(g_ls, (struct sockaddr*)&a, sizeof a) == 0 && listen(g_ls, 64) == 0) break;
        CLOSESOCK(g_ls); g_ls = INVALID_SOCKET;
    }
    if (g_ls == INVALID_SOCKET) return 0;
    g_port = port;
    set_nonblock(g_ls);
    return 1;
}

/* one pass of the network loop: accept, read, relay, write */
static void server_step(int timeoutMs)
{
    fd_set rd, wr; FD_ZERO(&rd); FD_ZERO(&wr);
    FD_SET(g_ls, &rd);
    SOCKET maxs = g_ls;
    for (int i = 0; i < MAX_CONN; i++)
        if (C[i].used)
        {
            FD_SET(C[i].s, &rd);
            if (pending(&C[i])) FD_SET(C[i].s, &wr);
            if (C[i].s > maxs) maxs = C[i].s;
        }
    struct timeval tv = {0, timeoutMs * 1000};
    int r = select((int)maxs + 1, &rd, &wr, NULL, &tv);
    if (r < 0) return;
    time_t now = time(NULL);
    if (FD_ISSET(g_ls, &rd))
    {
        for (;;)
        {
            struct sockaddr_in a; socklen_t al = sizeof a;
            SOCKET s = accept(g_ls, (struct sockaddr*)&a, &al);
            if (s == INVALID_SOCKET) break;
            int slot = -1;
            for (int i = 0; i < MAX_CONN; i++) if (!C[i].used) { slot = i; break; }
            if (slot < 0) { CLOSESOCK(s); continue; }
            set_nonblock(s);
            Conn* c = &C[slot]; memset(c, 0, sizeof *c);
            c->used = 1; c->s = s; c->opened = c->lastActive = now;
            snprintf(c->ip, sizeof c->ip, "%s", inet_ntoa(a.sin_addr));
            if (!strcmp(c->ip, "127.0.0.1")) snprintf(c->ip, sizeof c->ip, "this PC");
        }
    }
    for (int i = 0; i < MAX_CONN; i++)
    {
        Conn* c = &C[i];
        if (!c->used) continue;
        if (FD_ISSET(c->s, &rd))
        {
            unsigned char tmp[65536];
            for (;;)
            {
                int n = (int)recv(c->s, (char*)tmp, sizeof tmp, 0);
                if (n > 0) { buf_add(&c->in, &c->inLen, &c->inCap, tmp, (size_t)n); c->lastActive = now; if (n < (int)sizeof tmp) break; continue; }
                if (n == 0 || !WOULD_BLOCK(sock_err())) { conn_close(i); break; }
                break;
            }
            if (!c->used) continue;
            if (!c->ws) handle_http(i);
            if (c->used && c->ws) handle_ws(i);
            if (!c->used) continue;
        }
        if (c->used && pending(c) && FD_ISSET(c->s, &wr))
        {
            int n = (int)send(c->s, (const char*)c->out + c->outOff, (int)pending(c), 0);
            if (n > 0) { c->outOff += (size_t)n; if (c->outOff == c->outLen) c->outOff = c->outLen = 0; }
            else if (n < 0 && !WOULD_BLOCK(sock_err())) { conn_close(i); continue; }
        }
        if (c->used && !pending(c) && c->closeAfterFlush) { conn_close(i); continue; }
        if (c->used && !c->ws && now - c->lastActive > 30) conn_close(i);
    }
}

#ifndef VS_EMBED
int main(int argc, char** argv)
{
    int browser = 1, pub = 0;
    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "--port") && i + 1 < argc) g_port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--no-browser")) browser = 0;
        else if (!strcmp(argv[i], "--public")) { pub = 1; browser = 0; }   /* always-on internet server (VPS): no browser, no key prompts */
        else if (!strcmp(argv[i], "--data") && i + 1 < argc) snprintf(g_data, sizeof g_data, "%s", argv[++i]);
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h"))
        {
            printf("vs_server [--port N] [--no-browser] [--public]\n  --public  run as an always-on internet server (VPS / systemd / Docker)\n");
            return 0;
        }
    }
    if (getenv("VS_PUBLIC")) { pub = 1; browser = 0; }
    if (getenv("VS_PORT")) g_port = atoi(getenv("VS_PORT"));
    if (getenv("VS_DATA")) snprintf(g_data, sizeof g_data, "%s", getenv("VS_DATA"));
    if (g_data[0] && g_data[strlen(g_data) - 1] != '/' && g_data[strlen(g_data) - 1] != '\\' && strlen(g_data) < sizeof g_data - 1) strcat(g_data, "/");
    g_public = pub;
#ifdef _WIN32
    WSADATA wd; if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) { printf("Network is not available.\n"); wait_key(); return 1; }
    SetConsoleTitleA("Volter Strike - Local Server");
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    exe_dir(argv[0]);
    printf("\n  =====================================================\n");
    printf(pub ? "     VOLTER STRIKE  -  PUBLIC SERVER (24/7)\n" : "     VOLTER STRIKE  -  LOCAL SERVER\n");
    printf("     Your war. Your rules. Your strike.\n");
    printf("  =====================================================\n\n");
    {
        char path[4200]; snprintf(path, sizeof path, "%s%s", g_dir, GAME_FILE);
        FILE* f = fopen(path, "rb");
        if (!f && !pub) { printf("  ERROR: %s was not found next to the server.\n  Put both files in the same folder.\n", GAME_FILE); wait_key(); return 1; }
        if (!f) printf("  NOTE: %s is not next to the server - the browser version will not be served,\n        but the game (Windows / macOS / Yandex) can still connect.\n\n", GAME_FILE);
        else fclose(f);
    }
    acc_load();
    srand((unsigned)time(NULL));
    if (!server_listen()) { printf("  ERROR: could not open a TCP port (%d-%d are busy).\n", g_port, g_port + 19); if (!pub) wait_key(); return 1; }
    if (pub)
    {
        printf("  PUBLIC SERVER on port %d - running for everybody, around the clock.\n", g_port);
        printf("  Players: put this server's address (domain or IP) into server.txt next to the game\n");
        printf("  or into PLAY ONLINE -> SERVER ADDRESS. Browser players open http://<address>:%d\n", g_port);
        printf("  Accounts are saved in %saccounts.txt\n\n", g_data[0] ? g_data : g_dir);
        fflush(stdout);
        for (;;) server_step(250);
    }
    find_ips();
    char local[64]; snprintf(local, sizeof local, "http://localhost:%d", g_port);
    printf("  Play on this computer:\n      %s\n\n", local);
    if (g_ipCount)
    {
        printf("  Friends on the same Wi-Fi / network open:\n");
        for (int i = 0; i < g_ipCount; i++) printf("      http://%s:%d\n", g_ips[i], g_port);
        printf("\n");
    }
    printf("  QUICK MATCH: PLAY ONLINE -> FIND MATCH (the server finds or creates a game).\n");
    printf("  LAN: LAN MULTIPLAYER -> CREATE SERVER (host) or pick the game in the list.\n");
    printf("  Online accounts: %d (saved in accounts.txt next to the server).\n", nAcc);
    printf("  Keep this window open while you play. Close it (or press Ctrl+C) to stop.\n");
#ifdef _WIN32
    printf("  If Windows Firewall asks, allow access on PRIVATE networks.\n");
#endif
    printf("\n  -----------------------------------------------------\n");
    fflush(stdout);
    if (browser) open_browser(local);

    for (;;) server_step(250);
    return 0;
}
#endif

#ifdef VS_EMBED
/* ------------------------------------------------------------------ built into the game (Windows exe): START SERVER */
static HANDLE g_thread;
static volatile int g_running;
static DWORD WINAPI server_thread(LPVOID arg)
{
    (void)arg;
    while (!g_stop) server_step(100);
    for (int i = 0; i < MAX_CONN; i++) if (C[i].used) conn_close(i);
    for (int i = 0; i < MAX_ROOMS; i++) R[i].used = 0;
    CLOSESOCK(g_ls); g_ls = INVALID_SOCKET;
    g_running = 0;
    return 0;
}
int vs_server_start(int port)
{
    if (g_running) return g_port;
    WSADATA wd; if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return 0;
    exe_dir(NULL);
    g_port = port > 0 ? port : 8080;
    acc_load();
    srand((unsigned)time(NULL));
    if (!server_listen()) return 0;
    find_ips();
    g_stop = 0; g_running = 1;
    g_thread = CreateThread(NULL, 0, server_thread, NULL, 0, NULL);
    if (!g_thread) { CLOSESOCK(g_ls); g_ls = INVALID_SOCKET; g_running = 0; return 0; }
    return g_port;
}
void vs_server_stop(void)
{
    if (!g_running) return;
    g_stop = 1;
    if (g_thread) { WaitForSingleObject(g_thread, 2000); CloseHandle(g_thread); g_thread = NULL; }
}
int vs_server_running(void) { return g_running; }
int vs_server_port(void) { return g_port; }
const char* vs_server_lan_ip(void) { return g_ipCount ? g_ips[0] : "127.0.0.1"; }
int vs_server_players(void) { int n = 0; for (int i = 0; i < MAX_CONN; i++) if (C[i].used && C[i].ws) n++; return n; }
int vs_server_rooms(void) { int n = 0; for (int i = 0; i < MAX_ROOMS; i++) if (R[i].used) n++; return n; }
#endif
