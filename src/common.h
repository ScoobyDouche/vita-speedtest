// Vita Speed Test - shared declarations
#pragma once

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <vita2d.h>
#include <stdio.h>
#include <string.h>

#define CF_HOST "speed.cloudflare.com"
#define DATA_DIR "ux0:data/VitaSpeedTest"

#define MAX_STREAMS 4
#define LAT_ROUNDS 10
#define SERIES_MAX 128          // live speed samples per phase (250 ms each)
#define SERIES_STEP_US 250000
#define MON_N 120               // monitor history (one sample per second)
#define HIST_MAX 200

// palette (vita2d RGBA8 takes r,g,b,a)
#define C_RED    RGBA8(0xED, 0x1C, 0x29, 0xFF)
#define C_RED_D  RGBA8(0x8C, 0x08, 0x12, 0xFF)
#define C_INK    RGBA8(0x09, 0x05, 0x06, 0xFF)
#define C_GREY   RGBA8(0x4D, 0x4A, 0x4F, 0xFF)
#define C_GREY_L RGBA8(0x8A, 0x86, 0x8C, 0xFF)
#define C_WHITE  RGBA8(0xF5, 0xF2, 0xF2, 0xFF)
#define C_PANEL  RGBA8(0x16, 0x0C, 0x0E, 0xFF)
#define C_GRID   RGBA8(0xFF, 0x33, 0x40, 0x0C)
#define C_OK     RGBA8(0x5C, 0xD6, 0x7A, 0xFF)
#define C_AMBER  RGBA8(0xF2, 0xA6, 0x3B, 0xFF)

enum { PH_IDLE, PH_DNS, PH_LAT, PH_DOWN, PH_UP, PH_DONE, PH_FAIL, PH_MONITOR };

typedef struct {
    // run state (worker writes, UI reads)
    volatile int phase, running, cancel;
    volatile int socks[MAX_STREAMS + 1];   // sockets in use, for abort on cancel
    volatile float live_mbps, progress;
    volatile float lat_ms, jit_ms, dl_mbps, ul_mbps, dl_peak, ul_peak;   // <0 none, -2 failed
    volatile int lat_round, lat_failed, lat_lost;
    volatile float loaded_ms;           // median ping while downloading, <0 none
    char colo[8], city[32], country[4]; // from Cloudflare's response headers
    int asn;
    const char *volatile msg, *volatile detail;     // string literals or the static buffers below

    float lat_samples[LAT_ROUNDS];  volatile int n_lat;
    float dl_series[SERIES_MAX];    volatile int n_dl;
    float ul_series[SERIES_MAX];    volatile int n_ul;

    // monitor ring (oldest first after unrolling in the UI)
    float mon_sig[MON_N], mon_lat[MON_N];  // lat < 0 = lost
    volatile int mon_head, mon_count, mon_sent, mon_lost;

    // settings
    int streams;               // 1 or 4
    int units;                 // 0 Mbps, 1 MB/s
    int repeat_min;            // 0 off, else minutes between automatic tests
    int privacy;               // hide Wi-Fi name, city and network on screen and in QR codes
} state_t;

extern state_t g;

// wifi snapshot
typedef struct {
    int connected;
    char ssid[34], ip[16], bssid[18];
    int channel, pct, dbm;     // dbm negative, 0 = unknown
} wifi_t;
void wifi_read(wifi_t *w);

// nettest.c
int net_start(void);
void net_stop(void);
int wifi_connected(void);
void start_test(void);
void start_monitor(void);
void cancel_run(void);

// history.c
typedef struct {
    char when[24];             // "YYYY-MM-DD HH:MM"
    int streams;
    char ssid[34];
    int channel, pct, dbm;
    float lat, jit, dl, ul;
    float loaded;              // <0 unknown (older records)
    char colo[8];
} hist_t;
extern hist_t hist[HIST_MAX];
extern int hist_n;
extern hist_t hist_pending_rec;   // written by the test worker
extern volatile int hist_pending;  // main thread moves it into hist[]
void hist_load(void);
void hist_add(const hist_t *h);
void hist_clear(void);
void settings_load(void);
void settings_save(void);
void data_dir_make(void);

// text.c
int font_init(const char *path);
void font_fini(void);
int text_width(int size, const char *s);
void text(int x, int y, unsigned col, int size, const char *s);
void text_c(int cx, int y, unsigned col, int size, const char *s);
void text_r(int rx, int y, unsigned col, int size, const char *s);

// draw.c
void arc(float cx, float cy, float r, float w, float f0, float f1, unsigned c0, unsigned c1);
void tri(float x0, float y0, float x1, float y1, float x2, float y2, unsigned col);
void draw_background(void);
void draw_series(int x, int y, int w, int h, const float *v, int n, int slots, float vmax,
                 unsigned line, unsigned fill);
void draw_bars(int x, int y, int w, int h, const float *v, int n, int slots, float vmax, unsigned col);
float nice_max(float v);

static inline SceUInt64 now_us(void) { return sceKernelGetProcessTimeWide(); }

#ifdef DEBUGLOG
void dlog(const char *m);
#else
#define dlog(m) ((void)0)
#endif
