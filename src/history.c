// Results history (CSV) and settings, under ux0:data/VitaSpeedTest/.
#include "common.h"
#include <psp2/io/stat.h>
#include <psp2/io/fcntl.h>
#include <stdlib.h>

#define HIST_FILE DATA_DIR "/history.csv"
#define SET_FILE  DATA_DIR "/settings.txt"
#define HIST_HEADER "when,streams,ssid,channel,signal_pct,rssi_dbm,latency_ms,jitter_ms,down_mbps,up_mbps,loaded_latency_ms,cloudflare_colo\n"

hist_t hist[HIST_MAX];
int hist_n;

void data_dir_make(void) {
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(DATA_DIR, 0777);
}

static void hist_write_line(FILE *f, const hist_t *h) {
    fprintf(f, "%s,%d,%s,%d,%d,%d,%.1f,%.1f,%.2f,%.2f,%.1f,%s\n", h->when, h->streams, h->ssid, h->channel,
            h->pct, h->dbm, h->lat, h->jit, h->dl, h->ul, h->loaded, h->colo);
}

static int parse_line(char *ln, hist_t *h) {
    char *f[12];
    int n = 0;
    for (char *p = ln; n < 12; ) {
        f[n++] = p;
        char *c = strchr(p, ',');
        if (!c) break;
        *c = 0; p = c + 1;
    }
    if ((n != 10 && n != 12) || strlen(f[0]) != 16) return -1;   // 10 = v1.10 format
    memset(h, 0, sizeof(*h));
    snprintf(h->when, sizeof(h->when), "%s", f[0]);
    h->streams = atoi(f[1]);
    snprintf(h->ssid, sizeof(h->ssid), "%s", f[2]);
    h->channel = atoi(f[3]); h->pct = atoi(f[4]); h->dbm = atoi(f[5]);
    h->lat = strtof(f[6], NULL); h->jit = strtof(f[7], NULL);
    h->dl = strtof(f[8], NULL); h->ul = strtof(f[9], NULL);
    h->loaded = n == 12 ? strtof(f[10], NULL) : -1;
    if (n == 12) snprintf(h->colo, sizeof(h->colo), "%s", f[11]);
    return n == 12 ? 0 : 1;
}

void hist_load(void) {
    hist_n = 0;
    FILE *f = fopen(HIST_FILE, "r");
    if (!f) return;
    char ln[256];
    int total = 0, old = 0;
    while (fgets(ln, sizeof(ln), f)) {
        ln[strcspn(ln, "\r\n")] = 0;
        hist_t h;
        int r = parse_line(ln, &h);
        if (r < 0) continue;
        if (r == 1) old = 1;
        total++;
        if (hist_n == HIST_MAX) { memmove(hist, hist + 1, sizeof(hist_t) * (HIST_MAX - 1)); hist_n--; }
        hist[hist_n++] = h;
    }
    fclose(f);
    // rewrite when it has grown past 2x what we keep, or to upgrade older-format lines
    if ((total > HIST_MAX * 2 || old) && (f = fopen(HIST_FILE, "w"))) {
        fputs(HIST_HEADER, f);
        for (int i = 0; i < hist_n; i++) hist_write_line(f, &hist[i]);
        fclose(f);
    }
}

void hist_add(const hist_t *h) {
    hist_t c = *h;
    for (char *p = c.ssid; *p; p++) if (*p == ',' || *p == '\n' || *p == '\r') *p = ' ';
    if (hist_n == HIST_MAX) { memmove(hist, hist + 1, sizeof(hist_t) * (HIST_MAX - 1)); hist_n--; }
    hist[hist_n++] = c;
    data_dir_make();
    SceIoStat st;
    int fresh = sceIoGetstat(HIST_FILE, &st) < 0;
    FILE *f = fopen(HIST_FILE, "a");
    if (!f) return;
    if (fresh) fputs(HIST_HEADER, f);
    hist_write_line(f, &c);
    fclose(f);
}

void hist_clear(void) {
    hist_n = 0;
    sceIoRemove(HIST_FILE);
}

// settings.txt:  streams=1|4  units=mbps|mbytes  repeat=0|5|15|60  privacy=0|1
void settings_load(void) {
    g.streams = 1;
    g.units = 0;
    g.repeat_min = 0;
    g.privacy = 0;
    FILE *f = fopen(SET_FILE, "r");
    if (!f) return;
    char ln[128];
    while (fgets(ln, sizeof(ln), f)) {
        ln[strcspn(ln, "\r\n")] = 0;
        if (!strncmp(ln, "streams=", 8)) g.streams = atoi(ln + 8) >= 4 ? 4 : 1;
        else if (!strncmp(ln, "units=", 6)) g.units = !strcmp(ln + 6, "mbytes");
        else if (!strncmp(ln, "privacy=", 8)) g.privacy = atoi(ln + 8) != 0;
        else if (!strncmp(ln, "repeat=", 7)) {
            int m = atoi(ln + 7);
            g.repeat_min = (m == 5 || m == 15 || m == 60) ? m : 0;
        }
    }
    fclose(f);
}

void settings_save(void) {
    data_dir_make();
    FILE *f = fopen(SET_FILE, "w");
    if (!f) return;
    fprintf(f, "streams=%d\nunits=%s\nrepeat=%d\nprivacy=%d\n", g.streams, g.units ? "mbytes" : "mbps",
            g.repeat_min, g.privacy);
    fclose(f);
}
