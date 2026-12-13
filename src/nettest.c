// Network side: Cloudflare speed endpoints over plain HTTP, latency, multi-stream
// download/upload with live sampling, and the continuous signal/latency monitor.
// Everything here runs on worker threads; the UI only reads g.
#include "common.h"
#include <psp2/sysmodule.h>
#include <psp2/rtc.h>
#include <math.h>
#include <stdlib.h>
#include <strings.h>

#define SOCK_TIMEOUT_US (8 * 1000000)
#define DL_TIME_CAP_US (12 * 1000000ULL)
#define UL_TIME_CAP_US (15 * 1000000ULL)
#define CF_DL_BYTES (5 * 1000 * 1000)      // per request (repeated until the time cap)
#define UL_MIN_BYTES (1000 * 1000)
#define CF_UL_MAX (10 * 1000 * 1000)       // total across streams
#define IO_CHUNK (32 * 1024)

state_t g;
hist_t hist_pending_rec;
volatile int hist_pending;

// 1 MB ran out with 4 parallel downloads (connections dropped mid-test), so give sceNet room
static char net_mem[4 * 1024 * 1024] __attribute__((aligned(64)));
static char io_bufs[MAX_STREAMS][IO_CHUNK] __attribute__((aligned(64)));
static int net_ready;

typedef struct { SceNetInAddr addr; int port; char host[40]; } target_t;
static target_t tgt;

static float mbps(long long bytes, SceUInt64 us) {
    return us ? (float)(bytes * 8.0 / (double)us) : 0.0f;  // bytes*8/us == Mbit/s
}

// ---------------------------------------------------------------- setup

int net_start(void) {
    if (sceSysmoduleLoadModule(SCE_SYSMODULE_NET) < 0) return -1;
    SceNetInitParam p = { net_mem, sizeof(net_mem), 0 };
    int r = sceNetInit(&p);
    if (r < 0 && r != (int)0x80410201 /* already initialised */) return -2;
    r = sceNetCtlInit();
    if (r < 0 && r != (int)0x80412102 /* already initialised */) { sceNetTerm(); return -3; }
    for (int i = 0; i <= MAX_STREAMS; i++) g.socks[i] = -1;
    net_ready = 1;
    return 0;
}

void net_stop(void) {
    if (!net_ready) return;
    sceNetCtlTerm();
    sceNetTerm();
    sceSysmoduleUnloadModule(SCE_SYSMODULE_NET);
    net_ready = 0;
}

int wifi_connected(void) {
    int st = 0;
    return net_ready && sceNetCtlInetGetState(&st) >= 0 && st == SCE_NETCTL_STATE_CONNECTED;
}

void wifi_read(wifi_t *w) {
    memset(w, 0, sizeof(*w));
    if (!wifi_connected()) return;
    w->connected = 1;
    SceNetCtlInfo in;
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_SSID, &in) >= 0) snprintf(w->ssid, sizeof(w->ssid), "%.32s", in.ssid);
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &in) >= 0) snprintf(w->ip, sizeof(w->ip), "%.15s", in.ip_address);
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_RSSI_PERCENTAGE, &in) >= 0) w->pct = (int)in.rssi_percentage;
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_RSSI_DBM, &in) >= 0) {
        int d = (int)in.rssi_dbm;
        w->dbm = d > 0 ? -d : d;   // reported as a magnitude on some firmware
    }
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_CHANNEL, &in) >= 0) w->channel = (int)in.channel;
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_BSSID, &in) >= 0) {
        const unsigned char *b = in.bssid.data;
        snprintf(w->bssid, sizeof(w->bssid), "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
    }
}

static int resolve(const char *host, SceNetInAddr *out) {
    int rid = sceNetResolverCreate("vst_dns", NULL, 0);
    if (rid < 0) return rid;
    int r = sceNetResolverStartNtoa(rid, host, out, 5 * 1000000, 2, 0);
    sceNetResolverDestroy(rid);
    return r;
}

static void sock_close(int slot, int s) {
    g.socks[slot] = -1;
    if (s >= 0) sceNetSocketClose(s);
}

static int tcp_open(int slot, int timeout_us) {
    int s = sceNetSocket("vst", SCE_NET_AF_INET, SCE_NET_SOCK_STREAM, 0);
    if (s < 0) return s;
    int one = 1, rb = g.streams > 1 ? 64 * 1024 : 128 * 1024;
    sceNetSetsockopt(s, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVTIMEO, &timeout_us, sizeof(timeout_us));
    sceNetSetsockopt(s, SCE_NET_SOL_SOCKET, SCE_NET_SO_SNDTIMEO, &timeout_us, sizeof(timeout_us));
    sceNetSetsockopt(s, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVBUF, &rb, sizeof(rb));
    sceNetSetsockopt(s, SCE_NET_IPPROTO_TCP, SCE_NET_TCP_NODELAY, &one, sizeof(one));
    g.socks[slot] = s;
    SceNetSockaddrIn sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_len = sizeof(sa);
    sa.sin_family = SCE_NET_AF_INET;
    sa.sin_port = sceNetHtons((unsigned short)tgt.port);
    sa.sin_addr = tgt.addr;
    if (sceNetConnect(s, (SceNetSockaddr *)&sa, sizeof(sa)) < 0) { sock_close(slot, s); return -1; }
    return s;
}

static int send_all(int s, const void *buf, int len) {
    const char *p = buf;
    while (len > 0) {
        if (g.cancel) return -1;
        int n = sceNetSend(s, p, len, 0);
        if (n <= 0) return -1;
        p += n; len -= n;
    }
    return 0;
}

// Reads to the end of the response headers. Returns the HTTP status (or <0) and stores in
// *extra how many body bytes arrived with the headers.
static int read_headers(int s, int *extra, char *hb, int cap) {
    int got = 0;
    *extra = 0;
    for (;;) {
        if (g.cancel) return -1;
        int n = sceNetRecv(s, hb + got, cap - 1 - got, 0);
        if (n <= 0) return -1;
        got += n;
        hb[got] = 0;
        char *end = strstr(hb, "\r\n\r\n");
        if (end) {
            *extra = got - (int)(end + 4 - hb);
            int code = 0;
            if (strncmp(hb, "HTTP/1.", 7) != 0 || sscanf(hb + 8, " %d", &code) != 1) return -2;
            return code;
        }
        if (got >= cap - 1) return -2;
    }
}

// Cloudflare's speed endpoints answer with location headers: colo (their data centre),
// city/country (the client's approximate location) and asn. The client IP and postal code
// are also sent but deliberately ignored - people share screenshots of speed tests.
static void parse_meta(const char *hb) {
    for (const char *p = hb; p && *p; ) {
        const char *eol = strstr(p, "\r\n");
        int n = eol ? (int)(eol - p) : (int)strlen(p);
        char ln[96];
        snprintf(ln, sizeof(ln), "%.*s", n < 95 ? n : 95, p);
        const char *v = strchr(ln, ':');
        if (v) {
            v++;
            while (*v == ' ') v++;
            if (!strncasecmp(ln, "colo:", 5)) snprintf(g.colo, sizeof(g.colo), "%s", v);
            else if (!strncasecmp(ln, "city:", 5)) snprintf(g.city, sizeof(g.city), "%s", v);
            else if (!strncasecmp(ln, "country:", 8)) snprintf(g.country, sizeof(g.country), "%s", v);
            else if (!strncasecmp(ln, "asn:", 4)) g.asn = atoi(v);
        }
        p = eol ? eol + 2 : NULL;
    }
}

// One request/response round trip on a fresh connection (connect time not counted).
static float probe_ms(int slot, int timeout_us, int want_meta) {
    char req[160], hb[8192];   // Cloudflare sends ~1.3 KB of headers
    int len = snprintf(req, sizeof(req),
        "GET /__down?bytes=0 HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", tgt.host);
    int s = tcp_open(slot, timeout_us);
    if (s < 0) return -1;
    int extra;
    SceUInt64 t0 = now_us();
    int code = send_all(s, req, len) == 0 ? read_headers(s, &extra, hb, sizeof(hb)) : -1;
    SceUInt64 dt = now_us() - t0;
    sock_close(slot, s);
    if (code == 200 && want_meta) parse_meta(hb);
    return code == 200 ? dt / 1000.0f : -1;
}

// Pings in parallel with the download ("latency under load" / bufferbloat).
#define LOADED_MAX 64
#define LOADED_TIMEOUT_US 3000000
#define LOADED_TIMEOUT_MS 3000.0f
static float loaded_samples[LOADED_MAX];
static volatile int loaded_n, loaded_stop, loaded_running;

static int loaded_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
    while (!loaded_stop && !g.cancel && loaded_n < LOADED_MAX) {
        SceUInt64 t = now_us();
        float ms = probe_ms(MAX_STREAMS, LOADED_TIMEOUT_US, 0);
        // a ping that times out under load counts as LOADED_TIMEOUT_MS (shown as "3000+");
        // one cut short because the download ended is dropped
        if (ms < 0 && !loaded_stop && now_us() - t >= LOADED_TIMEOUT_US - 200000) ms = LOADED_TIMEOUT_MS;
        if (ms >= 0) loaded_samples[loaded_n++] = ms;
        for (int i = 0; i < 6 && !loaded_stop; i++) sceKernelDelayThread(50000);
    }
    loaded_running = 0;
    return sceKernelExitDeleteThread(0);
}

static int cmp_float(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return x < y ? -1 : x > y;
}

static int target_prepare(void) {
    snprintf(tgt.host, sizeof(tgt.host), CF_HOST);
    tgt.port = 80;
    g.msg = "Finding test server...";
    if (resolve(CF_HOST, &tgt.addr) < 0) {
        g.msg = "Could not resolve server.";
        g.detail = "DNS failed - check your Wi-Fi connection.";
        return -1;
    }
    return 0;
}

// ---------------------------------------------------------------- streams

typedef struct {
    int idx, up, size;
    volatile int bytes;            // body bytes received / sent
    volatile int state;            // 0 running, 1 ok, -1 failed, -2 HTTP error
    volatile int rate_limited;     // got HTTP 429 at least once
    volatile SceUInt64 t_start, t_end;
} stream_t;

static stream_t streams[MAX_STREAMS];
static volatile int stop_streams;

// case-insensitive search in a header block
static int header_has(const char *hb, const char *needle) {
    size_t n = strlen(needle);
    for (const char *p = hb; *p; p++)
        if (!strncasecmp(p, needle, n)) return 1;
    return 0;
}

static int stream_thread(SceSize args, void *argp) {
    (void)args;
    stream_t *s = *(stream_t **)argp;
    char req[256], hb[8192];
    int len = 0, sk = -1, st = -1;
    char *buf = io_bufs[s->idx];
    if (s->up) {   // downloads open their own connections in the loop below
        len = snprintf(req, sizeof(req), "POST /__up HTTP/1.1\r\nHost: %s\r\nContent-Type: application/octet-stream\r\n"
                       "Content-Length: %d\r\nConnection: close\r\n\r\n", tgt.host, s->size);
        sk = tcp_open(s->idx, SOCK_TIMEOUT_US);
        if (sk < 0 || send_all(sk, req, len) < 0) goto out;
    }

    if (!s->up) {
        // Download until the coordinator's time cap, as a series of CHUNK-sized requests on a
        // kept-alive connection (like Cloudflare's browser test). A dropped connection is
        // reopened; HTTP 429 (rate limited) halves the chunk size down to 1 MB. So the link
        // stays loaded for the whole test and the latency-under-load pings see a busy link.
        int errors = 0, http_err = 0, size = s->size, served = 0;
        while (!stop_streams && !g.cancel && errors < 4) {
            if (sk < 0) {
                sk = tcp_open(s->idx, SOCK_TIMEOUT_US);
                served = 0;
                if (sk < 0) { errors++; sceKernelDelayThread(200000); continue; }
            }
            len = snprintf(req, sizeof(req), "GET /__down?bytes=%d HTTP/1.1\r\nHost: %s\r\nConnection: keep-alive\r\n\r\n",
                           size, tgt.host);
            int extra, code = send_all(sk, req, len) == 0 ? read_headers(sk, &extra, hb, sizeof(hb)) : -1;
            if (code < 0) {                 // a kept-alive socket the server already closed is not an error
                sock_close(s->idx, sk); sk = -1;
                if (!served) errors++;
                continue;
            }
            if (code != 200) {
                sock_close(s->idx, sk); sk = -1;
                errors++;
                http_err = code;
                if (code == 429) {
                    s->rate_limited = 1;
                    if (size > 1000000) size /= 2;
                    sceKernelDelayThread(300000);
                }
                continue;
            }
            if (!s->t_start) s->t_start = now_us();   // time body bytes after the first headers
            else s->bytes += extra;                     // later requests: timing already running
            int body = extra;
            while (body < size && !stop_streams && !g.cancel) {
                int n = sceNetRecv(sk, buf, IO_CHUNK, 0);
                if (n <= 0) break;
                body += n;
                s->bytes += n;
                s->t_end = now_us();
            }
            if (body >= size) {
                served++;
                if (header_has(hb, "connection: close")) { sock_close(s->idx, sk); sk = -1; }
            } else if (!stop_streams && !g.cancel) {
                sock_close(s->idx, sk); sk = -1;
                errors++;
            }
        }
        st = s->bytes > 0 ? 1 : http_err ? -2 : -1;   // a drop mid-way still counts what arrived
    } else {
        s->t_start = now_us();
        int sent = 0;
        while (sent < s->size && !stop_streams && !g.cancel) {
            int chunk = s->size - sent < IO_CHUNK ? s->size - sent : IO_CHUNK;
            int n = sceNetSend(sk, buf, chunk, 0);
            if (n <= 0) break;
            sent += n;
            s->bytes = sent;
            s->t_end = now_us();
        }
        if (sent >= s->size && !stop_streams && !g.cancel) {
            // the server answers only once it has the whole body
            int extra, code = read_headers(sk, &extra, hb, sizeof(hb));
            s->t_end = now_us();
            st = code == 200 ? 1 : code > 0 ? -2 : -1;
        } else {
            st = stop_streams && sent > 0 ? 1 : -1;  // time cap: count what was pushed
        }
    }
out:
    sock_close(s->idx, sk);
    s->state = st;
    return sceKernelExitDeleteThread(0);
}

static void abort_socks(void) {
    for (int i = 0; i <= MAX_STREAMS; i++) {
        int s = g.socks[i];
        if (s >= 0) sceNetSocketAbort(s, 0);
    }
}

// Runs g.streams parallel transfers; fills the live gauge, the 250 ms series and the result.
static int run_streams(int up, int per_size, SceUInt64 cap, float *series, volatile int *n_series,
                       volatile float *result, volatile float *peak) {
    int n = g.streams;
    stop_streams = 0;
    for (int i = 0; i < n; i++) {
        stream_t *s = &streams[i];
        memset(s, 0, sizeof(*s));
        s->idx = i; s->up = up; s->size = per_size;
        int tid = sceKernelCreateThread("vst_stream", stream_thread, 0x10000100, 0x8000, 0, 0, NULL);
        if (tid < 0 || sceKernelStartThread(tid, sizeof(s), &s) < 0) s->state = -1;
    }
    *n_series = 0;
    SceUInt64 tstart = now_us(), t0 = 0, last_t = 0, stop_t = 0;
    long long last_b = 0;
    for (;;) {
        sceKernelDelayThread(50000);
        SceUInt64 now = now_us();
        int running = 0;
        long long total = 0;
        for (int i = 0; i < n; i++) {
            if (streams[i].state == 0) running++;
            total += streams[i].bytes;
            SceUInt64 ts = streams[i].t_start;
            if (ts && (!t0 || ts < t0)) t0 = ts;
        }
        if (t0) {
            g.live_mbps = mbps(total, now - t0);
            if (!last_t) last_t = t0;
            if (now - last_t >= SERIES_STEP_US && *n_series < SERIES_MAX) {
                series[*n_series] = mbps(total - last_b, now - last_t);
                *n_series += 1;
                last_t = now; last_b = total;
            }
        }
        float pt = (float)(now - tstart) / cap, pb = (float)total / ((long long)per_size * n);
        g.progress = fminf(0.99f, pt > pb ? pt : pb);
        if (!running) break;
        if (!stop_streams && (g.cancel || now - tstart >= cap)) {
            stop_streams = 1;
            stop_t = now;
            abort_socks();
        }
        if (stop_streams && now - stop_t > 3000000) break;   // stragglers: give up waiting
    }
    g.progress = 1;
    if (g.cancel) return -1;

    long long total = 0;
    SceUInt64 t_end = 0;
    int ok = 0, http_err = 0, limited = 0;
    for (int i = 0; i < n; i++) {
        total += streams[i].bytes;
        if (streams[i].rate_limited) limited = 1;
        if (streams[i].t_end > t_end) t_end = streams[i].t_end;
        if (streams[i].state == 1) ok++;
        if (streams[i].state == -2) http_err = 1;
    }
    if (!ok || total < 128 * 1024 || !t0 || t_end <= t0) {
        g.detail = limited ? "Cloudflare is rate-limiting this connection. Wait a few minutes."
                 : http_err ? "The server returned an HTTP error."
                 : up ? "Upload connection dropped." : "No data from server (download stalled).";
        return -1;
    }
    *result = mbps(total, t_end - t0);
    // peak = best 1 s window (4 consecutive samples), which ignores single-sample spikes
    float pk = 0;
    for (int i = 0; i + 3 < *n_series; i++) {
        float a = (series[i] + series[i + 1] + series[i + 2] + series[i + 3]) / 4;
        if (a > pk) pk = a;
    }
    *peak = pk > 0 ? pk : *result;
    return 0;
}

// ---------------------------------------------------------------- workers

static int test_latency(void) {
    float best = 1e9f, prev = -1, diffs[LAT_ROUNDS];
    int ok = 0, nd = 0;
    g.n_lat = 0;
    probe_ms(0, SOCK_TIMEOUT_US, 1);   // warm-up (wakes the Wi-Fi radio) + server location
    for (int i = 0; i < LAT_ROUNDS && !g.cancel; i++) {
        g.lat_round = i + 1;
        g.progress = (float)i / LAT_ROUNDS;
        float ms = probe_ms(0, SOCK_TIMEOUT_US, !g.colo[0]);
        // over 1 s means a packet was lost and TCP resent it: count it as lost rather
        // than letting one retransmit dominate jitter
        if (ms > 1000) ms = -1;
        g.lat_samples[i] = ms;
        g.n_lat = i + 1;
        if (ms < 0) { g.lat_lost++; continue; }
        if (ms < best) best = ms;
        if (prev >= 0) diffs[nd++] = fabsf(ms - prev);
        prev = ms; ok++;
    }
    g.progress = 1;
    if (!ok) return -1;
    g.lat_ms = best;
    // jitter = mean change between consecutive pings, ignoring the two largest changes so a
    // single slow ping (which causes two big changes) does not dominate
    qsort(diffs, nd, sizeof(float), cmp_float);
    int keep = nd >= 5 ? nd - 2 : nd;
    float jit = 0;
    for (int i = 0; i < keep; i++) jit += diffs[i];
    g.jit_ms = keep ? jit / keep : 0;
    return 0;
}

static void queue_history(void) {
    wifi_t w;
    wifi_read(&w);
    hist_t *h = &hist_pending_rec;
    memset(h, 0, sizeof(*h));
    SceDateTime dt;
    sceRtcGetCurrentClockLocalTime(&dt);
    snprintf(h->when, sizeof(h->when), "%04d-%02d-%02d %02d:%02d", dt.year % 10000, dt.month % 100, dt.day % 100, dt.hour % 100, dt.minute % 100);
    h->streams = g.streams;
    snprintf(h->ssid, sizeof(h->ssid), "%s", w.ssid);
    h->channel = w.channel; h->pct = w.pct; h->dbm = w.dbm;
    h->lat = g.lat_ms; h->jit = g.jit_ms; h->dl = g.dl_mbps; h->ul = g.ul_mbps;
    h->loaded = g.loaded_ms;
    snprintf(h->colo, sizeof(h->colo), "%s", g.colo);
    hist_pending = 1;   // main thread appends it (keeps hist[] single-writer)
}

static void reset_results(void) {
    g.lat_ms = -1; g.jit_ms = 0; g.dl_mbps = -1; g.ul_mbps = -1; g.dl_peak = 0; g.ul_peak = 0;
    g.lat_failed = 0; g.lat_lost = 0; g.lat_round = 0; g.n_lat = 0; g.n_dl = 0; g.n_ul = 0; g.loaded_ms = -1;
    g.colo[0] = g.city[0] = g.country[0] = 0; g.asn = 0;
    g.live_mbps = 0; g.progress = 0; g.detail = NULL;
}

static int test_worker(SceSize args, void *argp) {
    (void)args; (void)argp;
    reset_results();
    if (!wifi_connected()) {
        g.msg = "Not connected to Wi-Fi.";
        g.detail = "Connect in Settings > Network > Wi-Fi first.";
        g.phase = PH_FAIL; goto out;
    }
    g.phase = PH_DNS;
    if (target_prepare() < 0) { g.phase = PH_FAIL; goto out; }

    g.phase = PH_LAT; g.progress = 0; g.msg = "Measuring latency...";
    if (test_latency() < 0) {
        if (g.cancel) goto out;
        g.lat_failed = 1; g.msg = "Latency test failed.";
        g.detail = "No answer from speed.cloudflare.com.";
        g.phase = PH_FAIL; goto out;
    }

    g.phase = PH_DOWN; g.progress = 0; g.live_mbps = 0; g.msg = "Download test...";
    loaded_n = 0; loaded_stop = 0; loaded_running = 1;
    {
        int tid = sceKernelCreateThread("vst_loaded", loaded_thread, 0x10000100, 0x8000, 0, 0, NULL);
        if (tid < 0 || sceKernelStartThread(tid, 0, NULL) < 0) loaded_running = 0;
    }
    int dl_r = run_streams(0, CF_DL_BYTES, DL_TIME_CAP_US, g.dl_series, &g.n_dl, &g.dl_mbps, &g.dl_peak);
    loaded_stop = 1;
    for (int i = 0; i < 100 && loaded_running; i++) sceKernelDelayThread(30000);
    if (loaded_n >= 3) {   // median, skipping the first ping (sent before the link was loaded)
        static float tmp[LOADED_MAX];
        int n = loaded_n - 1;
        memcpy(tmp, loaded_samples + 1, n * sizeof(float));
        qsort(tmp, n, sizeof(float), cmp_float);
        g.loaded_ms = tmp[n / 2];
    }
    if (dl_r < 0) {
        if (g.cancel) goto out;
        g.dl_mbps = -2; g.msg = "Download test failed.";
        g.phase = PH_FAIL; goto out;
    }

    // size the upload for ~6 s at the download rate
    long long total = (long long)(g.dl_mbps * 1e6 / 8 * 6);
    if (total > CF_UL_MAX) total = CF_UL_MAX;
    if (total < UL_MIN_BYTES) total = UL_MIN_BYTES;
    for (unsigned i = 0; i < sizeof(io_bufs); i++) ((char *)io_bufs)[i] = (char)(i * 131 + 7);
    g.phase = PH_UP; g.progress = 0; g.live_mbps = 0; g.msg = "Upload test...";
    if (run_streams(1, (int)(total / g.streams), UL_TIME_CAP_US, g.ul_series, &g.n_ul, &g.ul_mbps, &g.ul_peak) < 0) {
        if (g.cancel) goto out;
        g.ul_mbps = -2; g.msg = "Upload test failed.";
        g.phase = PH_FAIL; goto out;
    }
    g.live_mbps = 0;
    queue_history();
    g.phase = PH_DONE; g.msg = "Done. Saved to history. CROSS to run again.";
out:
    if (g.cancel) { g.phase = PH_IDLE; g.msg = "Cancelled. Press CROSS to start."; g.detail = NULL; g.live_mbps = 0; }
    g.running = 0;
    return sceKernelExitDeleteThread(0);
}

static int monitor_worker(SceSize args, void *argp) {
    (void)args; (void)argp;
    g.mon_head = g.mon_count = g.mon_sent = g.mon_lost = 0;
    g.detail = NULL;
    if (!wifi_connected()) {
        g.msg = "Not connected to Wi-Fi.";
        g.detail = "Connect in Settings > Network > Wi-Fi first.";
        g.phase = PH_FAIL; goto out;
    }
    g.phase = PH_DNS;
    if (target_prepare() < 0) { g.phase = PH_FAIL; goto out; }
    g.phase = PH_MONITOR;
    g.msg = "Monitoring - walk around. CIRCLE to stop.";
    while (!g.cancel) {
        SceUInt64 t = now_us();
        wifi_t w;
        wifi_read(&w);
        float ms = w.connected ? probe_ms(0, 2000000, 0) : -1;
        g.mon_sent++;
        if (ms < 0) g.mon_lost++;
        int i = g.mon_head;
        g.mon_sig[i] = w.connected ? (float)w.pct : -1;
        g.mon_lat[i] = ms;
        g.mon_head = (i + 1) % MON_N;
        if (g.mon_count < MON_N) g.mon_count++;
        while (!g.cancel && now_us() - t < 1000000) sceKernelDelayThread(50000);
    }
out:
    if (g.cancel) { g.phase = PH_IDLE; g.msg = "Monitor stopped. CROSS to start again."; }
    g.running = 0;
    return sceKernelExitDeleteThread(0);
}

static void spawn(SceKernelThreadEntry fn, const char *name) {
    if (g.running) return;
    g.cancel = 0;
    g.running = 1;
    int tid = sceKernelCreateThread(name, fn, 0x10000100, 0x10000, 0, 0, NULL);
    if (tid < 0 || sceKernelStartThread(tid, 0, NULL) < 0) {
        g.running = 0;
        g.phase = PH_FAIL; g.msg = "Could not start worker thread."; g.detail = NULL;
    }
}

void start_test(void) { spawn(test_worker, "vst_test"); }
void start_monitor(void) { spawn(monitor_worker, "vst_monitor"); }

void cancel_run(void) {
    if (!g.running) return;
    g.cancel = 1;
    abort_socks();
}
