/* tests/test_hls_server.c — سرور تست HLS (رجوع کن به test_hls_server.h) */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "test_hls_server.h"

#define HLS_TS_ROUTES 48
#define HLS_TS_PATH   160

typedef struct {
    BOOL           used;
    char           path[HLS_TS_PATH];
    const uint8_t *body;
    uint32_t       len;
    int            fail_status;   /* 0 یعنی بدون خطا */
    int            fail_left;     /* -1 یعنی همیشه؛ 0 یعنی تمام؛ وگرنه باقی‌مانده */
    int            fail_retry_after; /* Retry-After همراه خطا؛ 0 یعنی ندارد */
    BOOL           ignore_range;     /* TRUE: Range را نادیده بگیر و 200 کامل بده */
    BOOL           gated;            /* TRUE: GET answers wait for hls_test_server_release() */
    int            gets;             /* GET ها از آخرین reset */
    int            gate_after;       /* این تعداد GET اول جواب داده می‌شود */
    unsigned long long get_start[8]; /* شروع بازهٔ GET های اول */
    BOOL           ranges;           /* TRUE: Accept-Ranges: bytes در پاسخ‌های 200 */
    int            cut;              /* بایت‌هایی که GET اول می‌فرستد و بعد منتظر دروازه می‌ماند */
    int            drop;             /* بایت‌هایی که GET اول می‌فرستد و بعد اتصال قطع می‌شود */
    int            hits;
    BOOL           fail_later_only;  /* TRUE: خطا فقط به GET های Range با شروع بیشتر از صفر داده می‌شود */
    int            fails_served;     /* تعداد پاسخ‌های خطای واقعاً فرستاده‌شده */
} HlsTsRoute;

static HlsTsRoute       g_routes[HLS_TS_ROUTES];
static CRITICAL_SECTION g_lock;
static BOOL             g_lock_ready = FALSE;
static BOOL             g_wsa_ready  = FALSE;
static SOCKET           g_listen     = INVALID_SOCKET;
static HANDLE           g_thread     = NULL;
static volatile LONG    g_running    = 0;

/* باید زیر g_lock صدا زده شود */
static HlsTsRoute *route_find(const char *path, BOOL create) {
    for (int i = 0; i < HLS_TS_ROUTES; i++)
        if (g_routes[i].used && strcmp(g_routes[i].path, path) == 0)
            return &g_routes[i];
    if (!create) return NULL;
    for (int i = 0; i < HLS_TS_ROUTES; i++) {
        if (!g_routes[i].used) {
            memset(&g_routes[i], 0, sizeof(g_routes[i]));
            g_routes[i].used = TRUE;
            snprintf(g_routes[i].path, sizeof(g_routes[i].path), "%s", path);
            return &g_routes[i];
        }
    }
    return NULL;
}

void hls_test_server_set(const char *path, const uint8_t *body, uint32_t len) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) {
        r->body = body;
        r->len = len;
    }
    LeaveCriticalSection(&g_lock);
}

void hls_test_server_fail(const char *path, int status, int times) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) {
        r->fail_status = status;
        r->fail_left = times > 0 ? times : -1;
    }
    LeaveCriticalSection(&g_lock);
}

void hls_test_server_clear_fail(const char *path) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, FALSE);
    if (r) {
        r->fail_status = 0;
        r->fail_left = 0;
        r->fail_retry_after = 0;
        r->fail_later_only = FALSE;
    }
    LeaveCriticalSection(&g_lock);
}

int hls_test_server_hits(const char *path) {
    int n = 0;
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, FALSE);
    if (r) n = r->hits;
    LeaveCriticalSection(&g_lock);
    return n;
}

void hls_test_server_reset_hits(void) {
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < HLS_TS_ROUTES; i++) g_routes[i].hits = 0;
    LeaveCriticalSection(&g_lock);
}

static const char *reason_of(int status) {
    switch (status) {
    case 200: return "OK";
    case 206: return "Partial Content";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 410: return "Gone";
    case 416: return "Range Not Satisfiable";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default:  return "Status";
    }
}

static void send_all(SOCKET s, const void *data, size_t n) {
    const char *p = (const char *)data;
    while (n > 0) {
        int chunk = n > 65536u ? 65536 : (int)n;
        int k = send(s, p, chunk, 0);
        if (k <= 0) return;
        p += k;
        n -= (size_t)k;
    }
}

static HANDLE g_gate = NULL;

static void handle_conn(SOCKET cs) {
    DWORD tmo = 5000;
    setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tmo, sizeof(tmo));

    char req[4096];
    int got = 0;
    while (got < (int)sizeof(req) - 1) {
        int k = recv(cs, req + got, (int)sizeof(req) - 1 - got, 0);
        if (k <= 0) break;
        got += k;
        req[got] = '\0';
        if (strstr(req, "\r\n\r\n")) break;
    }
    req[got] = '\0';
    /* HEAD همان سرآیندهای GET را بدون بدنه می‌دهد؛ discovery قبل از دانلود از آن استفاده می‌کند */
    BOOL is_head = (strncmp(req, "HEAD ", 5) == 0);
    if (!is_head && strncmp(req, "GET ", 4) != 0) {
        closesocket(cs);
        return;
    }

    char path[HLS_TS_PATH] = "";
    size_t pn = 0;
    const char *p = req + (is_head ? 5 : 4);
    while (p[pn] && p[pn] != ' ' && pn < sizeof(path) - 1) {
        path[pn] = p[pn];
        pn++;
    }
    path[pn] = '\0';

    BOOL has_range = FALSE, has_end = FALSE;
    unsigned long long rs = 0, re = 0;
    const char *rh = strstr(req, "Range: bytes=");
    if (rh) {
        char *ep = NULL;
        has_range = TRUE;
        rh += 13;
        rs = strtoull(rh, &ep, 10);
        if (ep && *ep == '-' && ep[1] >= '0' && ep[1] <= '9') {
            re = strtoull(ep + 1, NULL, 10);
            has_end = TRUE;
        }
    }

    static const uint8_t err_body[] = "error\n";
    int status = 404;
    const uint8_t *body = err_body;
    uint32_t blen = (uint32_t)(sizeof(err_body) - 1);
    unsigned long long cr_start = 0, cr_end = 0, total = 0;
    int retry_after = 0;
    BOOL partial = FALSE;
    BOOL hold = FALSE;
    BOOL ranges_hdr = FALSE;
    uint32_t cut_now = 0;
    uint32_t drop_now = 0;

    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, FALSE);
    if (r) {
        r->hits++;
        ranges_hdr = r->ranges;
        if (!is_head) {
            r->gets++;
            if (r->gets <= 8) r->get_start[r->gets - 1] = has_range ? rs : 0ULL;
            hold = r->gated && r->gets > r->gate_after;
        }
        if (r->fail_status != 0 && r->fail_left != 0 &&
            (!r->fail_later_only || (!is_head && has_range && rs > 0ULL))) {
            status = r->fail_status;
            retry_after = r->fail_retry_after;
            r->fails_served++;
            if (r->fail_left > 0) r->fail_left--;
        } else if (r->body) {
            status = 200;
            body = r->body;
            blen = r->len;
            total = r->len;
            if (has_range && !r->ignore_range) {
                if (total == 0 || rs >= total || (has_end && re < rs)) {
                    status = 416;
                    body = err_body;
                    blen = (uint32_t)(sizeof(err_body) - 1);
                } else {
                    unsigned long long e0 = has_end ? re : total - 1u;
                    if (e0 >= total) e0 = total - 1u;
                    status = 206;
                    body = r->body + rs;
                    blen = (uint32_t)(e0 - rs + 1u);
                    cr_start = rs;
                    cr_end = e0;
                    partial = TRUE;
                }
            }
        }
    }
    LeaveCriticalSection(&g_lock);
    if (hold && g_gate) WaitForSingleObject(g_gate, 20000);

    char head[512];
    int hl;
    if (partial)
        hl = snprintf(head, sizeof(head),
                      "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes %llu-%llu/%llu\r\n",
                      cr_start, cr_end, total);
    else
        hl = snprintf(head, sizeof(head), "HTTP/1.1 %d %s\r\n", status, reason_of(status));
    if (retry_after > 0)
        hl += snprintf(head + hl, sizeof(head) - (size_t)hl, "Retry-After: %d\r\n", retry_after);
    if (ranges_hdr && status == 200)
        hl += snprintf(head + hl, sizeof(head) - (size_t)hl, "Accept-Ranges: bytes\r\n");
    hl += snprintf(head + hl, sizeof(head) - (size_t)hl,
                   "Content-Length: %u\r\nContent-Type: application/octet-stream\r\nConnection: close\r\n\r\n",
                   (unsigned int)blen);
    /* اولین GET بخشی از بدنه را می‌فرستد و بعد منتظر دروازه می‌ماند (قطع وسط بخش) */
    EnterCriticalSection(&g_lock);
    {
        HlsTsRoute *cr = route_find(path, FALSE);
        if (cr && cr->drop > 0 && cr->gets == 1 && blen > (uint32_t)cr->drop) {
            drop_now = (uint32_t)cr->drop;
            cr->drop = 0;
        }
        if (cr && cr->cut > 0 && cr->gets == 1 && blen > (uint32_t)cr->cut) {
            cut_now = (uint32_t)cr->cut;
            cr->cut = 0;
        }
    }
    LeaveCriticalSection(&g_lock);
    send_all(cs, head, (size_t)hl);
    if (!is_head && drop_now > 0) {
        send_all(cs, body, drop_now); /* اتصال همین‌جا تمام می‌شود؛ بقیهٔ بدنه هرگز فرستاده نمی‌شود */
    } else if (!is_head && cut_now > 0) {
        send_all(cs, body, cut_now);
        if (g_gate) WaitForSingleObject(g_gate, 20000);
        send_all(cs, body + cut_now, blen - cut_now);
    } else if (!is_head) {
        send_all(cs, body, blen);
    }
    closesocket(cs);
}

static DWORD WINAPI hls_server_thread(LPVOID unused) {
    (void)unused;
    while (InterlockedCompareExchange(&g_running, 1, 1)) {
        SOCKET cs = accept(g_listen, NULL, NULL);
        if (cs == INVALID_SOCKET) break;
        handle_conn(cs);
    }
    return 0;
}

BOOL hls_test_server_start(uint16_t port) {
    if (!g_gate) g_gate = CreateEventA(NULL, TRUE, TRUE, NULL);
    if (!g_lock_ready) {
        InitializeCriticalSection(&g_lock);
        g_lock_ready = TRUE;
    }
    if (!g_wsa_ready) {
        WSADATA wd;
        if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) return FALSE;
        g_wsa_ready = TRUE;
    }
    EnterCriticalSection(&g_lock);
    memset(g_routes, 0, sizeof(g_routes));
    LeaveCriticalSection(&g_lock);

    g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_listen == INVALID_SOCKET) return FALSE;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(g_listen, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(g_listen, 8) != 0) {
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
        return FALSE;
    }
    InterlockedExchange(&g_running, 1);
    g_thread = CreateThread(NULL, 0, hls_server_thread, NULL, 0, NULL);
    if (!g_thread) {
        InterlockedExchange(&g_running, 0);
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
        return FALSE;
    }
    return TRUE;
}

void hls_test_server_stop(void) {
    if (g_gate) SetEvent(g_gate);
    InterlockedExchange(&g_running, 0);
    if (g_listen != INVALID_SOCKET) {
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
    }
    if (g_thread) {
        WaitForSingleObject(g_thread, 5000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
}

void hls_test_server_fail_retry_after(const char *path, int status, int times, int retry_after_sec) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) {
        r->fail_status = status;
        r->fail_left = times > 0 ? times : -1;
        r->fail_retry_after = retry_after_sec > 0 ? retry_after_sec : 0;
    }
    LeaveCriticalSection(&g_lock);
}

void hls_test_server_ignore_range(const char *path) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) r->ignore_range = TRUE;
    LeaveCriticalSection(&g_lock);
}

void hls_test_server_gate(const char *path) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) { r->gated = TRUE; r->gate_after = 0; }
    LeaveCriticalSection(&g_lock);
    if (g_gate) ResetEvent(g_gate);
}

void hls_test_server_release(void) {
    if (g_gate) SetEvent(g_gate);
}

void hls_test_server_gate_after(const char *path, int n) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) {
        r->gated = TRUE;
        r->gate_after = n;
        r->gets = 0;
    }
    LeaveCriticalSection(&g_lock);
    if (g_gate) ResetEvent(g_gate);
}

int hls_test_server_gets(const char *path) {
    int n = 0;
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, FALSE);
    if (r) n = r->gets;
    LeaveCriticalSection(&g_lock);
    return n;
}

unsigned long long hls_test_server_get_start(const char *path, int i) {
    unsigned long long v = ~0ULL;
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, FALSE);
    if (r && i >= 0 && i < 8 && i < r->gets) v = r->get_start[i];
    LeaveCriticalSection(&g_lock);
    return v;
}

void hls_test_server_reset_gets(const char *path) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, FALSE);
    if (r) r->gets = 0;
    LeaveCriticalSection(&g_lock);
}

void hls_test_server_accept_ranges(const char *path) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) r->ranges = TRUE;
    LeaveCriticalSection(&g_lock);
}

void hls_test_server_cut_first(const char *path, int bytes) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) r->cut = bytes;
    LeaveCriticalSection(&g_lock);
}

void hls_test_server_drop_first(const char *path, int bytes) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) r->drop = bytes;
    LeaveCriticalSection(&g_lock);
}

/* خطا فقط برای GET هایی که از وسط فایل شروع می‌شوند؛ HEAD و بخش اول سالم می‌مانند */
void hls_test_server_fail_later_ranges(const char *path, int status, int times, int retry_after_sec) {
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, TRUE);
    if (r) {
        r->fail_status = status;
        r->fail_left = times > 0 ? times : -1;
        r->fail_retry_after = retry_after_sec > 0 ? retry_after_sec : 0;
        r->fail_later_only = TRUE;
        r->fails_served = 0;
    }
    LeaveCriticalSection(&g_lock);
}

int hls_test_server_fails_served(const char *path) {
    int n = 0;
    EnterCriticalSection(&g_lock);
    HlsTsRoute *r = route_find(path, FALSE);
    if (r) n = r->fails_served;
    LeaveCriticalSection(&g_lock);
    return n;
}
