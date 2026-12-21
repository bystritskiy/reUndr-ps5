/* reUndr PS5, MIT. DualSense haptics: the title's rumble played as audio on the pad's actuators.
 *
 * A DualSense takes haptics from an AudioOut2 port of type 6 ("Vibration Output") bound to the pad's user:
 * 2 channels (left and right actuator), 48 kHz, float32, no gains.
 * This file owns that port, with a context and a thread of its own, so nothing here can stop the game's audio.
 * input_ps5.c and gear_pulse_ps5.c reach it through hooks that only write atomics: nothing blocks
 * under the input lock. While a pad's port plays, its motors get 0 and the pad runs in the haptics
 * vibration mode; when the port is off, closed or failed, mode 2 and the title's last motor bytes come back.
 * A pad gets haptics or rumble, never both. On by default: the port menu's Haptics row, or NFSU1_HAPTICS.
 *
 * Pad 1 feels the car (car_state_ps5.h) while the car is found: road, speed, skid, wheel spin, engine, landing,
 * impacts, nitrous, the gear tick; the title's own rumble is then not played. With no car (menus, loading,
 * modes the reader does not know) pad 1 plays the title's rumble as two bands at FALLBACK_W; pad 2 always does,
 * at full weight. The port menu open: silence. */
#include "audio_native.h"
#include "car_feedback.h"
#include "car_state_ps5.h"
#include "port_options.h"
#include <stddef.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

extern int scePadSetVibration(int, const void *);
extern int scePadSetVibrationMode(int, int);
extern volatile int nfsu1_vibration_pct;                 /* input_ps5.c: the port menu's Vibration */
extern int xa2_is_active(void) __attribute__((weak));   /* audio_ps5.c: the game's audio is up */
/* car_state_ps5.c. Weak: without it there is no car, only the rumble path. A weak reference does not pull the
 * object out of the archive, so tools/link.sh names it. */
extern int nfsu1_car_state_read(Nfsu1CarState *out) __attribute__((weak));

#ifndef HAPTICS_LOG
#define HAPTICS_LOG stderr              /* the event lines (nfsu1_haptics_report) */
#endif
#ifndef HAPTICS_FILE
#define HAPTICS_FILE "/data/reUndr/nfsu1_haptics.txt"   /* the menu row; nfsu1x_options.txt is the title's */
#endif
#define PORTS 2
#define GRAIN 256
#define RING 16                 /* PCM stays alive well past the depth-two queue, as audio_native.c */
#define RATE 48000.0f
#define TWO_PI 6.28318531f
#define LEGACY_MODE 2           /* input_ps5.c open_slot: "Compatible", scePadSetVibration */
#define LOW_HZ 55.0f            /* large motor: the body */
#define HIGH_HZ 180.0f          /* small motor: texture */
#define BAND_GAIN 0.5f
#define SMOOTH 0.00208f         /* one-pole, 10 ms */
#define LIMIT 0.95f
#define TAIL 144                /* 3 ms fade at the end of a shift tick */
#define FALLBACK_W 0.6f         /* the title's rumble on pad 1 while no car is found: mixed, so kept lower */

/* Car layers. Continuous ones stay low so events stand out, and speed is a finer grain, not a louder drone. */
#define C_MS(ms) (1.0f / ((ms) * 48.0f))  /* one-pole coefficient for a time constant in ms */
#define VMAX 70.0f              /* m/s (250 km/h): road texture at its cap */
#define ROAD_MAX 0.18f          /* rough surfaces: x sqrt(speed) */
#define ROAD_SMOOTH 0.05f       /* smooth ones (asphalt): in by 60 km/h, then grows only to this at VMAX */
#define ROAD_HZ 45.0f           /* 45 Hz, up to 60 Hz and 30 grains/s at VMAX */
#define BUMP_MAX 0.35f          /* surface 25, a road bump: one 45 ms thump on that side */
#define FAST_V 33.3f            /* 120 km/h: a fine 200 Hz grain starts */
#define FAST_FULL 75.0f
#define FAST_MAX 0.08f
#define SKID_MAX 0.45f          /* 80-140 Hz grain, on the sliding side */
#define SKID_HZ 110.0f
#define SLIP_MIN 1.5f           /* per-wheel slip (game units, ~m/s): nothing below, full at SLIP_FULL */
#define SLIP_FULL 8.0f
#define DRIFT_MIN 0.1f          /* rad */
#define DRIFT_FULL 0.6f
#define AIR_ENGINE 0.6f         /* the engine in the air (free revs): this much of its ground level */
#define SPIN_MAX 0.35f          /* buzz at 3x the wheel's turn rate, 30-160 Hz */
#define WHEEL_R 0.33f           /* m. shortcut: one radius for every car, until the reader gives one */
#define SPIN_MIN 2.0f           /* m/s of wheel surface over ground speed */
#define SPIN_FULL 15.0f
#define ENGINE_MAX 0.06f        /* x throttle; x1.5 near rpm_max */
#define NOS_MAX 0.2f
#define EVENT_MAX 0.9f
#define LAND_MIN 0.2f           /* s in the air: shorter (kerb hops) is no landing */
#define IMPACT_MIN 0.7f         /* m/s lost: smaller is no impact; IMPACT_BIG and up is the big one */
#define IMPACT_BIG 6.0f
#define IMPACT_GAIN 1.3f        /* impacts only, x Vibration: a big hit clips at the limit from Vibration ~70 */
#define TITLE_HIT_MIN 2.0f      /* the title's Impact effect level (range 2..60); TITLE_HIT_BIG and up is big. guess */
#define TITLE_HIT_BIG 25.0f
#define SHOCK_MIN 4.0f          /* the title's Shock Bottom level (1..10) taken as a landing. guess */
#define GRIND_MAX 0.5f
#define DUCK 0.5f               /* continuous layers under a landing */
#define HIT_DUCK 0.03f          /* everything else under an impact */

enum { L_ROAD = 1, L_SPEED = 2, L_SKID = 4, L_SPIN = 8, L_ENGINE = 16, L_LANDING = 32, L_IMPACT = 64,
       L_NITROUS = 128, L_SHIFT = 256, L_RUMBLE = 512, L_TITLE = 1024, L_DRAG = 2048, L_ALL = 4095 };
static const char *const kLayer[] = { "road", "speed", "skid", "spin", "engine", "landing", "impact", "nitrous",
                                      "shift", "rumble", "title", "drag" };

/* One-shot envelopes: seconds, amplitude. */
typedef struct { float t, a; } Key;
static const Key kLanding[] = { {0, 0.5f}, {0.075f, 0.5f}, {0.08f, 0}, {0.15f, 0}, {0.155f, 1}, {0.2f, 1}, {0.25f, 0} };
/* Impacts: a short hard thud (a pitch sweep feels like a whizz). One pitch in the actuator's strong band, full scale
 * from the first sample for one cycle, then a fast exponential fall; 60 ms for the smallest, 120 ms for a big one.
 * The shape is impact_sample's own: kThud only marks the one-shot as playing. */
static const Key kThud[] = { {0, 1} };
#define HIT_HZ 100.0f
#define HIT_HOLD 0.01f          /* s at full scale: one cycle */
#define HIT_LEN0 0.06f          /* s, at IMPACT_MIN .. HIT_LEN1 at IMPACT_BIG and up */
#define HIT_LEN1 0.12f
/* Side (left hit left hand, right right, front/rear both): |impact_lat| up to HIT_CENTRE both alike, from
 * HIT_SIDE the far hand gets HIT_FAR, a straight pan between. */
#define HIT_CENTRE 0.2f
#define HIT_SIDE 0.7f
#define HIT_FAR 0.1f
static const Key kBump[] = { {0, 0}, {0.005f, 1}, {0.045f, 0} };

/* The gear-change tick: a decaying downward chirp, felt in both hands, not a knock. */
typedef struct { float ms, f0, f1, peak, attack_ms, tau_ms, rough; } ShiftShape;
enum { TICK_NORMAL, TICK_DRAG, TICK_EARLY, TICK_LATE };
static const ShiftShape kShift[4] = {
    { 70, 130, 80, 0.7f, 0.5f, 22, 0 },     /* every change: a low clunk */
    { 40, 250, 150, 0.85f, 1, 12, 0 },      /* drag, shifted in the window: crisp and full */
    { 25, 160, 120, 0.50f, 3, 6, 0 },       /* drag, early: duller, shorter. guess */
    { 40, 120, 90, 0.85f, 1, 12, 0.7f },    /* drag, late (over-rev): rough. guess */
};
/* The clutch gap of a normal change: engine, road and speed drop to CLUTCH from the clunk
 * on (3 ms), stay there CLUTCH_MS, then come back (10 ms one-pole, ~30 ms). Not in drag. */
#define CLUTCH 0.25f
#define CLUTCH_MS 50

/* Drag (the car's drag flag, pad 1): the engine over the whole rpm range, a "shift now" cue in the window, a buzz
 * above it. The window is drag_window(). */
#define DRAG_SHIFT_DEFAULT 91   /* % of rpm_max: its low end */
#define DRAG_HI 0.97f
#define DRAG_HZ_LO 40.0f        /* engine pitch at rpm 0 .. rpm_max */
#define DRAG_HZ_HI 220.0f
#define DRAG_ENGINE_MAX 0.15f   /* at rpm_max, full throttle; from 0.3 of it at idle */
#define CUE_HZ 12.0f            /* shift-now ticks a second */
#define CUE_CARRIER 160.0f      /* the actuator's strong band */
#define CUE_AMP 0.3f
#define CUE_TAU_MS 4.0f
#define OVERREV_AMP 0.3f
#define RPM_HIST 32             /* grains of rpm kept (170 ms): a shift is graded on the peak before it */

/* Settings: env once at the first hook, the menu row live. */
static int s_env_on = -1;               /* NFSU1_HAPTICS: -1 unset, the menu decides */
static int s_fmt_s16, s_port_type = 6, s_pad_mode = 1, s_probe;   /* probe 1 tones, 2 pad speaker */
static int s_shift = 3;                /* tick: 0 none, 1 normal, 2 drag, 3 drag style in drag races */
static _Atomic int s_layers = L_ALL;   /* NFSU1_HAPTICS_LAYERS; an effect row moved in the menu turns its layer on */
static int s_swap_lr;
static int s_impact_flip;                   /* NFSU1_HAPTICS_IMPACT_FLIP: the reader's impact side the other way */
static float s_gain = 1.0f;                 /* NFSU1_HAPTICS_GAIN, on top of the strength */
static float s_drag_lo, s_drag_hi;          /* NFSU1_HAPTICS_DRAG_SHIFT */
static int s_trace;                         /* NFSU1_CAR_TRACE=1: the event lines and the ten-second peaks */
static int s_drag_env;                      /* NFSU1_HAPTICS_DRAG_SHIFT set: the window is its, not the menu's */
/* The port menu's Drag Shift Point, % of rpm_max (85..97): the window's low end here and R2's buzz (triggers_ps5.c). */
static _Atomic int s_drag_pct = DRAG_SHIFT_DEFAULT;
/* The port menu's effect rows, 0..200% each (x the strength), in nfsu1_haptics.txt as key=percent. In menu order. */
enum { E_ROAD_SMOOTH, E_ROAD_ROUGH, E_BUMPS, E_SPEED, E_SKID, E_SPIN, E_ENGINE, E_SHIFT, E_CUE, E_LANDING, E_IMPACT,
       E_NITROUS, E_RUMBLE, E_COUNT };
static const struct { const char *key, *name; int layer; } kFx[E_COUNT] = {
    { "road_smooth", "Road (smooth)", L_ROAD }, { "road_rough", "Road (rough)", L_ROAD },
    { "road_bumps", "Road Bumps", L_ROAD }, { "speed", "Speed", L_SPEED }, { "skid", "Skid", L_SKID },
    { "spin", "Wheel Spin", L_SPIN }, { "engine", "Engine", L_ENGINE }, { "shift", "Gear Shift", L_SHIFT },
    { "drag_cue", "Drag Shift Cue", L_DRAG }, { "landing", "Landing", L_LANDING }, { "impact", "Impact", L_IMPACT },
    { "nitrous", "Nitrous", L_NITROUS }, { "rumble", "Title Rumble", L_RUMBLE },
};
_Static_assert(E_COUNT == NFSU1_HAPTICS_EFFECTS, "port_options.h: one menu row per effect");
static _Atomic int s_fx_pct[E_COUNT];
/* An effect's weight: its row, 0 while its layer is off. */
static float fx(int e) { return atomic_load(&s_layers) & kFx[e].layer ? (float)atomic_load(&s_fx_pct[e]) / 100.0f : 0.0f; }
/* The port menu's Haptics Strength, in percent: everything on the haptics path, before the knee and the limit. */
static const int kStrengthPct[] = { 50, 100, 150, 200, 300, 400 };
#define STRENGTH_DEFAULT 200
static _Atomic int s_strength = STRENGTH_DEFAULT;
static int strength_index(int pct)
{
    for (int n = 0; n < (int)(sizeof kStrengthPct / sizeof *kStrengthPct); n++)
        if (kStrengthPct[n] == pct) return n;
    return -1;
}
static _Atomic int s_menu_on = 1;
static pthread_once_t s_once = PTHREAD_ONCE_INIT;

/* Written by the hooks, read by the thread (and the reverse for s_live). */
static _Atomic int s_want[PORTS] = { -1, -1 };      /* the pad's user, -1 none */
static _Atomic unsigned s_bind_gen[PORTS];          /* each bind reopens and clears a failure */
static _Atomic uint32_t s_motor[PORTS];             /* title's large << 16 | small, before Vibration */
static _Atomic int s_live[PORTS];                   /* open number while haptics play, else 0 */
static _Atomic unsigned s_shift_seq;
static _Atomic int s_shift_strong;
static _Atomic int s_menu_open;
static _Atomic int s_mode_failed[PORTS];            /* the pad refused the haptics vibration mode */
static _Atomic uint64_t s_p2_ns;                    /* the title's last rumble for pad 2: a second player plays */

/* The input side, only under input_ps5.c's lock. */
typedef struct { int handle, seen; uint8_t legacy[2]; } PadSide;
static PadSide s_pad[PORTS] = { { .handle = -1 }, { .handle = -1 } };

/* The thread's own. */
typedef struct {
    AudioPort port;
    uintptr_t user_handle;
    int open_user, speaker, channels, failed, closing;
    unsigned bind_gen, shift_seen;
    float amp_lo, amp_hi, ph_lo, ph_hi;
    int shift_len, shift_left, shift_att, shift_raw;    /* raw: the normal click, not through the knee */
    float shift_env, shift_peak, shift_decay, shift_ph, shift_w, shift_dw, shift_rough;
    long probe_pos;                     /* samples into the probe or the beep, -1 none */
    float probe_ph, peak_l, peak_r;
    float ring[RING][GRAIN * 2];        /* float-sized whatever the format */
} Out;
static Out s_out[PORTS] = { { .open_user = -1, .probe_pos = -1 }, { .open_user = -1, .probe_pos = -1 } };
static AudioContext s_ctx;
static void *s_ctx_mem;
static int s_ctx_state;                 /* 0 not yet, 1 live, -1 failed for good */
static int s_open_count, s_enabled_seen, s_probe_done, s_speaker_done;
static unsigned s_ring, s_grains, s_early;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Split screen: pad 2 bound and the title rumbling it in the last 30 s. An idle second pad is not a player.
 * shortcut: a player 2 with the title's Vibration off counts as none; use the car manager's count when exposed. */
static int two_players(void)
{
    uint64_t t = atomic_load(&s_p2_ns);
    return atomic_load(&s_want[1]) >= 0 && t && now_ns() - t < 30000000000ull;
}

static int enabled(void) { return s_env_on >= 0 ? s_env_on : atomic_load(&s_menu_on); }

/* NFSU1_HAPTICS_LAYERS: "road,skid" plays only those; "-engine,-speed" all but those. Unknown names are logged. */
static int parse_layers(const char *v)
{
    int m = L_ALL;
    for (int pass = 0; pass < 2; pass++)
        for (const char *t = v; *t; t += *t == ',') {
            size_t n = strcspn(t, ","), off = *t == '-';
            int bit = 0;
            for (int b = 0; b < (int)(sizeof kLayer / sizeof *kLayer); b++)
                if (n - off == strlen(kLayer[b]) && !strncmp(t + off, kLayer[b], n - off)) bit = 1 << b;
            if (pass == 0 && n && !off) m = 0;              /* a plain name: start from none */
            if (pass == 1 && n && !bit) fprintf(stderr, "[PS5 haptics] unknown layer '%.*s'\n", (int)n, t);
            if (pass == 1) m = off ? m & ~bit : m | bit;
            t += n;
        }
    return m;
}

static void settings(void)
{
    const char *v;
    char *end;
    if ((v = getenv("NFSU1_HAPTICS")) && (v[0] == '0' || v[0] == '1') && !v[1]) s_env_on = v[0] - '0';
    s_fmt_s16 = (v = getenv("NFSU1_HAPTICS_FMT")) && !strcmp(v, "s16");
    if ((v = getenv("NFSU1_HAPTICS_PORT"))) {
        long n = strtol(v, &end, 10);
        if (end != v && !*end && n >= 0 && n <= 7) s_port_type = (int)n;
        else fprintf(stderr, "[PS5 haptics] NFSU1_HAPTICS_PORT='%s' ignored: port type 6\n", v);
    }
    if ((v = getenv("NFSU1_HAPTICS_MODE")) && atoi(v) >= 1 && atoi(v) <= 3) s_pad_mode = atoi(v);
    if ((v = getenv("NFSU1_HAPTICS_SHIFT")) && v[0] >= '0' && v[0] <= '2' && !v[1]) s_shift = v[0] - '0';
    v = getenv("NFSU1_HAPTICS_PROBE");
    s_probe = !v ? 0 : !strcmp(v, "spk") ? 2 : !strcmp(v, "1");
    if (s_probe == 1 && s_env_on < 0) s_env_on = 1;
    if ((v = getenv("NFSU1_HAPTICS_LAYERS"))) s_layers = parse_layers(v);
    if ((v = getenv("NFSU1_HAPTICS_GAIN"))) {
        float g = strtof(v, &end);
        if (end != v && !*end && g >= 0.0f && g <= 4.0f) s_gain = g;
    }
    s_swap_lr = (v = getenv("NFSU1_HAPTICS_SWAP_LR")) && !strcmp(v, "1");
    s_impact_flip = (v = getenv("NFSU1_HAPTICS_IMPACT_FLIP")) && !strcmp(v, "1");
    if ((v = getenv("NFSU1_HAPTICS_DRAG_SHIFT"))) {
        float lo, hi;
        char extra;
        if (sscanf(v, "%f,%f%c", &lo, &hi, &extra) == 2 && lo > 0.0f && lo < hi && hi <= 1.2f) {
            s_drag_lo = lo; s_drag_hi = hi; s_drag_env = 1;
        } else {
            fprintf(stderr, "[PS5 haptics] NFSU1_HAPTICS_DRAG_SHIFT='%s' ignored (lo,hi as 0.91,0.97)\n", v);
        }
    }
    s_trace = (v = getenv("NFSU1_CAR_TRACE")) && v[0] == '1';
    int on = 1, pct = STRENGTH_DEFAULT, n, fxp[E_COUNT], drag = DRAG_SHIFT_DEFAULT;
    for (int e = 0; e < E_COUNT; e++) fxp[e] = 100;
    char line[64], key[32];
    FILE *f = fopen(HAPTICS_FILE, "r");
    if (f) {        /* key=value lines; unknown keys and bad values are skipped */
        while (fgets(line, sizeof line, f)) {
            const char *l = strncmp(line, "\xEF\xBB\xBF", 3) ? line : line + 3;   /* a BOM from a Windows editor */
            if (sscanf(l, "%31[^=]=%d", key, &n) != 2) continue;
            if (!strcmp(key, "haptics")) on = n;
            else if (!strcmp(key, "strength") && strength_index(n) >= 0) pct = n;
            else if (!strcmp(key, "drag_shift") && n >= 85 && n <= 97) drag = n;
            else
                for (int e = 0; e < E_COUNT; e++)
                    if (!strcmp(key, kFx[e].key) && n >= 0 && n <= 200) fxp[e] = n;
        }
        fclose(f);
    }
    atomic_store(&s_menu_on, on == 1);
    atomic_store(&s_strength, pct);
    for (int e = 0; e < E_COUNT; e++) atomic_store(&s_fx_pct[e], fxp[e]);
    atomic_store(&s_drag_pct, drag);
    fprintf(stderr, "[PS5 haptics] %s (%s) port_type=%d fmt=%s pad_mode=%d shift=%s probe=%s\n",
            enabled() ? "on" : "off", s_env_on >= 0 ? "env" : "menu", s_port_type, s_fmt_s16 ? "s16" : "float",
            s_pad_mode, (const char *[]){ "off", "normal", "drag", "auto" }[s_shift],
            s_probe == 2 ? "spk" : s_probe ? "1" : "off");
    fprintf(stderr, "[PS5 haptics] layers=%x gain=%.2f swap_lr=%d impact_flip=%d car_reader=%s\n", (unsigned)s_layers,
            s_gain, s_swap_lr, s_impact_flip, nfsu1_car_state_read ? "yes" : "none (rumble path only)");
    fprintf(stderr, "[PS5 haptics] strength %d%% (gain x%g)\n", pct, s_gain);
    char all[320];
    int len = 0;
    for (int e = 0; e < E_COUNT && len < (int)sizeof all; e++)
        len += snprintf(all + len, sizeof all - (size_t)len, " %s %d%%", kFx[e].key, (int)(fx(e) * 100.0f + 0.5f));
    fprintf(stderr, "[PS5 haptics] effects:%s\n", all);
    if (s_drag_env) fprintf(stderr, "[PS5 haptics] drag shift window %.2f-%.2f of rpm_max (env)\n", s_drag_lo, s_drag_hi);
    else fprintf(stderr, "[PS5 haptics] drag shift %.2f\n", drag / 100.0);
}

/* The drag window: NFSU1_HAPTICS_DRAG_SHIFT, else the menu's Drag Shift Point up to DRAG_HI (3% wide at least). */
static void drag_window(float *lo, float *hi)
{
    if (s_drag_env) { *lo = s_drag_lo; *hi = s_drag_hi; return; }
    *lo = (float)atomic_load(&s_drag_pct) / 100.0f;
    *hi = fmaxf(DRAG_HI, *lo + 0.03f);
}

static void *thread_main(void *unused);
static pthread_once_t s_thread_once = PTHREAD_ONCE_INIT;
static void thread_start(void)
{
#ifndef HAPTICS_TEST
    pthread_t t;
    if (pthread_create(&t, NULL, thread_main, NULL) == 0) pthread_detach(t);
    else fprintf(stderr, "[PS5 haptics] no thread; rumble stays\n");
#endif
}
static void kick(void)
{
    if (enabled() || s_probe) pthread_once(&s_thread_once, thread_start);
}

/* ── Hooks (input_ps5.c, under its lock; gear_pulse_ps5.c; the port menu) ── */

/* A pad's user at each connect, -1 at each disconnect, logout or shutdown. */
void nfsu1_haptics_bind(unsigned port, int user)
{
    pthread_once(&s_once, settings);
    if (port >= PORTS) return;
    atomic_store(&s_want[port], user >= 0 && user != 255 ? user : -1);
    atomic_store(&s_mode_failed[port], 0);
    if (atomic_load(&s_want[port]) < 0) {   /* gone: its old motor bytes must not reach the next pad */
        s_pad[port] = (PadSide){ .handle = -1 };
        if (port == 1) atomic_store(&s_p2_ns, 0);
    }
    atomic_fetch_add(&s_bind_gen[port], 1);
    if (user >= 0) kick();
}

/* The title's motor speeds (before Vibration) and the bytes the pad got for them. 1: haptics play them. */
int nfsu1_haptics_motors(unsigned port, unsigned large, unsigned small, const uint8_t legacy[2])
{
    if (port >= PORTS) return 0;
    atomic_store(&s_motor[port], (large & 0xFFFFu) << 16 | (small & 0xFFFFu));
    memcpy(s_pad[port].legacy, legacy, 2);
    if (port == 1 && (large | small)) atomic_store(&s_p2_ns, now_ns());
    return atomic_load(&s_live[port]) != 0 && !atomic_load(&s_mode_failed[port]);
}

/* Each read of a pad: the vibration mode follows the port (re-applied on a new handle), and on the way back
 * to rumble the title's last motor bytes go out again (it sends only changes, so a steady rumble would stay off). */
void nfsu1_haptics_update(unsigned port, int handle, int menu_open)
{
    static const uint8_t stop[2];
    pthread_once(&s_once, settings);
    if (port >= PORTS || handle < 0) return;
    PadSide *p = &s_pad[port];
    int live = atomic_load(&s_live[port]);
    if (port == 0) atomic_store(&s_menu_open, menu_open != 0);
    if (atomic_load(&s_mode_failed[port])) live = 0;
    if (live && (live != p->seen || handle != p->handle)) {
        int rc = scePadSetVibrationMode(handle, s_pad_mode);
        fprintf(stderr, "[PS5 haptics] pad %u haptics: vibration mode %d rc=%x\n", port + 1, s_pad_mode, (unsigned)rc);
        if (rc < 0) {                   /* the pad will not take it: rumble now, the thread closes the port */
            atomic_store(&s_mode_failed[port], 1);
            live = 0;
            p->seen = 1;                /* through the rumble path below */
        } else {
            scePadSetVibration(handle, stop);
        }
    }
    if (!live && p->seen) {
        int rc = scePadSetVibrationMode(handle, LEGACY_MODE);
        scePadSetVibration(handle, p->legacy);
        fprintf(stderr, "[PS5 haptics] pad %u rumble: vibration mode %d rc=%x, motors %02x %02x\n", port + 1,
                LEGACY_MODE, (unsigned)rc, p->legacy[0], p->legacy[1]);
    }
    p->seen = live;
    p->handle = handle;
}

/* A gear change on pad `port` in a drag race or not (gear_pulse_ps5.c). 1: haptics have it, no motor knock. */
int nfsu1_haptics_shift(unsigned port, int drag)
{
    if (port >= PORTS || !atomic_load(&s_live[port])) return 0;
    /* Pad 1 only, and not in split screen: both cars feed the one gear value there. */
    if (port == 0 && s_shift && !two_players()) {
        atomic_store(&s_shift_strong, s_shift == 2 || (s_shift == 3 && drag));
        atomic_fetch_add(&s_shift_seq, 1);
    }
    return 1;
}

int nfsu1_haptics_option(void) { pthread_once(&s_once, settings); return atomic_load(&s_menu_on); }
int nfsu1_haptics_option_shown(void) { pthread_once(&s_once, settings); return s_env_on < 0; }
/* Through a .tmp and rename(): a crash mid-write leaves the old file, not an empty one.
 * A failure keeps the old file and is logged once until a save works again. */
static void save(void)
{
    static int told;
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s.tmp", HAPTICS_FILE);
    FILE *f = fopen(tmp, "w");
    int ok = f != NULL, err = errno;
    if (f) {
        fprintf(f, "haptics=%d\nstrength=%d\n", atomic_load(&s_menu_on), atomic_load(&s_strength));
        for (int e = 0; e < E_COUNT; e++) fprintf(f, "%s=%d\n", kFx[e].key, atomic_load(&s_fx_pct[e]));
        fprintf(f, "drag_shift=%d\n", atomic_load(&s_drag_pct));
        ok = !ferror(f);
        if (fclose(f) != 0) ok = 0;
        if (ok && rename(tmp, HAPTICS_FILE) != 0) ok = 0;
        err = errno;
        if (!ok) unlink(tmp);
    }
    if (ok) {
        chmod(HAPTICS_FILE, 0666);      /* replaceable by FTP, as the options */
        told = 0;
    } else if (!told++) {
        fprintf(HAPTICS_LOG, "[PS5 haptics] cannot write %s (%s); the old file stays\n", HAPTICS_FILE, strerror(err));
    }
}
void nfsu1_haptics_set_option(int on)
{
    pthread_once(&s_once, settings);
    on = on != 0;
    if (atomic_exchange(&s_menu_on, on) == on) return;
    save();
    fprintf(stderr, "[PS5 haptics] menu: %s\n", on ? "Haptic" : "Classic");
    kick();
}
/* Haptics Strength: an index into kStrengthPct; shown whenever haptics can play (the env too). */
int nfsu1_haptics_strength(void) { pthread_once(&s_once, settings); return strength_index(atomic_load(&s_strength)); }
int nfsu1_haptics_strength_shown(void) { pthread_once(&s_once, settings); return enabled(); }
void nfsu1_haptics_set_strength(int index)
{
    pthread_once(&s_once, settings);
    int n = (int)(sizeof kStrengthPct / sizeof *kStrengthPct);
    int pct = kStrengthPct[index < 0 ? 0 : index >= n ? n - 1 : index];
    if (atomic_exchange(&s_strength, pct) == pct) return;
    save();
    fprintf(stderr, "[PS5 haptics] strength %d%% (gain x%g)\n", pct, s_gain);
}
/* The effect rows (port_options.h): percent 0..200, shown as 0 while NFSU1_HAPTICS_LAYERS has the effect's layer off;
 * setting one turns its layer on (the road's three rows share one). */
const char *nfsu1_haptics_effect_name(int e) { return e >= 0 && e < E_COUNT ? kFx[e].name : NULL; }
int nfsu1_haptics_effect(int e)
{
    pthread_once(&s_once, settings);
    return e >= 0 && e < E_COUNT ? (int)(fx(e) * 100.0f + 0.5f) : 0;
}
void nfsu1_haptics_set_effect(int e, int pct)
{
    pthread_once(&s_once, settings);
    if (e < 0 || e >= E_COUNT) return;
    pct = pct < 0 ? 0 : pct > 200 ? 200 : pct;
    int was_off = !(atomic_fetch_or(&s_layers, kFx[e].layer) & kFx[e].layer);
    if (atomic_exchange(&s_fx_pct[e], pct) == pct && !was_off) return;
    save();
    fprintf(HAPTICS_LOG, "[PS5 haptics] %s %d%%\n", kFx[e].key, pct);
}
/* Drag Shift Point: percent of top rpm, 85..97; NFSU1_HAPTICS_DRAG_SHIFT's low end wins while set. */
int nfsu1_haptics_drag_shift(void)
{
    pthread_once(&s_once, settings);
    return s_drag_env ? (int)(s_drag_lo * 100.0f + 0.5f) : atomic_load(&s_drag_pct);
}
void nfsu1_haptics_set_drag_shift(int pct)
{
    pthread_once(&s_once, settings);
    pct = pct < 85 ? 85 : pct > 97 ? 97 : pct;
    if (atomic_exchange(&s_drag_pct, pct) == pct) return;
    save();
    fprintf(HAPTICS_LOG, "[PS5 haptics] drag shift %.2f%s\n", pct / 100.0,
            s_drag_env ? " (NFSU1_HAPTICS_DRAG_SHIFT wins until unset)" : "");
}

/* ── The thread ───────────────────────────────────────────────────── */

static int ctx_open(void)
{
    AudioContextParam cp = {0};
    size_t bytes = 0;
    const char *step = "init";
    int rc = sceAudioOut2Initialize();
    fprintf(stderr, "[PS5 haptics] init rc=%x\n", (unsigned)rc);
    if (rc < 0 && (uint32_t)rc != 0x80268004u) goto fail;   /* already initialised: fine */
    step = "context-reset";
    if ((rc = sceAudioOut2ContextResetParam(&cp)) < 0) goto fail;
    cp.max_ports = PORTS; cp.max_object_ports = cp.guarantee_object_ports = 0;
    cp.queue_depth = 2; cp.num_grains = GRAIN; cp.flags = 1;
    step = "context-memory";
    if ((rc = sceAudioOut2ContextQueryMemory(&cp, &bytes)) < 0) goto fail;
    if (!bytes || bytes > 64u * 1024 * 1024) { rc = -1; goto fail; }
    if (posix_memalign(&s_ctx_mem, 16384, (bytes + 16383) & ~(size_t)16383)) { s_ctx_mem = NULL; rc = -1; goto fail; }
    memset(s_ctx_mem, 0, bytes);
    step = "context-create";
    if ((rc = sceAudioOut2ContextCreate(&cp, s_ctx_mem, bytes, &s_ctx)) < 0) goto fail;
    fprintf(stderr, "[PS5 haptics] context rc=0 context=%llx memory=%zu\n", (unsigned long long)s_ctx, bytes);
    s_ctx_state = 1;
    return 1;
fail:
    fprintf(stderr, "[PS5 haptics] context failed step=%s rc=%x; rumble stays\n", step, (unsigned)rc);
    free(s_ctx_mem); s_ctx_mem = NULL;
    s_ctx_state = -1;
    return 0;
}

static void car_reset(void);
static void port_open(unsigned i, int user, int speaker)
{
    Out *o = &s_out[i];
    AudioPortParam pp = {0};
    AudioPortState st = {0};
    int ch = speaker ? 1 : 2;
    int rc = sceAudioOut2UserCreate((uint32_t)user, &o->user_handle);
    fprintf(stderr, "[PS5 haptics] pad %u user-create user=%d rc=%x handle=%llx\n", i + 1, user, (unsigned)rc,
            (unsigned long long)o->user_handle);
    if (rc < 0) goto fail;
    pp.port_type = (uint16_t)(speaker ? 3 : s_port_type);
    pp.data_format = (uint32_t)ch << 8 | (s_fmt_s16 ? 1u : 0u);
    pp.sampling_freq = 48000;
    pp.user_handle = o->user_handle;
    rc = sceAudioOut2PortCreate(s_ctx, &pp, &o->port);
    fprintf(stderr, "[PS5 haptics] pad %u port-create type=%u format=%x rc=%x port=%llx\n", i + 1, pp.port_type,
            pp.data_format, (unsigned)rc, (unsigned long long)o->port);
    if (rc < 0) goto fail;
    rc = sceAudioOut2PortGetState(o->port, &st);
    fprintf(stderr, "[PS5 haptics] pad %u state rc=%x output=%x channels=%u volume=%d reroute=%u flags=%x\n", i + 1,
            (unsigned)rc, st.output, st.channels, st.volume, st.reroute, st.flags);
    memset(&o->amp_lo, 0, offsetof(Out, ring) - offsetof(Out, amp_lo));
    if (i == 0) car_reset();
    o->open_user = user; o->speaker = speaker; o->channels = ch; o->closing = 0;
    o->shift_seen = atomic_load(&s_shift_seq);
    o->probe_pos = speaker || (s_probe == 1 && i == 0 && !s_probe_done) ? 0 : -1;
    if (!speaker) atomic_store(&s_live[i], ++s_open_count);
    return;
fail:
    fprintf(stderr, "[PS5 haptics] pad %u open failed rc=%x; rumble stays\n", i + 1, (unsigned)rc);
    if (o->user_handle) sceAudioOut2UserDestroy(o->user_handle);
    o->user_handle = 0;
    o->failed = 1;
}

static void port_close(unsigned i, const char *why)
{
    Out *o = &s_out[i];
    atomic_store(&s_live[i], 0);
    if (o->open_user < 0) return;
    int rc = sceAudioOut2PortDestroy(o->port), rc2 = sceAudioOut2UserDestroy(o->user_handle);
    fprintf(stderr, "[PS5 haptics] pad %u closed (%s) rc=%x/%x\n", i + 1, why, (unsigned)rc, (unsigned)rc2);
    o->open_user = -1; o->user_handle = 0; o->port = 0; o->speaker = 0; o->closing = 0;
}

/* Who should have a port now: open, close, or fade out first (the menu turned haptics off). */
static void reconcile(void)
{
    int en = enabled();
    if (en && !s_enabled_seen)
        for (unsigned i = 0; i < PORTS; i++) s_out[i].failed = 0;
    s_enabled_seen = en;
    for (unsigned i = 0; i < PORTS; i++) {
        Out *o = &s_out[i];
        int want = atomic_load(&s_want[i]);
        unsigned gen = atomic_load(&s_bind_gen[i]);
        if (gen != o->bind_gen) {           /* a new pad, a reconnect, or gone: start over */
            o->bind_gen = gen;
            o->failed = 0;
            if (o->open_user >= 0) port_close(i, "pad changed");
        }
        if (atomic_load(&s_mode_failed[i]) && o->open_user >= 0 && !o->speaker) {
            port_close(i, "pad mode failed");
            o->failed = 1;
        }
        int speaker = s_probe == 2 && i == 0;
        int need = want >= 0 && !o->failed && s_ctx_state >= 0 && (speaker ? !s_speaker_done : en);
        if (o->open_user >= 0 && !need) {
            if (o->speaker || o->closing == 1) port_close(i, "off");
            else if (!o->closing) { o->closing = 2; atomic_store(&s_live[i], 0); }
            else o->closing--;
        }
        if (need && o->closing) {           /* back on before the fade ended */
            o->closing = 0;
            atomic_store(&s_live[i], ++s_open_count);
        }
        if (need && o->open_user < 0 && (s_ctx_state || ctx_open()))
            port_open(i, want, speaker);
    }
}

static float clampf(float v, float lo, float hi) { return !(v >= lo) ? lo : v > hi ? hi : v; }   /* NaN -> lo */

static void shift_start(Out *o, int shape, float pct)
{
    const ShiftShape *s = &kShift[shape];
    o->shift_raw = shape == TICK_NORMAL;
    if (o->shift_raw && o->shift_left <= 0) o->shift_ph = TWO_PI / 4.0f;   /* from the crest: the attack is the click */
    o->shift_rough = s->rough;
    o->shift_len = o->shift_left = (int)(s->ms * 48.0f);
    o->shift_att = (int)(s->attack_ms * 48.0f);
    o->shift_peak = s->peak * pct;              /* from the envelope's current value: no step */
    o->shift_decay = expf(-1.0f / (s->tau_ms * 48.0f));
    o->shift_w = s->f0 * TWO_PI / RATE;
    o->shift_dw = (s->f1 - s->f0) * TWO_PI / RATE / (float)o->shift_len;
}

static float shift_sample(Out *o)
{
    int t = o->shift_len - o->shift_left;
    if (t < o->shift_att) o->shift_env += (o->shift_peak - o->shift_env) / (float)(o->shift_att - t);
    else o->shift_env *= o->shift_decay;
    float fade = o->shift_left < TAIL ? (float)o->shift_left / TAIL : 1.0f;
    o->shift_ph += o->shift_w;
    if (o->shift_ph >= TWO_PI) o->shift_ph -= TWO_PI;
    o->shift_w += o->shift_dw;
    float y = o->shift_env * fade * sinf(o->shift_ph);
    if (o->shift_rough > 0.0f) {        /* a late shift grates: the amplitude jumps every 2 ms */
        static uint32_t rng = 0x2545F491u;
        static float jag = 1.0f;
        if (t % 96 == 0) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; jag = 1.0f - o->shift_rough * (float)(rng >> 8) / 16777216.0f; }
        y *= jag;
    }
    if (!--o->shift_left) o->shift_env = 0.0f;
    return y;
}

/* The probe (1 s both, 1 s left, 1 s right at 150 Hz) or the pad-speaker beep (0.5 s at 440 Hz). */
static int probe_frame(Out *o, float *l, float *r)
{
    long len = o->speaker ? 48000 : 144000, seg = o->speaker ? 24000 : 48000;
    long p = o->probe_pos % 48000;
    if (o->probe_pos >= len) {
        o->probe_pos = -1;
        if (o->speaker) s_speaker_done = 1; else s_probe_done = 1;
        fprintf(stderr, "[PS5 haptics] probe done\n");
        return 0;
    }
    if (p == 0) {
        static const char *const what[] = { "BOTH", "LEFT", "RIGHT" };
        fprintf(stderr, "[PS5 haptics] probe %s\n", o->speaker ? "pad speaker 440 Hz" : what[o->probe_pos / 48000]);
    }
    float a = p < seg ? 0.25f * fminf(1.0f, fminf((float)p / 240.0f, (float)(seg - p) / 240.0f)) : 0.0f;
    o->probe_ph += (o->speaker ? 440.0f : 150.0f) * TWO_PI / RATE;
    if (o->probe_ph >= TWO_PI) o->probe_ph -= TWO_PI;
    float y = a * sinf(o->probe_ph);
    long which = o->speaker ? 0 : o->probe_pos / 48000;
    *l = which == 2 ? 0.0f : y;
    *r = which == 1 ? 0.0f : y;
    o->probe_pos++;
    return 1;
}

/* ── Car layers (pad 1) ───────────────────────────────────────────── */

/* A narrow-band texture: a sine whose amplitude (floor..1) and pitch (hz +-jitter) wander `rate` times a second. */
typedef struct { float ph, w, env, goal; int left; } Tex;
/* A one-shot envelope on one or two sine carriers. */
typedef struct { const Key *key; int nk; float t, scale, cool, ph, ph2, len; } Hit;   /* len: the thud's, s */
typedef struct {
    uint32_t rng;
    int seen_init, was_valid, was_air;
    uint32_t seen_landing, seen_impact, seen_fx[NFSU1_CAR_FX];
    /* goals, once a grain */
    float to_gate, to_ground, to_duck, to_hduck, to_road[2], to_skid[2], to_spin[2], to_fast, to_eng, to_nos, to_grind;
    float hz_road, rate_road, hz_spin[2], hz_eng, hz_nos;
    /* smoothed, every sample */
    float gate, ground, duck, hduck, road[2], skid[2], spin[2], fast, eng, nos, grind;
    float ph_spin[2], ph_eng, eng_rough, nos_time, heat, grind_hold, burn_hold, burn, heat_hold;
    float hit_lat, hit_g[2], clutch;    /* the impact's side and per-channel weight; the clutch gap's level */
    int gap_left;                       /* samples of the clutch gap still to come */
    uint8_t last_surface[4];
    /* drag */
    int drag, gear_cur, gear_old, cue_off, hist_i, log_in;
    float to_cue, to_rev, to_educk, cue, rev, educk, cue_ph, cue_env, cue_cph, rpm_hist[RPM_HIST];
    Tex t_road[2], t_skid[2], t_fast, t_nos, t_grind, t_rev;
    Hit land, hit, bump[2];
} Car;
static Car s_car;
static void car_reset(void)
{
    memset(&s_car, 0, sizeof s_car);
    s_car.rng = 0x9E3779B9u;
    s_car.duck = s_car.hduck = s_car.eng_rough = s_car.educk = s_car.clutch = 1.0f;
}

/* Event lines (NFSU1_CAR_TRACE=1): written by the haptics thread, printed by nfsu1_haptics_report (single producer,
 * single consumer). */
enum { EV_IMPACT, EV_LANDING, EV_SHIFT, EV_GRIND, EV_BURNOUT, EV_FOUND, EV_LOST, EV_AIR, EV_SURFACE };
typedef struct {
    uint8_t kind, src, q;               /* src 0 car state, 1 the title's rumble call; q: shift grade, surface id */
    int8_t g0, g1;                      /* shift: gears from, to */
    float v, amp, rpm, rpm_max, lat;    /* lat: an impact's side as played, -1 left .. +1 right */
} Event;
enum { Q_NONE, Q_WINDOW, Q_EARLY, Q_LATE };
#define EVENTS 64
static Event s_ev[EVENTS];
static _Atomic unsigned s_ev_head, s_ev_tail, s_ev_lost;
static void ev_put(const Event *e)
{
    if (!s_trace) return;
    unsigned h = atomic_load(&s_ev_head);
    if (h - atomic_load(&s_ev_tail) >= EVENTS) { atomic_fetch_add(&s_ev_lost, 1); return; }
    s_ev[h % EVENTS] = *e;
    atomic_store(&s_ev_head, h + 1);
}
static void ev_log(int kind, int src, float v, float amp)
{
    Event e = { .kind = (uint8_t)kind, .src = (uint8_t)src, .v = v, .amp = amp };
    ev_put(&e);
}
static Event s_shift_ev;                /* a shift's line waits a few grains for the car state's new gear */

static float rnd(uint32_t *s)
{
    *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5;
    return (float)(*s >> 8) / 16777216.0f;
}

static float tex(Tex *t, uint32_t *rng, float hz, float jitter, float floor_, float rate)
{
    if (t->left-- <= 0) {
        t->left = (int)(RATE / rate);
        t->goal = floor_ + (1.0f - floor_) * rnd(rng);
        t->w = hz * (1.0f + jitter * (2.0f * rnd(rng) - 1.0f)) * TWO_PI / RATE;
    }
    t->env += (t->goal - t->env) * fminf(rate * 3.0f / RATE, 0.05f);
    t->ph += t->w;
    if (t->ph >= TWO_PI) t->ph -= TWO_PI;
    return t->env * sinf(t->ph);
}

#define HIT(h, k, s) ((h)->key = (k), (h)->nk = (int)(sizeof(k) / sizeof *(k)), (h)->t = 0.0f, (h)->scale = (s))

/* Start a one-shot. Within 100 ms of the last start (the same event from the other source) the stronger one stays;
 * in the cooldown after a start only a 1.5x stronger one starts again (a wall scrape is not a drum roll). */
static int fire(Hit *h, const Key *key, int nk, float scale, float cool)
{
    if (h->key && h->t < 0.1f) {
        if (scale <= h->scale) return 0;
        h->key = key; h->nk = nk; h->scale = scale;
        return 1;
    }
    if (h->cool > 0.0f && scale < h->scale * 1.5f) return 0;
    h->key = key; h->nk = nk; h->t = 0.0f; h->scale = scale; h->cool = cool; h->ph = 0.0f;
    return 1;
}
#define FIRE(h, k, s, cool) fire((h), (k), (int)(sizeof(k) / sizeof *(k)), (s), (cool))

/* The envelope at h->t, then one sample on; -1 (and the one-shot over) past its end. */
static float key_env(Hit *h)
{
    int j = 1;
    while (j < h->nk && h->key[j].t <= h->t) j++;
    if (j >= h->nk) { h->key = NULL; return -1.0f; }
    const Key *a = &h->key[j - 1], *b = &h->key[j];
    float env = a->a + (b->a - a->a) * (h->t - a->t) / (b->t - a->t);
    h->t += 1.0f / RATE;
    return env;
}

static float hit_sample(Hit *h, float hz)
{
    float env = key_env(h);
    if (env < 0.0f) return 0.0f;
    h->ph += hz * TWO_PI / RATE;
    if (h->ph >= TWO_PI) h->ph -= TWO_PI;
    return h->scale * env * sinf(h->ph);
}

/* The thud: a cosine from phase 0, so the first sample is already at full scale (a sine from 0 is
 * a push, not a hit), flattened (x1.5, clipped) for a harder edge, at HIT_HZ throughout;
 * full for HIT_HOLD, then down to 5% by h->len, the last 3 ms faded to 0 (no click at the end). */
static float impact_sample(Hit *h)
{
    if (!(h->t < h->len)) { h->key = NULL; return 0.0f; }
    float d = h->t - HIT_HOLD, env = d < 0.0f ? 1.0f : expf(-3.0f * d / (h->len - HIT_HOLD));
    env *= fminf(1.0f, (h->len - h->t) / 0.003f);
    float y = clampf(1.5f * cosf(h->ph), -1.0f, 1.0f);
    h->ph += HIT_HZ * TWO_PI / RATE;
    if (h->ph >= TWO_PI) h->ph -= TWO_PI;
    h->t += 1.0f / RATE;
    return h->scale * env * y;
}

/* Air time -> landing strength: 0 s 0, 1 s 0.25, 3 s 1. */
static float air_curve(float s) { return s < 1.0f ? 0.25f * s : s < 3.0f ? 0.25f + 0.375f * (s - 1.0f) : 1.0f; }

/* A soft knee for the steady sound: linear to KNEE, then bending towards KNEE_TOP, so strong settings stay felt
 * without flattening into the hard limit; impacts (not through here) keep the top 0.85..0.95 to themselves. */
#define KNEE 0.5f
#define KNEE_TOP 0.85f
static float knee(float x)
{
    float a = fabsf(x);
    if (!(a > KNEE)) return x;
    float d = a - KNEE, y = KNEE + (KNEE_TOP - KNEE) * d / (d + (KNEE_TOP - KNEE));
    return x < 0.0f ? -y : y;
}

static void glide(float *a, float goal, float up, float down) { *a += (goal - *a) * (goal > *a ? up : down); }
/* Exact 0 once faded (no denormals), and back to 0 from a NaN or inf instead of latching it. */
static void snap(float *a, float goal) { if (!(fabsf(*a) < 1e30f) || (goal == 0.0f && fabsf(*a) < 1e-5f)) *a = 0.0f; }

static void hit_side(Car *c, float lat)
{
    c->hit_lat = lat;
    float far = 1.0f - (1.0f - HIT_FAR) * clampf((fabsf(lat) - HIT_CENTRE) / (HIT_SIDE - HIT_CENTRE), 0.0f, 1.0f);
    c->hit_g[s_swap_lr] = lat > 0.0f ? far : 1.0f;     /* the left hand */
    c->hit_g[!s_swap_lr] = lat < 0.0f ? far : 1.0f;
}

/* lat: the side, -1 left .. +1 right (0 for the title's calls, which have none). */
static void impact(Car *c, float strength, int big, float v, int src, float k, float lat)
{
    float amp = IMPACT_GAIN * k * (big ? 1.0f : 0.35f + 0.65f * strength);
    int same = c->hit.key && c->hit.t < 0.1f;  /* the same hit from the other source, if fire() takes it */
    if (amp > 0.0f && FIRE(&c->hit, kThud, amp, big ? 0.5f : 0.25f)) {
        c->hit.len = HIT_LEN0 + (HIT_LEN1 - HIT_LEN0) * (big ? 1.0f : strength);
        hit_side(c, src == 0 || !same ? lat : c->hit_lat);   /* the title's call keeps the car's side */
        c->hduck = HIT_DUCK;            /* the rest out at once: nothing may cancel the first milliseconds */
        Event e = { .kind = EV_IMPACT, .src = (uint8_t)src, .v = v, .amp = fminf(amp, LIMIT), .lat = c->hit_lat };
        ev_put(&e);
    } else if (src == 0 && same) {
        hit_side(c, lat);               /* the title's centred thud came first: the car's side still applies */
    }
}

/* Road class by surface id: every id is smooth unless listed rough, so only a rough road is strong. Circuit logs showed
 * 1 most of the time, then 2, 13, 14, 16: all asphalt-like. shortcut: no rough id is known yet, so Road (rough) is
 * unused; add ids here from the `surface N first seen` lines. */
static int s_rough_ids[4] = { -1, -1, -1, -1 };
static int rough_surface(int id)
{
    for (int n = 0; n < (int)(sizeof s_rough_ids / sizeof *s_rough_ids); n++)
        if (s_rough_ids[n] == id) return 1;
    return 0;
}
static uint32_t s_surface_seen[8];      /* each id logged once a run, with the trace */

/* Once a grain: goals from the car (zeroed but for the event counters when there is none or the port menu is open),
 * k = master, title = the title's rumble calls are this car's (one player). */
static void car_grain(Car *c, const Nfsu1CarState *st, float k, int title)
{
    const float dt = GRAIN / RATE;
    int on = st->valid != 0;
    float v = st->speed > 0.0f ? st->speed : 0.0f, spd = fminf(v / VMAX, 1.0f);
    float g[2] = {0}, gs[2] = {0}, slip[2] = {0}, spin[2] = {0}, omega[2] = {0}, f[E_COUNT];
    for (int e = 0; e < E_COUNT; e++) f[e] = fx(e);
    for (int w = 0; w < 4; w++) {
        int s = (w & 1) ^ s_swap_lr, id = st->surface[w];   /* wheel order: 0, 2 one side, 1, 3 the other (unconfirmed) */
        if (id == 25 && c->last_surface[w] != 25 && st->on_ground[w] && f[E_BUMPS] > 0.0f)
            HIT(&c->bump[s], kBump, BUMP_MAX * sqrtf(spd) * k * f[E_BUMPS]);
        c->last_surface[w] = st->surface[w];
        if (!st->on_ground[w]) continue;
        if (on && !(s_surface_seen[id >> 5] & 1u << (id & 31))) {
            s_surface_seen[id >> 5] |= 1u << (id & 31);
            Event e = { .kind = EV_SURFACE, .q = (uint8_t)id, .g0 = (int8_t)w, .v = v };
            ev_put(&e);
        }
        g[s] += 0.5f;
        gs[s] += rough_surface(id) ? 0.0f : 0.5f;
        slip[s] = fmaxf(slip[s], clampf((st->slip[w] - SLIP_MIN) / (SLIP_FULL - SLIP_MIN), 0.0f, 1.0f));
        float over = fabsf(st->wheel_spin[w]) * WHEEL_R - v;
        spin[s] = fmaxf(spin[s], clampf((over - SPIN_MIN) / (SPIN_FULL - SPIN_MIN), 0.0f, 1.0f));
        omega[s] = fmaxf(omega[s], fabsf(st->wheel_spin[w]));
    }

    /* The title's own rumble calls by effect id: events only, never its mixed motor output.
     * They come only while the title's Vibration is on. */
    unsigned called = 0;
    float lvl[NFSU1_CAR_FX];
    for (int i = 0; i < NFSU1_CAR_FX; i++) {
        uint32_t n = nfsu1_car_feedback.fx_count[i];
        if (c->seen_init && n != c->seen_fx[i] && on && title && (s_layers & L_TITLE)) called |= 1u << i;
        c->seen_fx[i] = n;
        lvl[i] = clampf(nfsu1_car_feedback.fx_last[i], 0.0f, 100.0f);
    }
    if (c->grind_hold > 0.0f) c->grind_hold -= dt;
    if (c->burn_hold > 0.0f) c->burn_hold -= dt;
    if (c->heat_hold > 0.0f) c->heat_hold -= dt;
    if (called & 1u << 7 && f[E_SHIFT] > 0.0f) {                    /* Gear Grind: a missed shift */
        if (c->grind_hold <= 0.0f) ev_log(EV_GRIND, 1, lvl[7], GRIND_MAX * k * f[E_SHIFT]);
        c->grind_hold = 0.2f;
    }
    if (called & 1u << 11 && f[E_SPIN] > 0.0f) {                    /* Burnout (1..10) */
        c->burn = clampf((lvl[11] - 1.0f) / 9.0f, 0.0f, 1.0f);
        if (c->burn_hold <= 0.0f) ev_log(EV_BURNOUT, 1, lvl[11], SPIN_MAX * k * f[E_SPIN] * c->burn);
        c->burn_hold = 0.15f;
    }
    if (called & 1u << 6) { c->heat = clampf(lvl[6], 0.0f, 1.0f); c->heat_hold = 0.25f; }   /* Engine Heat (drag) */
    if (c->burn_hold <= 0.0f) c->burn = 0.0f;
    if (c->heat_hold <= 0.0f) c->heat = 0.0f;

    float drift = clampf((fabsf(st->drift_angle) - DRIFT_MIN) / (DRIFT_FULL - DRIFT_MIN), 0.0f, 1.0f);
    float top = fmaxf(slip[0], slip[1]);
    /* The road: smooth surfaces low and nearly flat over speed, rough ones grow with it. */
    float smooth = ROAD_SMOOTH * fminf(1.0f, 4.0f * spd) * (0.7f + 0.3f * spd), rough = ROAD_MAX * sqrtf(spd);
    for (int s = 0; s < 2; s++) {
        float side = top > 0.0f ? slip[s] / top : g[s] > 0.0f;     /* a drift on the side that slides more */
        c->to_road[s] = k * (smooth * gs[s] * f[E_ROAD_SMOOTH] + rough * (g[s] - gs[s]) * f[E_ROAD_ROUGH]);
        c->to_skid[s] = SKID_MAX * k * f[E_SKID] * fmaxf(slip[s], drift * side);
        c->to_spin[s] = SPIN_MAX * k * f[E_SPIN] * fmaxf(spin[s], g[s] > 0.0f ? c->burn : 0.0f);
        c->hz_spin[s] = clampf(omega[s] / TWO_PI * 3.0f, 30.0f, 160.0f);
    }
    c->hz_road = ROAD_HZ + 15.0f * spd;
    c->rate_road = 8.0f + 22.0f * spd;
    c->to_fast = FAST_MAX * k * f[E_SPEED] * clampf((v - FAST_V) / (FAST_FULL - FAST_V), 0.0f, 1.0f);
    float near_max = st->rpm_max > 0.0f ? clampf((st->rpm / st->rpm_max - 0.8f) / 0.2f, 0.0f, 1.0f) : 0.0f;
    float frac = st->rpm_max > 0.0f ? clampf(st->rpm / st->rpm_max, 0.0f, 1.5f) : 0.0f;
    c->drag = on && st->drag;
    if (c->drag) {                      /* the whole rpm range is felt: a pitch from 40 to 220 Hz */
        c->hz_eng = DRAG_HZ_LO + (DRAG_HZ_HI - DRAG_HZ_LO) * fminf(frac, 1.0f);
        c->to_eng = st->rpm > 0.0f ? DRAG_ENGINE_MAX * k * f[E_ENGINE] * (0.3f + 0.7f * fminf(frac, 1.0f) + c->heat)
                                     * clampf(st->throttle, 0.0f, 1.0f) : 0.0f;
    } else {
        c->hz_eng = clampf(st->rpm / 60.0f * 2.0f, 20.0f, 120.0f);  /* 4 cylinders: 2 firings a turn */
        c->to_eng = st->rpm > 0.0f ? ENGINE_MAX * k * f[E_ENGINE] * (1.0f + 0.5f * near_max + c->heat)
                                     * clampf(st->throttle, 0.0f, 1.0f) : 0.0f;
    }
    /* Gears and the rpm just before a shift (graded at the tick); a new gear stops the cue until the rpm has
     * fallen under the window. */
    float lo, hi;
    drag_window(&lo, &hi);
    if (on && st->gear != c->gear_cur) { c->gear_old = c->gear_cur; c->gear_cur = st->gear; c->cue_off = 1; }
    if (frac < lo) c->cue_off = 0;
    c->rpm_hist[c->hist_i++ % RPM_HIST] = on && st->rpm_max > 0.0f ? frac : 0.0f;
    int cue = c->drag && f[E_CUE] > 0.0f && !c->cue_off && st->gear > 0;
    c->to_cue = cue && frac >= lo && frac < hi ? CUE_AMP * k * f[E_CUE] : 0.0f;
    c->to_rev = cue && frac >= hi ? OVERREV_AMP * k * f[E_CUE] : 0.0f;
    c->to_educk = c->to_cue > 0.0f || c->to_rev > 0.0f ? 0.5f : 1.0f;
    if (c->log_in > 0 && !--c->log_in) {
        s_shift_ev.g0 = (int8_t)c->gear_old; s_shift_ev.g1 = (int8_t)c->gear_cur;
        ev_put(&s_shift_ev);
    }
    c->nos_time = st->nitrous ? c->nos_time + dt : 0.0f;
    c->hz_nos = 60.0f + 80.0f * fminf(c->nos_time, 1.0f);
    c->to_nos = st->nitrous ? NOS_MAX * k * f[E_NITROUS] : 0.0f;
    c->to_grind = c->grind_hold > 0.0f ? GRIND_MAX * k * f[E_SHIFT] : 0.0f;
    c->to_ground = !st->airborne;
    c->to_gate = on;
    if (on != c->was_valid) ev_log(on ? EV_FOUND : EV_LOST, 0, 0.0f, 0.0f);
    if (on && st->airborne && !c->was_air) ev_log(EV_AIR, 0, v, 0.0f);
    c->was_valid = on;
    c->was_air = on && st->airborne;

    /* Landings and impacts by their counters: another reader (the car trace) cannot take one. Counted silently
     * while there is no car. */
    if (c->land.cool > 0.0f) c->land.cool -= dt;
    if (c->hit.cool > 0.0f) c->hit.cool -= dt;
    if (c->seen_init && st->landing_seq != c->seen_landing && on && f[E_LANDING] > 0.0f
            && st->landing_last >= LAND_MIN) {
        float amp = EVENT_MAX * k * f[E_LANDING] * air_curve(st->landing_last);
        if (amp > 0.0f && FIRE(&c->land, kLanding, amp, 0.3f)) ev_log(EV_LANDING, 0, st->landing_last, amp);
    }
    if (called & 1u << 3 && f[E_LANDING] > 0.0f && lvl[3] >= SHOCK_MIN) {   /* Shock Bottom (1..10) */
        float amp = EVENT_MAX * k * f[E_LANDING] * clampf((lvl[3] - 1.0f) / 9.0f, 0.0f, 1.0f);
        if (amp > 0.0f && FIRE(&c->land, kLanding, amp, 0.3f)) ev_log(EV_LANDING, 1, lvl[3], amp);
    }
    if (c->seen_init && st->impact_seq != c->seen_impact && on && st->impact_last >= IMPACT_MIN) {
        /* The reader's sign is unchecked on the console: NFSU1_HAPTICS_IMPACT_FLIP turns it. NaN: centred. */
        float lat = st->impact_lat == st->impact_lat ? clampf(st->impact_lat, -1.0f, 1.0f) : 0.0f;
        impact(c, clampf((st->impact_last - IMPACT_MIN) / (IMPACT_BIG - IMPACT_MIN), 0.0f, 1.0f),
               st->impact_last >= IMPACT_BIG, st->impact_last, 0, k * f[E_IMPACT], s_impact_flip ? -lat : lat);
    }
    if (called & 1u << 0 && lvl[0] >= TITLE_HIT_MIN)                            /* Impact (2..60) */
        impact(c, clampf((lvl[0] - TITLE_HIT_MIN) / (TITLE_HIT_BIG - TITLE_HIT_MIN), 0.0f, 1.0f),
               lvl[0] >= TITLE_HIT_BIG, lvl[0], 1, k * f[E_IMPACT], 0.0f);
    c->seen_landing = st->landing_seq;
    c->seen_impact = st->impact_seq;
    c->seen_init = 1;
    c->to_duck = c->land.key ? DUCK : 1.0f;
    c->to_hduck = c->hit.key ? HIT_DUCK : 1.0f;
}

/* One sample: `y` is the pad's other steady sound (the rumble bands), `tick` the gear tick (an event: not through the
 * knee); both ducked under an impact like the rest. */
static void car_sample(Car *c, float y, float tick, float *l, float *r)
{
    float side[2], ev = 0.0f, fast = 0.0f, eng = 0.0f;
    glide(&c->gate, c->to_gate, C_MS(10), C_MS(10));
    glide(&c->ground, c->to_ground, C_MS(30), C_MS(30));
    glide(&c->duck, c->to_duck, C_MS(10), C_MS(80));
    glide(&c->hduck, c->to_hduck, C_MS(60), C_MS(3));
    glide(&c->clutch, c->gap_left > 0 ? CLUTCH : 1.0f, C_MS(10), C_MS(3));
    if (c->gap_left > 0) c->gap_left--;
    for (int s = 0; s < 2; s++) {
        float u = 0.0f;
        glide(&c->road[s], c->to_road[s], C_MS(50), C_MS(150));
        glide(&c->skid[s], c->to_skid[s], C_MS(30), C_MS(120));
        glide(&c->spin[s], c->to_spin[s], C_MS(20), C_MS(60));
        if (c->road[s] > 0.0f) u += c->road[s] * c->clutch * tex(&c->t_road[s], &c->rng, c->hz_road, 0.15f, 0.3f, c->rate_road);
        if (c->skid[s] > 0.0f) u += c->skid[s] * tex(&c->t_skid[s], &c->rng, SKID_HZ, 0.27f, 0.0f, 40.0f);
        if (c->spin[s] > 0.0f) {
            c->ph_spin[s] += c->hz_spin[s] * TWO_PI / RATE;
            if (c->ph_spin[s] >= TWO_PI) c->ph_spin[s] -= TWO_PI;
            u += c->spin[s] * sinf(c->ph_spin[s]);
        }
        side[s] = u;
    }
    glide(&c->fast, c->to_fast, C_MS(50), C_MS(150));
    glide(&c->eng, c->to_eng, C_MS(20), C_MS(60));
    glide(&c->nos, c->to_nos, C_MS(400), C_MS(150));
    glide(&c->grind, c->to_grind, C_MS(5), C_MS(40));
    glide(&c->cue, c->to_cue, C_MS(5), C_MS(5));
    glide(&c->rev, c->to_rev, C_MS(10), C_MS(10));
    glide(&c->educk, c->to_educk, C_MS(10), C_MS(30));
    if (c->cue > 0.0f) {                /* shift now: crisp ticks on the strong band */
        c->cue_ph += CUE_HZ / RATE;
        if (c->cue_ph >= 1.0f) { c->cue_ph -= 1.0f; c->cue_env = 1.0f; c->cue_cph = 0.0f; }
    }
    if (c->cue_env > 0.0f) {
        c->cue_cph += CUE_CARRIER * TWO_PI / RATE;
        if (c->cue_cph >= TWO_PI) c->cue_cph -= TWO_PI;
        ev += c->cue * c->cue_env * sinf(c->cue_cph);
        c->cue_env *= expf(-1.0f / (CUE_TAU_MS * 48.0f));
        if (c->cue_env < 0.01f) c->cue_env = 0.0f;
    }
    if (c->rev > 0.0f) ev += c->rev * tex(&c->t_rev, &c->rng, 90.0f, 0.5f, 0.2f, 70.0f);   /* at the limiter */
    if (c->fast > 0.0f) fast = c->fast * c->clutch * tex(&c->t_fast, &c->rng, 200.0f, 0.25f, 0.2f, 45.0f);
    if (c->eng > 0.0f) {                /* one cycle at twice the firing rate, then a rest: a pulse per firing */
        c->ph_eng += c->hz_eng / RATE;
        if (c->ph_eng >= 1.0f) {
            c->ph_eng -= 1.0f;
            c->eng_rough = 1.0f - 0.8f * c->heat * rnd(&c->rng);   /* an overheating engine misses */
        }
        if (c->drag) eng = c->eng * c->eng_rough * c->educk * sinf(TWO_PI * c->ph_eng);   /* a tone you can read */
        else if (c->ph_eng < 0.5f) eng = c->eng * c->eng_rough * c->clutch * sinf(2.0f * TWO_PI * c->ph_eng);
    }
    /* No grip in the air: road, speed, skid, spin go; the engine stays, a little lighter (free revs). */
    float grip = c->ground * c->duck, engine = c->duck * (AIR_ENGINE + (1.0f - AIR_ENGINE) * c->ground);
    if (c->land.key) ev += hit_sample(&c->land, 50.0f);
    if (c->nos > 0.0f) ev += c->nos * tex(&c->t_nos, &c->rng, c->hz_nos, 0.2f, 0.4f, 25.0f);
    if (c->grind > 0.0f) ev += c->grind * tex(&c->t_grind, &c->rng, 70.0f, 0.4f, 0.0f, 60.0f);
    float hit = c->hit.key ? impact_sample(&c->hit) : 0.0f;
    for (int s = 0; s < 2; s++) {
        float u = (side[s] + fast) * grip + eng * engine + ev + (c->bump[s].key ? hit_sample(&c->bump[s], 60.0f) : 0.0f);
        side[s] = c->gate * (knee(u) * c->hduck + hit * c->hit_g[s]) + (knee(y) + tick) * c->hduck;
    }
    *l = side[0];
    *r = side[1];
}

static void car_snap(Car *c)
{
    snap(&c->gate, c->to_gate); snap(&c->ground, c->to_ground); snap(&c->duck, c->to_duck);
    snap(&c->hduck, c->to_hduck); snap(&c->ph_eng, 1.0f);
    snap(&c->cue, c->to_cue); snap(&c->rev, c->to_rev); snap(&c->educk, c->to_educk);
    snap(&c->fast, c->to_fast); snap(&c->eng, c->to_eng); snap(&c->nos, c->to_nos); snap(&c->grind, c->to_grind);
    for (int s = 0; s < 2; s++) {
        snap(&c->road[s], c->to_road[s]); snap(&c->skid[s], c->to_skid[s]); snap(&c->spin[s], c->to_spin[s]);
    }
}

/* One grain of pad `i` into `out`, in the port's format. */
static void synth(unsigned i, void *out)
{
    Out *o = &s_out[i];
    int pct = nfsu1_vibration_pct, menu = i == 0 && atomic_load(&s_menu_open);
    float k = (float)(pct < 0 ? 0 : pct > 100 ? 100 : pct) / 100.0f * s_gain * (float)atomic_load(&s_strength) / 100.0f;
    Nfsu1CarState st;
    memset(&st, 0, sizeof st);
    if (i == 0 && !o->speaker && nfsu1_car_state_read
            && (!nfsu1_car_state_read(&st) || !st.valid || menu || o->closing)) {
        uint32_t ls = st.landing_seq, is = st.impact_seq;   /* counters go on, so nothing old fires later */
        memset(&st, 0, sizeof st);
        st.landing_seq = ls; st.impact_seq = is;
    }
    if (i == 0) car_grain(&s_car, &st, k, !two_players());
    /* The title's rumble: pad 2 always, pad 1 only while no car is found. */
    float w = menu || o->closing || st.valid ? 0.0f : (i == 0 ? FALLBACK_W : 1.0f) * fx(E_RUMBLE);
    uint32_t m = atomic_load(&s_motor[i]);
    float tl = (float)(m >> 16) / 65535.0f * k * BAND_GAIN * w;
    float th = (float)(m & 0xFFFFu) / 65535.0f * k * BAND_GAIN * w;
    unsigned seq = atomic_load(&s_shift_seq);
    if (i == 0 && seq != o->shift_seen) {
        o->shift_seen = seq;
        /* The drag style in a drag race: the car's own flag, else the title's switch that gear_pulse_ps5.c read. */
        int strong = atomic_load(&s_shift_strong) || (s_shift == 3 && st.drag);
        /* Graded on the highest rpm of the last 170 ms: the rpm falls as the gear goes in. */
        float peak = 0.0f, lo, hi, ks = k * fx(E_SHIFT);
        for (int n = 0; n < RPM_HIST; n++) peak = fmaxf(peak, s_car.rpm_hist[n]);
        drag_window(&lo, &hi);
        int q = !(st.rpm_max > 0.0f) ? Q_NONE : peak < lo ? Q_EARLY : peak < hi ? Q_WINDOW : Q_LATE;
        s_car.cue_off = 1;              /* the shift ends the cue */
        if (!menu && ks > 0.0f && !o->closing) {
            shift_start(o, !strong ? TICK_NORMAL : q == Q_EARLY ? TICK_EARLY : q == Q_LATE ? TICK_LATE : TICK_DRAG, ks);
            if (!strong && !st.drag && st.gear > 0 && nfsu1_car_feedback.gear > 0)   /* not into or out of reverse */
                s_car.gap_left = CLUTCH_MS * 48;
            s_shift_ev = (Event){ .kind = EV_SHIFT, .q = (uint8_t)q, .v = (float)strong, .amp = o->shift_peak,
                                  .rpm = peak * st.rpm_max, .rpm_max = st.rpm_max };
            s_car.log_in = 8;           /* 43 ms: the car state has the new gear by then */
        }
    }
    for (int n = 0; n < GRAIN; n++) {
        float l, r;
        if (o->probe_pos >= 0 && probe_frame(o, &l, &r)) {
        } else if (o->speaker) {
            l = r = 0.0f;
        } else {
            o->amp_lo += (tl - o->amp_lo) * SMOOTH;
            o->amp_hi += (th - o->amp_hi) * SMOOTH;
            o->ph_lo += LOW_HZ * TWO_PI / RATE;
            if (o->ph_lo >= TWO_PI) o->ph_lo -= TWO_PI;
            o->ph_hi += HIGH_HZ * TWO_PI / RATE;
            if (o->ph_hi >= TWO_PI) o->ph_hi -= TWO_PI;
            float y = o->amp_lo * sinf(o->ph_lo) + o->amp_hi * sinf(o->ph_hi);
            float tick = o->shift_left > 0 ? shift_sample(o) : 0.0f;
            if (!o->shift_raw) { y += tick; tick = 0.0f; }     /* the drag ticks: through the knee */
            if (i == 0) car_sample(&s_car, y, tick, &l, &r);
            else l = r = knee(y) + tick;
            float fade = o->closing == 2 ? (float)(GRAIN - n) / GRAIN : o->closing == 1 ? 0.0f : 1.0f;
            l = clampf(l * fade, -LIMIT, LIMIT);
            r = clampf(r * fade, -LIMIT, LIMIT);
        }
        if (fabsf(l) > o->peak_l) o->peak_l = fabsf(l);
        if (fabsf(r) > o->peak_r) o->peak_r = fabsf(r);
        if (s_fmt_s16) {
            int16_t *s = out;
            if (o->channels == 1) s[n] = (int16_t)(l * 32767.0f);
            else { s[2 * n] = (int16_t)(l * 32767.0f); s[2 * n + 1] = (int16_t)(r * 32767.0f); }
        } else {
            float *f = out;
            if (o->channels == 1) f[n] = l;
            else { f[2 * n] = l; f[2 * n + 1] = r; }
        }
    }
    /* Exact silence once faded, and no denormals on the way. */
    if (tl == 0.0f && fabsf(o->amp_lo) < 1e-5f) o->amp_lo = 0.0f;
    if (th == 0.0f && fabsf(o->amp_hi) < 1e-5f) o->amp_hi = 0.0f;
    if (i == 0) car_snap(&s_car);
}

/* One pass: who has a port, then one grain for every open port. 0: nothing open (the caller sleeps). */
static int step(void)
{
    reconcile();
    int open = 0;
    for (unsigned i = 0; i < PORTS; i++) open |= s_out[i].open_user >= 0;
    if (!open) return 0;
    unsigned k = s_ring++ % RING;
    for (unsigned i = 0; i < PORTS; i++) {
        Out *o = &s_out[i];
        if (o->open_user < 0) continue;
        synth(i, o->ring[k]);
        const void *ptr = o->ring[k];
        AudioAttribute attr = { 0, 0, &ptr, sizeof(ptr) };
        int rc = sceAudioOut2PortSetAttributes(o->port, &attr, 1);
        if (rc < 0) {
            fprintf(stderr, "[PS5 haptics] pad %u pcm rc=%x; rumble fallback\n", i + 1, (unsigned)rc);
            port_close(i, "pcm failed");
            o->failed = 1;
        }
    }
    int rc = sceAudioOut2ContextAdvance(s_ctx);
    if (rc >= 0) rc = sceAudioOut2ContextPush(s_ctx, 1);
    if (rc < 0) {
        fprintf(stderr, "[PS5 haptics] push rc=%x; rumble fallback\n", (unsigned)rc);
        for (unsigned i = 0; i < PORTS; i++)
            if (s_out[i].open_user >= 0) { port_close(i, "push failed"); s_out[i].failed = 1; }
    }
    if (++s_grains % 1875 == 0 && s_trace) {    /* ten seconds */
        for (unsigned i = 0; i < PORTS; i++)
            if (s_out[i].open_user >= 0)
                fprintf(stderr, "[PS5 haptics] pad %u peak L/R=%.2f/%.2f grains=%u early=%u\n", i + 1,
                        s_out[i].peak_l, s_out[i].peak_r, s_grains, s_early);
        for (unsigned i = 0; i < PORTS; i++) s_out[i].peak_l = s_out[i].peak_r = 0.0f;
    }
    return 1;
}

static void *thread_main(void *unused)
{
    (void)unused;
    /* The game's AudioOut2 start first (xa2_init): two Initialize calls at once are not worth finding out about. */
    for (int n = 0; n < 100 && xa2_is_active && !xa2_is_active(); n++) usleep(50000);
    for (;;) {
        uint64_t t0 = now_ns();
        if (!step()) { usleep(20000); continue; }
        uint64_t dt = now_ns() - t0;
        if (dt < 2000000ull) {          /* Push did not wait for the device: pace by the clock */
            s_early++;
            usleep((useconds_t)((5333333ull - dt) / 1000));
        }
    }
    return NULL;
}

/* The event lines (NFSU1_CAR_TRACE=1), one per haptic event, printed by input_ps5.c right after its lock (neither the
 * lock nor the haptics thread prints them). At most 10 a second; the rest wait in the ring; what does not fit is counted. */
static uint64_t s_rep_window;
static int s_rep_lines;
void nfsu1_haptics_report(void)
{
    static _Atomic int busy;
    static const char *const src[] = { "car", "title" };
    if (atomic_load(&s_ev_head) == atomic_load(&s_ev_tail) && !atomic_load(&s_ev_lost)) return;
    if (atomic_exchange(&busy, 1)) return;
    uint64_t now = now_ns();
    if (now - s_rep_window >= 1000000000ull) { s_rep_window = now; s_rep_lines = 0; }
    unsigned lost = s_rep_lines < 10 ? atomic_exchange(&s_ev_lost, 0) : 0;
    if (lost) { fprintf(HAPTICS_LOG, "[PS5 haptics] %u events not logged (ring full)\n", lost); s_rep_lines++; }
    for (unsigned t = atomic_load(&s_ev_tail); t != atomic_load(&s_ev_head) && s_rep_lines < 10; s_rep_lines++) {
        const Event *e = &s_ev[t % EVENTS];
        switch (e->kind) {
        case EV_IMPACT:
            fprintf(HAPTICS_LOG, "[PS5 haptics] event impact %.1f %s amp %.2f side %c %+.2f (src %s)\n", e->v,
                    e->src ? "lvl" : "m/s", e->amp, e->lat < -HIT_CENTRE ? 'L' : e->lat > HIT_CENTRE ? 'R' : 'C', e->lat,
                    src[e->src]);
            break;
        case EV_LANDING:
            fprintf(HAPTICS_LOG, "[PS5 haptics] event landing %.2f %s amp %.2f (src %s)\n", e->v,
                    e->src ? "lvl" : "s air", e->amp, src[e->src]);
            break;
        case EV_SHIFT: {
            static const char *const grade[] = { "", " in window", " early", " late" };
            fprintf(HAPTICS_LOG, "[PS5 haptics] event shift drag %s gear %d->%d rpm %.0f/%.0f (%.2f%s) amp %.2f\n",
                    e->v != 0.0f ? "y" : "n", e->g0, e->g1, e->rpm, e->rpm_max,
                    e->rpm_max > 0.0f ? e->rpm / e->rpm_max : 0.0f, e->v != 0.0f ? grade[e->q] : "", e->amp);
            break;
        }
        case EV_GRIND: fprintf(HAPTICS_LOG, "[PS5 haptics] event grind amp %.2f (src title)\n", e->amp); break;
        case EV_BURNOUT:
            fprintf(HAPTICS_LOG, "[PS5 haptics] event burnout %.1f lvl amp %.2f (src title)\n", e->v, e->amp);
            break;
        case EV_FOUND: fprintf(HAPTICS_LOG, "[PS5 haptics] car found: car layers\n"); break;
        case EV_LOST: fprintf(HAPTICS_LOG, "[PS5 haptics] car lost: rumble path\n"); break;
        case EV_SURFACE:
            fprintf(HAPTICS_LOG, "[PS5 haptics] surface %u first seen (wheel %d, speed %.1f m/s, %s)\n", e->q, e->g0,
                    e->v, rough_surface(e->q) ? "rough" : "smooth");
            break;
        default: fprintf(HAPTICS_LOG, "[PS5 haptics] airborne at %.1f m/s\n", e->v); break;
        }
        atomic_store(&s_ev_tail, ++t);
    }
    atomic_store(&busy, 0);
}
