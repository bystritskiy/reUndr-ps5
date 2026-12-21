/* reUndr PS5, MIT. DualSense adaptive triggers for player 1 in a race.
 *
 * L2 (brake) and R2 (throttle) get light resistance. Each gear change (up or
 * down, not to or from gear 0) kicks R2: a short strong low-frequency
 * vibration, then the normal effect again. With R2 Buzz above 0 (0 by
 * default) R2 also buzzes while the engine sits at its top rpm with the
 * throttle down; in a drag race at once from the shift point
 * (nfsu1_haptics_drag_shift(): the menu's Drag Shift Point) until the gear
 * changes. Everything else (front end, pause, port menu, option off) is off.
 *
 * scePadSetTriggerEffect(handle, param), no Sony header: the layout below is
 * one that works on a PS5 (FW 13.42). Only modes 0 off, 1 feedback {position,
 * strength 0..8} and 3 vibration {position, amplitude 0..8, frequency Hz},
 * position 0, one trigger per call.
 *
 * Called under input_ps5.c's lock (USB host and executor threads): no logs.
 * Until a non-off effect has been tried, the pad is never touched; after
 * that, off is re-sent every second while off is wanted. An effect counts as
 * sent only when the call succeeds; a failed one is tried again in 200 ms. */
#include "car_feedback.h"
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

extern int scePadSetTriggerEffect(int, const void *);
extern uint64_t recomp_now_ns(void);                    /* win32_compat.c */
extern int nfsu1_in_race(void) __attribute__((weak));   /* recomp_manual.c */
extern int nfsu1_haptics_drag_shift(void);              /* haptics_ps5.c: % of top rpm, 85..97 */

typedef struct {
    uint8_t mask, pad0[7];              /* 0x01 L2, 0x02 R2 */
    struct { uint32_t mode; uint8_t pad[4]; uint8_t data[48]; } cmd[2];
} TriggerParam;
_Static_assert(sizeof(TriggerParam) == 120, "scePadSetTriggerEffect param");
_Static_assert(offsetof(TriggerParam, cmd[0].mode) == 8 && offsetof(TriggerParam, cmd[0].data) == 16, "L2 command");
_Static_assert(offsetof(TriggerParam, cmd[1].mode) == 64 && offsetof(TriggerParam, cmd[1].data) == 72, "R2 command");

#define MS             1000000ull
#define CAR_STALE_NS   (400 * MS)       /* no stepping race frame this long: paused, held or out of the race */
#define BUZZ_HOLD_NS   (220 * MS)       /* top rpm this long before R2 buzzes (not at each upshift) */
#define RETRY_NS       (200 * MS)
#define OFF_REFRESH_NS (1000 * MS)
#define KICK_NS        (70 * MS)        /* R2 shift kick length */
#define KICK_HZ        20               /* under the 40 Hz buzz: 1-2 swings in 70 ms, a knock rather than a hum */
#define PORTS 2

typedef struct { uint8_t mode, amount, hz; } Effect;   /* mode 0 off, 1 feedback, 3 vibration */
typedef struct {
    int handle, connected, touched;     /* touched: an effect was tried; stays for the run */
    int valid[2];
    Effect sent[2];
    uint64_t sent_ns[2], retry_ns[2];
    int buzz;
    uint64_t top_since;
    int gear;                           /* last fresh gear; 0 also when unknown (out of the race, paused) */
    uint64_t kick_until;
    Effect kick;
} Port;

/* The port menu's Adaptive Triggers: recomp_manual.c sets it from the saved options at start (on by default). */
volatile int nfsu1_triggers_on;
static Port s_port[PORTS];
/* Failed calls per pad for the whole run (a reconnect clears Port, not these). */
static volatile int s_fails[PORTS], s_last_rc[PORTS];
/* What pad 1's triggers do now, for the log: 0 off, 1 resistance, 2 R2 buzz. */
static volatile int s_state[PORTS];
/* The latest shift kick per pad, for the log: count, gear from, gear to, amplitude. */
static volatile int s_kick_log[PORTS][4];
static pthread_once_t s_once = PTHREAD_ONCE_INIT;
static int s_allowed = 1;
static int s_trace;                     /* NFSU1_CAR_TRACE=1: log what the triggers do, not only failures */
#ifndef NFSU1_TRIGGERS_FILE
#define NFSU1_TRIGGERS_FILE "/data/reUndr/nfsu1_triggers.txt"
#endif
/* The port menu's rows as l2=, r2=, buzz=, kick= lines; a variable so the host test can point it elsewhere. */
const char *nfsu1_triggers_file = NFSU1_TRIGGERS_FILE;
/* L2 strength, R2 strength, buzz amplitude, shift kick strength, buzz Hz; the first four are the menu's rows
 * (written from the menu thread, read under the input lock). */
static volatile uint8_t s_tune[5] = { 4, 1, 0, 4, 40 };
#define TUNES 4                         /* menu rows */
static int s_tune_env;                  /* NFSU1_TRIGGERS_TUNE set: it wins, the rows are hidden */

static int clamp(long v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : (int)v; }

static void config(void)
{
    const char *e = getenv("NFSU1_TRIGGERS");
    s_allowed = !(e && e[0] == '0');    /* "0 # stuck" too: fail towards off */
    e = getenv("NFSU1_CAR_TRACE");
    s_trace = e && e[0] == '1';
    char line[64], key[16];
    int n;
    FILE *f = fopen(nfsu1_triggers_file, "r");
    while (f && fgets(line, sizeof line, f)) {      /* key=value; unknown keys and values out of range skipped */
        if (sscanf(line, "%15[^=]=%d", key, &n) != 2 || n < 0 || n > 8) continue;
        if (!strcmp(key, "l2")) s_tune[0] = (uint8_t)n;
        else if (!strcmp(key, "r2")) s_tune[1] = (uint8_t)n;
        else if (!strcmp(key, "buzz")) s_tune[2] = (uint8_t)n;
        else if (!strcmp(key, "kick")) s_tune[3] = (uint8_t)n;
    }
    if (f) fclose(f);
    /* l2,r2,buzz,hz,kick: hz kept 4th so older values still mean the same */
    const char *p = getenv("NFSU1_TRIGGERS_TUNE");
    static const int slot[5] = { 0, 1, 2, 4, 3 }, hi[5] = { 8, 8, 8, 255, 8 }, lo[5] = { 0, 0, 0, 1, 0 };
    s_tune_env = p && *p;
    for (int i = 0; p && *p && i < 5; i++) {
        char *end;
        long v = strtol(p, &end, 10);
        if (end != p) s_tune[slot[i]] = (uint8_t)clamp(v, lo[i], hi[i]);
        while (*end == ' ' || *end == '\t') end++;
        p = *end == ',' ? end + 1 : NULL;
    }
}

/* The port menu's rows: 0 L2 Resistance, 1 R2 Resistance, 2 R2 Buzz, 3 R2 Shift Kick (0..8). A change reaches the pad
 * at its next read (send() re-sends an effect that differs) and is kept in nfsu1_triggers_file. The menu thread, never under
 * input_ps5.c's lock (it writes a file and logs). */
int nfsu1_triggers_tune(int i)
{
    pthread_once(&s_once, config);
    return i >= 0 && i < TUNES ? s_tune[i] : 0;
}
int nfsu1_triggers_tune_shown(void)
{
    pthread_once(&s_once, config);
    return s_allowed && !s_tune_env;
}
void nfsu1_triggers_set_tune(int i, int v)
{
    if (i < 0 || i >= TUNES || !nfsu1_triggers_tune_shown() || clamp(v, 0, 8) == s_tune[i])
        return;
    s_tune[i] = (uint8_t)clamp(v, 0, 8);
    FILE *f = fopen(nfsu1_triggers_file, "w");
    if (f) {
        fprintf(f, "l2=%u\nr2=%u\nbuzz=%u\nkick=%u\n", s_tune[0], s_tune[1], s_tune[2], s_tune[3]);
        fclose(f);
        chmod(nfsu1_triggers_file, 0666);   /* replaceable by FTP, as the options */
    } else {
        fprintf(stderr, "[triggers] cannot write %s\n", nfsu1_triggers_file);
    }
    fprintf(stderr, "[triggers] tune L2 %u R2 %u buzz %u kick %u shift %.2f\n", s_tune[0], s_tune[1], s_tune[2],
            s_tune[3], nfsu1_haptics_drag_shift() / 100.0);
}

/* 0 when NFSU1_TRIGGERS=0: the port menu then hides its row. Says the setup once. */
int nfsu1_triggers_allowed(void)
{
    static int told;
    pthread_once(&s_once, config);
    if (!told) {
        told = 1;
        fprintf(stderr, "[triggers] %s; L2 %u, R2 %u, top-rpm buzz %u at %u Hz, shift kick %u%s\n",
                s_allowed ? "available" : "NFSU1_TRIGGERS=0: never used",
                s_tune[0], s_tune[1], s_tune[2], s_tune[4], s_tune[3],
                s_tune_env ? " (NFSU1_TRIGGERS_TUNE: menu rows hidden)" : "");
    }
    return s_allowed;
}

static void send(Port *p, int t, Effect e, uint64_t now)
{
    int same = p->valid[t] && !memcmp(&p->sent[t], &e, sizeof e);
    if (e.mode == 0 ? !p->touched || (same && now - p->sent_ns[t] < OFF_REFRESH_NS) : same)
        return;
    if (now < p->retry_ns[t])
        return;
    TriggerParam m;
    memset(&m, 0, sizeof m);
    m.mask = (uint8_t)(1u << t);
    m.cmd[t].mode = e.mode;
    m.cmd[t].data[1] = e.amount;        /* data[0]: position 0, from the start of the travel */
    m.cmd[t].data[2] = e.hz;
    p->touched = 1;
    int rc = scePadSetTriggerEffect(p->handle, &m);
    if (rc >= 0) {
        p->sent[t] = e;
        p->valid[t] = 1;
        p->sent_ns[t] = now;
        p->retry_ns[t] = 0;
    } else {
        p->valid[t] = 0;
        p->retry_ns[t] = now + RETRY_NS;
        s_fails[p - s_port]++;
        s_last_rc[p - s_port] = rc;
    }
}

static Effect feedback(uint8_t strength) { return (Effect){ strength ? 1 : 0, strength, 0 }; }

/* Each read of pad `port`, connected or not (under input_ps5.c's lock). */
void nfsu1_triggers_update(unsigned port, int handle, int connected, int menu_open, uint8_t r2)
{
    pthread_once(&s_once, config);
    if (port >= PORTS || !s_allowed)
        return;
    Port *p = &s_port[port];
    if (!connected || handle < 0) {
        p->connected = 0;
        return;
    }
    if (!p->connected || p->handle != handle) {     /* (re)connected: the pad's state is unknown */
        int touched = p->touched;
        memset(p, 0, sizeof *p);
        p->handle = handle;
        p->connected = 1;
        p->touched = touched;
    }
    uint64_t now = recomp_now_ns();
    const Nfsu1CarFeedback *f = &nfsu1_car_feedback;
    Effect want[2] = { { 0, 0, 0 }, { 0, 0, 0 } };
    int racing = port == 0 && nfsu1_triggers_on && !menu_open && nfsu1_in_race && nfsu1_in_race()
                 && f->car_count && (int64_t)(now - f->car_ns) < (int64_t)CAR_STALE_NS;
    if (racing) {
        float rpm = f->rpm, top = f->limiter;
        int drag = f->drag != 0;
        float shift = (float)nfsu1_haptics_drag_shift() / 100.0f;
        float on = drag ? shift : 0.95f, off = drag ? shift - 0.03f : 0.92f;
        if (!(rpm >= on * top && r2 >= 128))
            p->top_since = 0;
        else if (!p->top_since)
            p->top_since = now | 1;
        if (p->buzz)                    /* stops 3% under the start (a gear change) or with the throttle half up */
            p->buzz = rpm >= off * top && r2 >= 64;
        else                            /* drag: at once, it is the cue to shift */
            p->buzz = p->top_since && (drag || (int64_t)(now - p->top_since) >= (int64_t)BUZZ_HOLD_NS);
        want[0] = feedback(s_tune[0]);
        want[1] = p->buzz && s_tune[2] ? (Effect){ 3, s_tune[2], s_tune[4] } : feedback(s_tune[1]);
        int gear = f->gear;
        if (p->gear > 0 && gear > 0 && gear != p->gear && s_tune[3]) {
            /* row 1..8 -> amplitude 4..8: even the low rows are a felt knock */
            p->kick = (Effect){ 3, (uint8_t)(4 + s_tune[3] / 2), KICK_HZ };
            p->kick_until = now + KICK_NS;
            s_kick_log[port][1] = p->gear;
            s_kick_log[port][2] = gear;
            s_kick_log[port][3] = p->kick.amount;
            s_kick_log[port][0]++;
        }
        p->gear = gear;
    } else {
        p->buzz = 0;
        p->top_since = 0;
        p->gear = 0;
        p->kick_until = 0;
    }
    s_state[port] = !racing ? 0 : want[1].mode == 3 ? 2 : 1;   /* before the kick: it has its own log line */
    if (now < p->kick_until)
        want[1] = p->kick;
    send(p, 0, want[0], now);
    send(p, 1, want[1], now);
}

/* Outside the input lock, each presented frame: a failing call is logged
 * once, and again whenever its return code changes; with NFSU1_CAR_TRACE=1
 * each change of what the triggers do is one line. */
void nfsu1_triggers_report(void)
{
    static int told_rc[PORTS], told_state[PORTS], told_kick[PORTS];
    static const char *const name[] = { "off", "on (L2 and R2 resistance)", "R2 buzz (top rpm; in drag the shift point)" };
    for (unsigned i = 0; i < PORTS; i++) {
        int st = s_state[i];
        if (s_trace && st != told_state[i]) {
            told_state[i] = st;
            fprintf(stderr, "[triggers] pad %u %s\n", i + 1, name[st]);
        }
        int kicks = s_kick_log[i][0];
        if (s_trace && kicks != told_kick[i]) {    /* several between two frames: the latest one, with the count */
            told_kick[i] = kicks;
            fprintf(stderr, "[triggers] pad %u R2 shift kick #%d: gear %d -> %d, amplitude %d at %d Hz, %llu ms\n",
                    i + 1, kicks, s_kick_log[i][1], s_kick_log[i][2], s_kick_log[i][3], KICK_HZ,
                    (unsigned long long)(KICK_NS / MS));
        }
        int rc = s_last_rc[i];
        if (rc != told_rc[i]) {
            told_rc[i] = rc;
            fprintf(stderr, "[pad] triggers: scePadSetTriggerEffect on pad %u failed %d times, last rc 0x%08x\n",
                    i + 1, s_fails[i], (unsigned)rc);
        }
    }
}

/* Before input_ps5.c closes or gives up a handle: both triggers off. */
void nfsu1_triggers_release(unsigned port, int handle)
{
    pthread_once(&s_once, config);
    if (port >= PORTS || !s_allowed || handle < 0)
        return;
    Port *p = &s_port[port];
    if (p->touched) {
        TriggerParam m;
        for (int t = 0; t < 2; t++) {
            memset(&m, 0, sizeof m);
            m.mask = (uint8_t)(1u << t);
            scePadSetTriggerEffect(handle, &m);
        }
    }
    int touched = p->touched;
    memset(p, 0, sizeof *p);
    p->handle = -1;
    p->touched = touched;
}
