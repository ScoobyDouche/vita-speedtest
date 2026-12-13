// Vita Speed Test - latency / download / upload against speed.cloudflare.com, a live
// signal/latency monitor, and a saved results history.
// Rewrite of the original VSTEST001 (source lost).
//
// Controls
//   all screens: L/R switch screens, TRIANGLE exit (not START: PS+START is the screenshot combo)
//   TEST:    CROSS run, CIRCLE cancel / stop repeating, SQUARE 1 or 4 connections,
//            SELECT Mbps or MB/s, LEFT/RIGHT repeat interval, DOWN privacy mode
//   MONITOR: CROSS start, CIRCLE stop
//   HISTORY: UP/DOWN select, CROSS QR code of the selected run, hold SQUARE to clear
#include "common.h"
#include "qrcodegen.h"
#include <psp2/ctrl.h>
#include <psp2/power.h>
#include <psp2/io/fcntl.h>
#include <math.h>

#define GAUGE_MAX 50.0f   // Mbps
#define A0 (135.0f * (float)M_PI / 180.0f)
#define A1 (405.0f * (float)M_PI / 180.0f)

enum { SCR_TEST, SCR_MONITOR, SCR_HISTORY, SCR_COUNT };
static const char *const scr_names[SCR_COUNT] = { "TEST", "MONITOR", "HISTORY" };
static const int repeat_opts[] = { 0, 5, 15, 60 };

static int screen = SCR_TEST;
static int last_kind = SCR_TEST;     // which screen started the last run
static int hist_sel, hist_top;       // selection / first visible row, counted back from the newest
static int qr_open;
static unsigned clear_hold;          // frames SQUARE has been held on HISTORY
static SceUInt64 next_run_at;        // repeat mode: when the next automatic test starts (0 = none)
static wifi_t wifi;

#ifdef DEBUGLOG
void dlog(const char *m) {
    SceUID f = sceIoOpen("ux0:data/vst_log.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (f >= 0) { sceIoWrite(f, m, strlen(m)); sceIoWrite(f, "\n", 1); sceIoClose(f); }
}
#endif

// ---------------------------------------------------------------- formatting

static const char *unit_str(void) { return g.units ? "MB/s" : "Mbps"; }

static void fmt_speed(char *out, size_t n, float mbps) {
    float v = g.units ? mbps / 8 : mbps;
    snprintf(out, n, v < 10 ? "%.2f" : "%.1f", v);
}

static void fmt_duration(char *out, size_t n, float secs) {
    if (secs < 90) snprintf(out, n, "%.0f s", secs);
    else if (secs < 90 * 60) snprintf(out, n, "%.0f min", secs / 60);
    else snprintf(out, n, "%.1f h", secs / 3600);
}

// ---------------------------------------------------------------- shared chrome

static void draw_header(void) {
    text(32, 46, C_RED, 28, ">_");
    text(80, 46, C_WHITE, 28, "VITA");
    text(160, 46, C_RED, 28, "SPEED TEST");
    text(170 + text_width(28, "SPEED TEST"), 46, C_GREY, 14, "v" APP_VERSION);

    // tabs, right-aligned:  L  TEST  MONITOR  HISTORY  R
    int x = 928;
    x -= text_width(14, "R");
    text(x, 44, C_GREY, 14, "R");
    for (int i = SCR_COUNT - 1; i >= 0; i--) {
        int w = text_width(18, scr_names[i]);
        x -= w + 22;
        text(x, 44, i == screen ? C_RED : C_GREY_L, 18, scr_names[i]);
        if (i == screen) vita2d_draw_rectangle(x, 52, w, 3, C_RED);
    }
    text(x - 22 - text_width(14, "L"), 44, C_GREY, 14, "L");

    // info line: wifi left, settings right
    char buf[160];
    if (wifi.connected) {
        char dbm[16] = "";
        if (wifi.dbm) snprintf(dbm, sizeof(dbm), "  %d dBm", wifi.dbm);
        snprintf(buf, sizeof(buf), "%s  CH %d%s  %d%%", g.privacy ? "Wi-Fi" : wifi.ssid, wifi.channel, dbm, wifi.pct);
        text(32, 86, C_WHITE, 16, buf);
    } else {
        text(32, 86, C_RED, 16, "WI-FI NOT CONNECTED");
    }
    char rep[16];
    if (g.repeat_min) snprintf(rep, sizeof(rep), "%d min", g.repeat_min); else snprintf(rep, sizeof(rep), "off");
    char conn[4];
    snprintf(conn, sizeof(conn), "%d", g.streams);
    const char *kv[][2] = { { "PRIVACY", g.privacy ? "on" : "off" }, { "REPEAT", rep }, { "UNITS", unit_str() }, { "CONN", conn } };
    x = 928;
    for (int i = 0; i < 4; i++) {
        x -= text_width(16, kv[i][1]);
        text(x, 86, C_WHITE, 16, kv[i][1]);
        x -= text_width(14, kv[i][0]) + 8;
        text(x, 86, C_GREY_L, 14, kv[i][0]);
        x -= 22;
    }
    vita2d_draw_rectangle(32, 98, 896, 1, C_GREY);
}

static void draw_status(const char *msg, const char *det, unsigned mc, const char *hint1, const char *hint2) {
    vita2d_draw_rectangle(32, 458, 896, 1, C_GREY);
    text(32, 488, mc, 20, msg ? msg : "");
    if (det) text(32, 514, C_GREY_L, 16, det);
    text_r(928, 486, C_GREY_L, 14, hint1);
    text_r(928, 512, C_GREY_L, 14, hint2);
}

// ---------------------------------------------------------------- TEST screen

static float gauge_frac(float mbps) {
    if (mbps <= 0) return 0;
    float f = sqrtf(mbps / GAUGE_MAX);   // square-root scale: 1-30 Mbps gets most of the sweep
    return f > 1 ? 1 : f;
}

static void draw_gauge(float cx, float cy, float r, float val, int active, const char *label) {
    float w = 22;
    arc(cx, cy, r + 2, w + 18, 0, 1, RGBA8(0x30, 0x04, 0x08, 0x40), RGBA8(0x30, 0x04, 0x08, 0x40));
    arc(cx, cy, r, w, 0, 1, C_GREY, C_GREY);
    float f = gauge_frac(val);
    arc(cx, cy, r, w, 0, f, C_RED_D, C_RED);
    if (f > 0) arc(cx, cy, r, w * 2.0f, 0, f, RGBA8(0xED, 0x1C, 0x29, 0x18), RGBA8(0xED, 0x1C, 0x29, 0x28));

    // scale marks in the chosen unit (positions are always computed in Mbps)
    static const float mbps_marks[] = { 0, 1, 5, 10, 20, 30, 50 };
    static const float mbyte_marks[] = { 0, 0.25f, 0.5f, 1, 2, 4, 6 };
    const float *marks = g.units ? mbyte_marks : mbps_marks;
    for (int i = 0; i < 7; i++) {
        float a = A0 + (A1 - A0) * gauge_frac(g.units ? marks[i] * 8 : marks[i]);
        float ca = cosf(a), sa = sinf(a);
        float r0 = r - w / 2 - 6, r1 = r - w / 2 - 18;
        vita2d_draw_line(cx + r0 * ca, cy + r0 * sa, cx + r1 * ca, cy + r1 * sa, C_WHITE);
        vita2d_draw_line(cx + r0 * ca + 1, cy + r0 * sa, cx + r1 * ca + 1, cy + r1 * sa, C_WHITE);
        char lb[16];
        snprintf(lb, sizeof(lb), "%g", marks[i]);
        float rl = r - w / 2 - 42;
        text_c(cx + rl * ca, cy + rl * sa + 7, C_GREY_L, 16, lb);
    }

    float a = A0 + (A1 - A0) * f, L = r * 0.62f, bw = 7;
    float nx = -sinf(a), ny = cosf(a);
    tri(cx + nx * bw, cy + ny * bw, cx + L * cosf(a), cy + L * sinf(a), cx - nx * bw, cy - ny * bw,
        active ? C_WHITE : C_GREY_L);
    vita2d_draw_fill_circle(cx, cy, 16, C_RED);
    vita2d_draw_fill_circle(cx, cy, 12, C_INK);
    vita2d_draw_fill_circle(cx, cy, 6, C_RED);

    char big[16], unit[32];
    if (val > 0) fmt_speed(big, sizeof(big), val);
    else snprintf(big, sizeof(big), "--");
    text_c(cx, cy + r * 0.62f + 10, C_WHITE, 46, big);
    snprintf(unit, sizeof(unit), "%s%s%s", unit_str(), label ? "  " : "", label ? label : "");
    text_c(cx, cy + r * 0.62f + 36, C_GREY_L, 18, unit);
}

// verdict levels: 2 good, 1 ok, 0 poor
typedef struct { const char *what, *word; int level; } verdict_t;

static int verdicts(verdict_t *v) {
    float dl = g.dl_mbps, ul = g.ul_mbps, lat = g.lat_ms, jit = g.jit_ms, ld = g.loaded_ms;
    int n = 0;
    v[n++] = dl >= 5 ? (verdict_t){ "Web and YouTube", "Great", 2 }
           : dl >= 1.5f ? (verdict_t){ "Web and YouTube", "OK", 1 } : (verdict_t){ "Web and YouTube", "Slow", 0 };
    v[n++] = dl >= 20 ? (verdict_t){ "Game downloads", "Fast", 2 }
           : dl >= 6 ? (verdict_t){ "Game downloads", "OK", 1 } : (verdict_t){ "Game downloads", "Slow", 0 };
    v[n++] = (dl >= 10 && lat < 60 && jit < 20 && (ld < 0 || ld < 150)) ? (verdict_t){ "Remote Play / streaming", "Good", 2 }
           : (dl >= 5 && lat < 100) ? (verdict_t){ "Remote Play / streaming", "Playable", 1 }
           : (verdict_t){ "Remote Play / streaming", "Laggy", 0 };
    v[n++] = (lat < 50 && jit < 15) ? (verdict_t){ "Online games", "Great", 2 }
           : (lat < 100 && jit < 40) ? (verdict_t){ "Online games", "OK", 1 } : (verdict_t){ "Online games", "Laggy", 0 };
    v[n++] = ul >= 3 ? (verdict_t){ "Uploads and voice chat", "Good", 2 }
           : ul >= 1 ? (verdict_t){ "Uploads and voice chat", "OK", 1 } : (verdict_t){ "Uploads and voice chat", "Slow", 0 };
    return n;
}

// bufferbloat grade from how much the ping rises while the link is busy
static char bloat_grade(float idle, float loaded, unsigned *col) {
    float inc = loaded - idle;
    char gr = inc < 30 ? 'A' : inc < 60 ? 'B' : inc < 200 ? 'C' : inc < 400 ? 'D' : 'F';
    *col = gr <= 'B' ? C_OK : gr == 'C' ? C_AMBER : C_RED;
    return gr;
}

static void draw_summary(int x0, int y0) {
    int w = 488, h = 340;
    vita2d_draw_rectangle(x0, y0, w, h, C_PANEL);
    text(x0 + 16, y0 + 28, C_GREY_L, 18, "SUMMARY");
    char b[96];
    if (g.colo[0]) {
        snprintf(b, sizeof(b), "Cloudflare %s", g.colo);
        text_r(x0 + w - 16, y0 + 28, C_WHITE, 16, b);
    }
    if (!g.privacy && (g.city[0] || g.asn)) {
        char where[48] = "";
        if (g.city[0]) snprintf(where, sizeof(where), "%s%s%s", g.city, g.country[0] ? ", " : "", g.country);
        if (g.asn) snprintf(b, sizeof(b), "%s%snetwork AS%d", where, where[0] ? "   " : "", g.asn);
        else snprintf(b, sizeof(b), "%s", where);
        text_r(x0 + w - 16, y0 + 50, C_GREY_L, 14, b);
    }
    vita2d_draw_rectangle(x0 + 16, y0 + 62, w - 32, 1, C_GREY);

    verdict_t v[5];
    int n = verdicts(v);
    for (int i = 0; i < n; i++) {
        int y = y0 + 92 + i * 28;
        unsigned c = v[i].level == 2 ? C_OK : v[i].level == 1 ? C_AMBER : C_RED;
        vita2d_draw_fill_circle(x0 + 24, y - 6, 5, c);
        text(x0 + 40, y, C_WHITE, 16, v[i].what);
        text_r(x0 + w - 16, y, c, 16, v[i].word);
    }
    vita2d_draw_rectangle(x0 + 16, y0 + 226, w - 32, 1, C_GREY);

    text(x0 + 16, y0 + 254, C_GREY_L, 14, "PING UNDER LOAD");
    if (g.loaded_ms >= 0) {
        unsigned c;
        char gr = bloat_grade(g.lat_ms, g.loaded_ms, &c);
        if (g.loaded_ms >= 3000) snprintf(b, sizeof(b), "3000+ ms (timed out)");
        else snprintf(b, sizeof(b), "%.0f ms (+%.0f)", g.loaded_ms, fmaxf(0, g.loaded_ms - g.lat_ms));
        int gw = text_width(16, "grade X");
        text_r(x0 + w - 16 - gw - 14, y0 + 254, C_WHITE, 16, b);
        snprintf(b, sizeof(b), "grade %c", gr);
        text_r(x0 + w - 16, y0 + 254, c, 16, b);
    } else {
        text_r(x0 + w - 16, y0 + 254, C_GREY, 16, "not measured");
    }

    // how long typical Vita downloads take at this speed
    static const struct { const char *label; float gb; } sizes[] = { { "1 GB DOWNLOAD", 1.0f }, { "3.5 GB GAME", 3.5f } };
    for (int i = 0; i < 2; i++) {
        int y = y0 + 284 + i * 26;
        text(x0 + 16, y, C_GREY_L, 14, sizes[i].label);
        if (g.dl_mbps > 0) fmt_duration(b, sizeof(b), sizes[i].gb * 8000.0f / g.dl_mbps);
        else snprintf(b, sizeof(b), "--");
        text_r(x0 + w - 16, y, C_WHITE, 16, b);
    }
}

// readout card with a mini chart on the right; state 0 waiting, 1 active, 2 value, 3 failed
static void draw_card(int x, int y, const char *label, const char *val, const char *unit, const char *corner,
                      int state, float progress, const float *data, int n, int slots, int bars) {
    int w = 380, h = 100;
    vita2d_draw_rectangle(x, y, w, h, C_PANEL);
    vita2d_draw_rectangle(x, y, 4, h, state == 1 ? C_RED : state == 3 ? C_RED_D : C_GREY);
    if (state == 1) {
        vita2d_draw_rectangle(x, y + h - 3, w, 3, C_GREY);
        vita2d_draw_rectangle(x, y + h - 3, (int)(w * progress), 3, C_RED);
    }
    text(x + 22, y + 28, state == 1 ? C_RED : C_GREY_L, 18, label);
    if (corner) text_r(x + w - 16, y + 26, C_GREY_L, 14, corner);
    unsigned vc = state == 0 ? C_GREY : state == 3 ? C_RED : C_WHITE;
    int vw = text_width(44, val);
    text(x + 22, y + 82, vc, 44, val);
    if (unit) text(x + 30 + vw, y + 82, C_GREY_L, 18, unit);

    if (n > 0) {
        int cx = x + 214, cy = y + 40, cw = 150, ch = 44;
        float mx = 0;
        for (int i = 0; i < n; i++) if (data[i] > mx) mx = data[i];
        float vmax = nice_max(mx * 1.1f);
        vita2d_draw_rectangle(cx, cy + ch, cw, 1, C_GREY);
        if (bars) draw_bars(cx, cy, cw, ch, data, n, slots, vmax, state == 1 ? C_RED : C_GREY_L);
        else draw_series(cx, cy, cw, ch, data, n, slots, vmax, state == 1 ? C_RED : C_GREY_L,
                         RGBA8(0xED, 0x1C, 0x29, 0x30));
    }
}

static void draw_test_screen(void) {
    int ph = (last_kind == SCR_TEST) ? g.phase : PH_IDLE;
    float live = g.live_mbps;
    int active = ph == PH_DOWN || ph == PH_UP;

    if (ph == PH_DONE && !g.running) {
        draw_summary(32, 108);
    } else {
        // when idle the gauge keeps showing the last download result
        float gval = active ? live : (g.dl_mbps > 0 && ph != PH_LAT && ph != PH_DNS ? g.dl_mbps : 0);
        const char *lbl = ph == PH_UP ? "UPLOAD" : (ph == PH_DOWN || gval > 0) ? "DOWNLOAD" : NULL;
        draw_gauge(250, 298, 150, gval, active, lbl);
    }

    char v[24], corner[32];
    int st;
    // latency
    if (g.lat_ms >= 0) { snprintf(v, sizeof(v), "%.0f", g.lat_ms); st = 2; }
    else if (ph == PH_LAT) { snprintf(v, sizeof(v), "%d/%d", g.lat_round, LAT_ROUNDS); st = 1; }
    else if (g.lat_failed) { snprintf(v, sizeof(v), "FAILED"); st = 3; }
    else { snprintf(v, sizeof(v), "--"); st = 0; }
    if (g.lat_ms >= 0 && g.lat_lost) snprintf(corner, sizeof(corner), "jitter %.0f  lost %d", g.jit_ms, g.lat_lost);
    else if (g.lat_ms >= 0) snprintf(corner, sizeof(corner), "jitter %.0f ms", g.jit_ms);
    else corner[0] = 0;
    draw_card(548, 110, "LATENCY", v, st == 3 ? NULL : "ms", corner[0] ? corner : NULL,
              ph == PH_LAT ? 1 : st, g.progress, g.lat_samples, g.n_lat, LAT_ROUNDS, 1);

    // download
    if (g.dl_mbps >= 0) { fmt_speed(v, sizeof(v), g.dl_mbps); st = 2; }
    else if (g.dl_mbps == -2) { snprintf(v, sizeof(v), "FAILED"); st = 3; }
    else if (ph == PH_DOWN && live > 0) { fmt_speed(v, sizeof(v), live); st = 1; }
    else { snprintf(v, sizeof(v), "--"); st = 0; }
    if (ph == PH_DOWN) st = 1;
    corner[0] = 0;
    if (g.dl_peak > 0) { char p[16]; fmt_speed(p, sizeof(p), g.dl_peak); snprintf(corner, sizeof(corner), "peak %s", p); }
    draw_card(548, 224, "DOWNLOAD", v, st == 3 ? NULL : unit_str(), corner[0] ? corner : NULL,
              st, g.progress, g.dl_series, g.n_dl, g.n_dl > 48 ? g.n_dl : 48, 0);

    // upload
    if (g.ul_mbps >= 0) { fmt_speed(v, sizeof(v), g.ul_mbps); st = 2; }
    else if (g.ul_mbps == -2) { snprintf(v, sizeof(v), "FAILED"); st = 3; }
    else if (ph == PH_UP && live > 0) { fmt_speed(v, sizeof(v), live); st = 1; }
    else { snprintf(v, sizeof(v), "--"); st = 0; }
    if (ph == PH_UP) st = 1;
    corner[0] = 0;
    if (g.ul_peak > 0) { char p[16]; fmt_speed(p, sizeof(p), g.ul_peak); snprintf(corner, sizeof(corner), "peak %s", p); }
    draw_card(548, 338, "UPLOAD", v, st == 3 ? NULL : unit_str(), corner[0] ? corner : NULL,
              st, g.progress, g.ul_series, g.n_ul, g.n_ul > 48 ? g.n_ul : 48, 0);

    // status
    static char rep_msg[64];
    const char *msg, *det = NULL;
    unsigned mc = C_WHITE;
    if (g.running && last_kind != SCR_TEST) {
        msg = "Monitor is running - stop it on the MONITOR screen.";
    } else if (!g.running && next_run_at) {
        SceUInt64 now = now_us();
        int left = next_run_at > now ? (int)((next_run_at - now) / 1000000) : 0;
        snprintf(rep_msg, sizeof(rep_msg), "Next test in %d:%02d  (every %d min)", left / 60, left % 60, g.repeat_min);
        msg = rep_msg;
        mc = C_OK;
        det = "Repeat mode: keep the app open. CIRCLE stops it.";
    } else if (last_kind != SCR_TEST || ph == PH_IDLE) {
        msg = g.running ? g.msg : wifi.connected ? (g.msg && strstr(g.msg, "Cancelled") && last_kind == SCR_TEST ? g.msg
                                                     : "Ready. Press CROSS to start.")
                                                 : "Not connected to Wi-Fi.";
        det = wifi.connected ? "Vita Wi-Fi is 2.4 GHz only - expect tens of Mbps."
                             : "Connect in Settings > Network > Wi-Fi.";
    } else {
        msg = g.msg; det = g.detail;
        mc = ph == PH_FAIL ? C_RED : ph == PH_DONE ? C_OK : C_WHITE;
        if (ph == PH_DONE && !det) det = "Latency is best of 10. Results are kept on HISTORY.";
    }
    draw_status(msg, det, mc, g.running ? "CIRCLE cancel" : "CROSS run  SQUARE conn  SELECT units",
                "LEFT/RIGHT repeat  DOWN privacy  TRIANGLE exit");
}

// ---------------------------------------------------------------- MONITOR screen

static int unroll(const float *ring, float *out) {
    int n = g.mon_count, head = g.mon_head;
    int start = (head - n + MON_N) % MON_N;
    for (int i = 0; i < n; i++) out[i] = ring[(start + i) % MON_N];
    return n;
}

static void stats(const float *v, int n, float *mn, float *avg, float *mx, int *valid) {
    *mn = 1e9f; *mx = 0; *avg = 0; *valid = 0;
    for (int i = 0; i < n; i++) {
        if (v[i] < 0) continue;
        if (v[i] < *mn) *mn = v[i];
        if (v[i] > *mx) *mx = v[i];
        *avg += v[i]; (*valid)++;
    }
    if (*valid) *avg /= *valid; else *mn = 0;
}

static void draw_monitor_panel(int y, const char *title, const char *now, const char *stat,
                               const float *v, int n, float vmax, const char *scale) {
    int h = 166;
    vita2d_draw_rectangle(32, y, 896, h, C_PANEL);
    text(48, y + 28, C_GREY_L, 18, title);
    text(48 + text_width(18, title) + 16, y + 28, C_WHITE, 20, now);
    text_r(912, y + 28, C_GREY_L, 14, stat);
    int gx = 48, gy = y + 44, gw = 864, gh = h - 58;
    for (int i = 0; i <= 4; i++) vita2d_draw_rectangle(gx, gy + gh * i / 4, gw, 1, RGBA8(0x4D, 0x4A, 0x4F, 0x60));
    text(gx + 4, gy + 14, C_GREY, 14, scale);
    if (n > 0) draw_series(gx, gy, gw, gh, v, n, MON_N, vmax, C_RED, RGBA8(0xED, 0x1C, 0x29, 0x28));
    else text_c(480, gy + gh / 2 + 6, C_GREY, 16, "Press CROSS to start monitoring.");
}

static void draw_monitor_screen(void) {
    static float sig[MON_N], lat[MON_N];
    int mine = last_kind == SCR_MONITOR;
    int n = mine ? unroll(g.mon_sig, sig) : 0;
    unroll(g.mon_lat, lat);
    char now[48], st[96];
    float mn, av, mx;
    int valid;

    stats(sig, n, &mn, &av, &mx, &valid);
    if (n && sig[n - 1] >= 0) snprintf(now, sizeof(now), "%.0f%%", sig[n - 1]);
    else snprintf(now, sizeof(now), "--");
    if (wifi.connected && wifi.dbm) {
        size_t l = strlen(now);
        snprintf(now + l, sizeof(now) - l, "  %d dBm  CH %d", wifi.dbm, wifi.channel);
    }
    if (valid) snprintf(st, sizeof(st), "min %.0f  avg %.0f  max %.0f  (last %d s)", mn, av, mx, n);
    else st[0] = 0;
    draw_monitor_panel(108, "SIGNAL", now, st, sig, n, 100, "100%");

    stats(lat, n, &mn, &av, &mx, &valid);
    if (n && lat[n - 1] >= 0) snprintf(now, sizeof(now), "%.0f ms", lat[n - 1]);
    else snprintf(now, sizeof(now), n ? "lost" : "--");
    int sent = g.mon_sent, lost = g.mon_lost;
    if (mine && sent) snprintf(st, sizeof(st), "min %.0f  avg %.0f  max %.0f ms   lost %d/%d (%.1f%%)",
                               mn, av, mx, lost, sent, 100.0f * lost / sent);
    else st[0] = 0;
    float vmax = nice_max(mx > 50 ? mx * 1.1f : 50);
    char scale[16];
    snprintf(scale, sizeof(scale), "%.0f ms", vmax);
    draw_monitor_panel(284, "LATENCY", now, st, lat, n, vmax, scale);

    const char *msg, *det = NULL;
    unsigned mc = C_WHITE;
    if (g.running && last_kind != SCR_MONITOR) msg = "A speed test is running - see the TEST screen.";
    else if (mine && (g.running || g.phase == PH_FAIL)) {
        msg = g.msg; det = g.detail;
        if (g.phase == PH_FAIL) mc = C_RED;
    } else if (mine && g.msg && strstr(g.msg, "stopped")) msg = g.msg;
    else msg = wifi.connected ? "Press CROSS to start monitoring." : "Not connected to Wi-Fi.";
    if (!det) det = "Pings Cloudflare once a second. Red ticks = lost pings.";
    draw_status(msg, det, mc, g.running ? "CIRCLE stop" : "CROSS start", "TRIANGLE exit");
}

// ---------------------------------------------------------------- HISTORY screen

#define HIST_ROWS 8
#define HIST_BARS 30
#define CLEAR_HOLD_FRAMES 90

static uint8_t qr_code[qrcodegen_BUFFER_LEN_MAX], qr_tmp[qrcodegen_BUFFER_LEN_MAX];
static char qr_text[512];
static int qr_ok;

static void build_share_text(const hist_t *h) {
    char dl[16], ul[16], loaded[32] = "", dbm[16] = "", colo[24] = "";
    fmt_speed(dl, sizeof(dl), h->dl);
    fmt_speed(ul, sizeof(ul), h->ul);
    if (h->loaded >= 3000) snprintf(loaded, sizeof(loaded), "\nPing under load: 3000+ ms");
    else if (h->loaded >= 0) snprintf(loaded, sizeof(loaded), "\nPing under load: %.0f ms", h->loaded);
    if (h->dbm) snprintf(dbm, sizeof(dbm), ", %d dBm", h->dbm);
    if (h->colo[0]) snprintf(colo, sizeof(colo), " %s", h->colo);
    snprintf(qr_text, sizeof(qr_text),
             "Vita Speed Test v" APP_VERSION "\n%s\nDownload: %s %s\nUpload: %s %s\nPing: %.0f ms (jitter %.0f ms)%s\n"
             "Wi-Fi: %s, ch %d%s (%d%%)\nServer: Cloudflare%s, %d connection%s",
             h->when, dl, unit_str(), ul, unit_str(), h->lat, h->jit, loaded,
             g.privacy ? "hidden" : h->ssid, h->channel, dbm, h->pct, colo, h->streams, h->streams == 1 ? "" : "s");
    qr_ok = qrcodegen_encodeText(qr_text, qr_tmp, qr_code, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN,
                                 qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true);
}

static void draw_qr_overlay(void) {
    vita2d_draw_rectangle(0, 0, 960, 544, RGBA8(0, 0, 0, 0xD8));
    vita2d_draw_rectangle(40, 60, 880, 424, C_PANEL);
    vita2d_draw_rectangle(40, 60, 880, 3, C_RED);
    text(70, 100, C_WHITE, 20, "SHARE RESULT");
    text(70, 124, C_GREY_L, 14, "Scan with your phone's camera.");
    // the share text, line by line
    int y = 166;
    for (const char *p = qr_text; *p && y < 460; ) {
        const char *nl = strchr(p, '\n');
        int n = nl ? (int)(nl - p) : (int)strlen(p);
        char ln[80];
        snprintf(ln, sizeof(ln), "%.*s", n < 79 ? n : 79, p);
        text(70, y, y == 166 ? C_RED : C_WHITE, 16, ln);
        y += 30;
        p = nl ? nl + 1 : p + n;
    }
    if (!qr_ok) { text_c(720, 280, C_RED, 18, "Could not make QR code."); return; }
    int size = qrcodegen_getSize(qr_code);
    int area = 360, px = area / (size + 8);
    if (px < 1) px = 1;
    int total = (size + 8) * px, x0 = 900 - total, y0 = 272 - total / 2;
    vita2d_draw_rectangle(x0, y0, total, total, RGBA8(0xFF, 0xFF, 0xFF, 0xFF));
    for (int r = 0; r < size; r++)
        for (int c = 0; c < size; ) {   // one rectangle per horizontal run of dark modules
            if (!qrcodegen_getModule(qr_code, c, r)) { c++; continue; }
            int e = c;
            while (e < size && qrcodegen_getModule(qr_code, e, r)) e++;
            vita2d_draw_rectangle(x0 + (c + 4) * px, y0 + (r + 4) * px, (e - c) * px, px, RGBA8(0, 0, 0, 0xFF));
            c = e;
        }
    text_r(900, 470, C_GREY_L, 14, "CIRCLE or CROSS close");
}

static void draw_history_screen(void) {
    // chart: last HIST_BARS runs, download (red) and upload (grey) side by side
    int px = 32, py = 108, pw = 896, ph = 132;
    vita2d_draw_rectangle(px, py, pw, ph, C_PANEL);
    text(48, py + 26, C_GREY_L, 18, "LAST RUNS");
    text(190, py + 26, C_RED, 14, "DOWN");
    text(240, py + 26, C_GREY_L, 14, "UP");
    int n = hist_n < HIST_BARS ? hist_n : HIST_BARS;
    int first = hist_n - n;
    float mx = 0;
    for (int i = first; i < hist_n; i++) {
        if (hist[i].dl > mx) mx = hist[i].dl;
        if (hist[i].ul > mx) mx = hist[i].ul;
    }
    float vmax = nice_max((g.units ? mx / 8 : mx) * 1.1f);
    float vmax_mbps = g.units ? vmax * 8 : vmax;
    char scale[24];
    snprintf(scale, sizeof(scale), "%g %s", vmax, unit_str());
    text_r(912, py + 26, C_GREY, 14, scale);
    int gx = 48, gy = py + 38, gw = 864, gh = ph - 48;
    vita2d_draw_rectangle(gx, gy + gh, gw, 1, C_GREY);
    float slot = (float)gw / HIST_BARS;
    int sel_idx = hist_n - 1 - hist_sel;
    for (int i = 0; i < n; i++) {
        const hist_t *h = &hist[first + i];
        float x = gx + slot * i;
        float bw = slot * 0.36f;
        float dh = gh * fminf(h->dl / vmax_mbps, 1), uh = gh * fminf(h->ul / vmax_mbps, 1);
        if (first + i == sel_idx) vita2d_draw_rectangle(x, gy, slot * 0.92f, gh, RGBA8(0xFF, 0xFF, 0xFF, 0x10));
        vita2d_draw_rectangle(x + slot * 0.1f, gy + gh - dh, bw, dh, C_RED);
        vita2d_draw_rectangle(x + slot * 0.1f + bw + 1, gy + gh - uh, bw, uh, C_GREY_L);
    }
    if (!n) text_c(480, gy + gh / 2 + 6, C_GREY, 16, "No saved runs yet - finish a test on the TEST screen.");

    // table, newest first
    int ty = 266;
    char hdl[16], hul[16];
    snprintf(hdl, sizeof(hdl), "DOWN %s", unit_str());
    snprintf(hul, sizeof(hul), "UP %s", unit_str());
    static const int cx[] = { 48, 210, 360, 405, 505, 590, 690, 810 };
    const char *hdr[] = { "WHEN", "NETWORK", "CH", "SIGNAL", "PING", "LOADED", hdl, hul };
    for (int c = 0; c < 8; c++) text(cx[c], ty, C_GREY_L, 14, hdr[c]);
    vita2d_draw_rectangle(32, ty + 8, 896, 1, C_GREY);
    if (hist_sel >= hist_n) hist_sel = hist_n ? hist_n - 1 : 0;
    if (hist_sel < hist_top) hist_top = hist_sel;
    if (hist_sel >= hist_top + HIST_ROWS) hist_top = hist_sel - HIST_ROWS + 1;
    for (int r = 0; r < HIST_ROWS; r++) {
        int k = hist_top + r, i = hist_n - 1 - k;
        if (i < 0) break;
        const hist_t *h = &hist[i];
        int y = ty + 30 + r * 22;
        if (k == hist_sel) {
            vita2d_draw_rectangle(32, y - 16, 896, 22, RGBA8(0xED, 0x1C, 0x29, 0x38));
            vita2d_draw_rectangle(32, y - 16, 3, 22, C_RED);
        } else if (r % 2 == 0) {
            vita2d_draw_rectangle(32, y - 16, 896, 22, RGBA8(0x16, 0x0C, 0x0E, 0xA0));
        }
        char b[48];
        text(cx[0], y, C_WHITE, 16, h->when + 5);   // MM-DD HH:MM
        snprintf(b, sizeof(b), "%.14s", g.privacy ? "-" : h->ssid);
        text(cx[1], y, C_WHITE, 16, b);
        snprintf(b, sizeof(b), "%d", h->channel);
        text(cx[2], y, C_WHITE, 16, b);
        if (h->dbm) snprintf(b, sizeof(b), "%d%% %d", h->pct, h->dbm); else snprintf(b, sizeof(b), "%d%%", h->pct);
        text(cx[3], y, C_WHITE, 16, b);
        snprintf(b, sizeof(b), "%.0f ms", h->lat);
        text(cx[4], y, C_WHITE, 16, b);
        if (h->loaded >= 3000) snprintf(b, sizeof(b), "3000+");
        else if (h->loaded >= 0) snprintf(b, sizeof(b), "%.0f ms", h->loaded);
        else snprintf(b, sizeof(b), "--");
        text(cx[5], y, C_WHITE, 16, b);
        fmt_speed(b, sizeof(b), h->dl);
        text(cx[6], y, C_WHITE, 16, b);
        fmt_speed(b, sizeof(b), h->ul);
        text(cx[7], y, C_WHITE, 16, b);
    }
    if (hist_n > HIST_ROWS) {   // scroll bar
        int track = HIST_ROWS * 22, th = track * HIST_ROWS / hist_n;
        int maxtop = hist_n - HIST_ROWS;
        int ty0 = ty + 14 + (track - th) * hist_top / maxtop;
        vita2d_draw_rectangle(924, ty + 14, 3, track, C_PANEL);
        vita2d_draw_rectangle(924, ty0, 3, th, C_GREY_L);
    }

    char msg[64];
    const char *det = "Full log: ux0:data/VitaSpeedTest/history.csv";
    unsigned mc = C_WHITE;
    if (clear_hold) {
        snprintf(msg, sizeof(msg), "Keep holding SQUARE to clear all history...");
        mc = C_RED;
        vita2d_draw_rectangle(32, 456, (int)(896.0f * clear_hold / CLEAR_HOLD_FRAMES), 3, C_RED);
    } else {
        snprintf(msg, sizeof(msg), "%d run%s saved.", hist_n, hist_n == 1 ? "" : "s");
    }
    draw_status(msg, det, mc, "UP/DOWN select  CROSS QR code", "hold SQUARE clear  TRIANGLE exit");
    if (qr_open) draw_qr_overlay();
}

// ---------------------------------------------------------------- main

int main(void) {
    dlog("main");
    vita2d_init();
    vita2d_set_clear_color(C_INK);
    if (font_init("app0:assets/DejaVuSansMono-Bold.ttf") < 0) { vita2d_fini(); sceKernelExitProcess(0); return 0; }
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);

    g.phase = PH_IDLE; g.lat_ms = -1; g.dl_mbps = -1; g.ul_mbps = -1; g.loaded_ms = -1;
    settings_load();
    hist_load();
    g.msg = "Starting network...";

    vita2d_start_drawing(); vita2d_clear_screen(); draw_background(); draw_header();
    vita2d_end_drawing(); vita2d_swap_buffers();

    int net_ok = net_start() == 0;
    if (!net_ok) { g.phase = PH_FAIL; g.msg = "Network failed to start."; g.detail = "Try restarting the app / Vita Wi-Fi."; }

    unsigned prev = 0, frame = 0, held = 0;
    int was_running = 0;
    for (;; frame++) {
        SceCtrlData pad;
        sceCtrlPeekBufferPositive(0, &pad, 1);
        unsigned down = pad.buttons & ~prev;
        prev = pad.buttons;
        // auto-repeat for UP/DOWN in the history list
        unsigned nav = down & (SCE_CTRL_UP | SCE_CTRL_DOWN);
        if (pad.buttons & (SCE_CTRL_UP | SCE_CTRL_DOWN)) { if (++held > 20 && held % 4 == 0) nav = pad.buttons & (SCE_CTRL_UP | SCE_CTRL_DOWN); }
        else held = 0;

        if (down & SCE_CTRL_TRIANGLE) break;
        if (qr_open) {
            if (down & (SCE_CTRL_CIRCLE | SCE_CTRL_CROSS)) qr_open = 0;
            down = 0; nav = 0;
        }
        if (down & SCE_CTRL_LTRIGGER) screen = (screen + SCR_COUNT - 1) % SCR_COUNT;
        if (down & SCE_CTRL_RTRIGGER) screen = (screen + 1) % SCR_COUNT;
        if (down & SCE_CTRL_CIRCLE) {
            if (g.running) cancel_run();
            else if (next_run_at && screen == SCR_TEST) next_run_at = 0;
        }
        if (net_ok && !g.running) {
            if ((down & SCE_CTRL_CROSS) && screen == SCR_TEST) { last_kind = SCR_TEST; start_test(); }
            if ((down & SCE_CTRL_CROSS) && screen == SCR_MONITOR) { last_kind = SCR_MONITOR; next_run_at = 0; start_monitor(); }
        }
        if (screen == SCR_TEST && !g.running) {
            if (down & SCE_CTRL_SQUARE) { g.streams = g.streams == 1 ? 4 : 1; settings_save(); }
            if (down & SCE_CTRL_SELECT) { g.units ^= 1; settings_save(); }
            if (down & SCE_CTRL_DOWN) { g.privacy ^= 1; settings_save(); }
            if (down & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT)) {
                int i = 0;
                while (i < 3 && repeat_opts[i] != g.repeat_min) i++;
                i = (i + ((down & SCE_CTRL_RIGHT) ? 1 : 3)) % 4;
                g.repeat_min = repeat_opts[i];
                settings_save();
                // re-arm from now if a schedule was running
                next_run_at = next_run_at && g.repeat_min ? now_us() + (SceUInt64)g.repeat_min * 60000000ULL : 0;
            }
        }
        if (screen == SCR_HISTORY) {
            if ((nav & SCE_CTRL_DOWN) && hist_sel < hist_n - 1) hist_sel++;
            if ((nav & SCE_CTRL_UP) && hist_sel > 0) hist_sel--;
            if ((down & SCE_CTRL_CROSS) && hist_n) { build_share_text(&hist[hist_n - 1 - hist_sel]); qr_open = 1; }
            if ((pad.buttons & SCE_CTRL_SQUARE) && hist_n && !qr_open) {
                if (++clear_hold >= CLEAR_HOLD_FRAMES) { hist_clear(); hist_sel = hist_top = 0; clear_hold = 0; prev |= SCE_CTRL_SQUARE; }
            } else clear_hold = 0;
        } else clear_hold = 0;

        if (hist_pending) { hist_add(&hist_pending_rec); hist_pending = 0; hist_sel = hist_top = 0; }

        // repeat mode: schedule the next run when a test finishes, start it when due
        int running = g.running;
        if (was_running && !running && last_kind == SCR_TEST && g.repeat_min &&
            (g.phase == PH_DONE || g.phase == PH_FAIL))
            next_run_at = now_us() + (SceUInt64)g.repeat_min * 60000000ULL;
        if (!g.repeat_min) next_run_at = 0;
        if (next_run_at && !running && net_ok && now_us() >= next_run_at) {
            next_run_at = 0;
            last_kind = SCR_TEST;
            start_test();
        }
        was_running = g.running;

        if (frame % 60 == 0) wifi_read(&wifi);
        if (g.running || next_run_at) sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);

        vita2d_start_drawing();
        vita2d_clear_screen();
        draw_background();
        draw_header();
        if (screen == SCR_TEST) draw_test_screen();
        else if (screen == SCR_MONITOR) draw_monitor_screen();
        else draw_history_screen();
        vita2d_end_drawing();
        vita2d_swap_buffers();
    }

    if (g.running) {
        cancel_run();
        for (int i = 0; i < 300 && g.running; i++) sceKernelDelayThread(10000);
    }
    net_stop();
    font_fini();
    vita2d_fini();
    sceKernelExitProcess(0);
    return 0;
}
