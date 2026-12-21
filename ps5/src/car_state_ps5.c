/* reUndr PS5, MIT. Read-only sampler of player 1's car (car_state_ps5.h).
 *
 * Addresses: static analysis of default.xbe. Checked by the trace in races
 * on a PS5: rpm, speed, gear, wheels on the ground, the drag flag and the
 * impacts. Not checked: what is marked so below.
 *
 * Car: MEM32(MEM32(0x265AF4) + 0x28), car[0] of the car manager. sub_00030000
 * (called with ecx = [0x265AF4] at 0x4E10B) loops [this+0x28+4i] for
 * i < [this+0x1C] (human cars) and hands each to the car rumble update
 * sub_000377B0 as `this` (0x30324..0x30348), the object whose esi
 * recomp_manual.c's gear pulse captures. Unlike that capture it does not
 * depend on the title's own vibration option. No fallback to the capture:
 * s_car_sim is static in recomp_manual.c (upstream.patch).
 * Not valid: game flow [0x283434] != 6, race state [[0x265B18]] 7 or 11 (the
 * world is not stepped, sub_0004ED50) or missing, the port menu open
 * (input_ps5.c's hold_menu, as the gear pulse), any pointer outside guest
 * RAM, or rpm / rpm_max / speed / gear out of range (NaN included). Race
 * states 5, 6, 10 (the game's own rumble is off there; names unknown) stay
 * valid; the trace prints the state.
 * Fields that cannot be checked as a whole are cleaned one by one: pedals
 * clamped to 0..1, non-finite or absurd slip / wheel spin / drift read 0.
 * Wheel left/right order and surface ids other than 25 are unknown.
 * Risk: "in guest range" is not "readable". A page the guest set to
 * PAGE_NOACCESS (xbox_ProtectGuestRange), or the 0x80000000 window when its
 * mapping failed at start, faults the host if a stale car pointer lands
 * there. Not seen in NFSU1; no cheap fault-tolerant read.
 *
 * One sampler for every caller: the guest reads, `now` and the edge state are
 * taken under one mutex (a few dozen loads), so samples commit in time order;
 * a call with the same `now` as the last commit returns values, no edges.
 * Derived, reset when not valid:
 *   drift_angle  heading vs velocity, atan2(lateral, along) with the lateral
 *                part signed by the z of forward x velocity (z-up inferred,
 *                sign unverified): -pi..pi, about +-pi when reversing straight
 *                (gear 0 tells it from a spin); 0 below 3 m/s.
 *   landing      on the first sample with a wheel down after none: seconds
 *                since the first airborne sample (counted from the first valid
 *                sample when the car was already in the air).
 *   impact       speed drop since the previous sample > max(1.0 m/s,
 *                30 m/s^2 x interval): a hard brake is ~12 m/s^2 and the
 *                physics steps at 60 Hz or less, so 1.0 m/s in one step is
 *                ~6 g. Not tested on a gap over 0.25 s (re-baselined), on the
 *                landing sample (|v| includes the vertical part), or within
 *                0.2 s of the last impact (one crash, one event; a crash over
 *                several physics steps reports its first step only).
 *   impact_lat   with each impact: the velocity change since the previous
 *                sample (world vectors car+0x70) across the heading, signed as
 *                drift_angle (z of forward x dv, same unverified z-up), over
 *                |dv|: -1 dv to the right = hit on the LEFT side, 0 front or
 *                rear, +1 hit on the RIGHT side. The trace prints L/R beyond
 *                +-0.5, C between.
 *   Settling: no landing or impact for 1 s after becoming valid and after the
 *   car pointer or race state changes (race start, Restart Race, results).
 *   Risk left: a reset of the car on the track (flipped, off the road) with
 *   the same pointer and state reads as an impact of the speed it had;
 *   replays are not detected.
 *   landing / impact go to the one call that saw the edge; *_seq count every
 *   event and *_last keep its size, so each of several readers sees all.
 *
 * Trace, NFSU1_CAR_TRACE=1: one `[car]` line a second with every field (or
 * why it is not valid), and at once a line per landing, impact and per-wheel
 * surface change (each wheel at most every 0.1 s, compared with the id last
 * printed). With the switch on, every pad 1 poll (input_ps5.c, after its lock)
 * samples, so the edges run at the game's poll rate even with no other
 * reader; only printing is rate-limited. Formatting and stderr happen outside
 * every lock, on the calling thread (the guest thread for the poll). With the
 * switch unset the poll costs a store, a load and a test. */
#include "car_state_ps5.h"
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern ptrdiff_t g_xbox_mem_offset;     /* xbox_memory_layout.c: host = guest VA + this */
extern uint64_t recomp_now_ns(void);    /* win32_compat.c: monotonic */

#define GAMEFLOW      0x00283434u       /* 6 = racing */
#define RACE_STATE    0x00265B18u       /* -> int */
#define CAR_MANAGER   0x00265AF4u
#define DRAG_FLAG     0x00273784u
#define DRAG_FORCE    0x00265BC8u
#define DRIFT_FLAG    0x00273785u
#define DRIFT_FORCE   0x00265BC4u
#define CAR_SPAN      0x3F0u            /* highest car field read: gear/rpm at +0x3D8/+0x3E0 */

#define DRIFT_MIN_SPEED 3.0f
#define IMPACT_MIN_DV   1.0f
#define IMPACT_DECEL    30.0f
#define IMPACT_MAX_GAP  250000000ull
#define IMPACT_HOLD     200000000ull
#define SETTLE          1000000000ull
#define TRACE_PERIOD    1000000000ull
#define TRACE_SURF_GAP  100000000ull

/* Guest RAM and the contiguous window, as recomp_manual.c's guest_object. */
static int guest_ok(uint32_t p, uint32_t n)
{
    return g_xbox_mem_offset && ((p >= 0x00010000u && p < 0x04000000u - n) ||
                                 (p >= 0x80000000u && p < 0x84000000u - n));
}
static uint32_t g32(uint32_t va) { uint32_t v; memcpy(&v, (const void *)((uintptr_t)va + g_xbox_mem_offset), 4); return v; }
static float gf(uint32_t va) { float v; memcpy(&v, (const void *)((uintptr_t)va + g_xbox_mem_offset), 4); return v; }
static uint8_t g8(uint32_t va) { return *(const volatile uint8_t *)((uintptr_t)va + g_xbox_mem_offset); }

static float clean(float v, float lo, float hi) { return v >= lo && v <= hi ? v : 0.0f; }   /* NaN fails */
static float pedal(float v) { return v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f; }

static _Atomic int s_menu_open;
static _Atomic int s_trace = -1;        /* -1 = env not read yet */
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int have, air, state;
    uint32_t car;
    float speed;
    uint64_t t, air_since, impact_at, settle_until;
    uint32_t landing_seq, impact_seq;
    float landing_last, impact_last, impact_lat;
    float vel[3];                       /* world velocity at the last commit, for impact_lat */
    uint64_t trace_at, surf_at[4];      /* trace only */
    int surf_shown[4];
} s;

/* Raw read; returns NULL when valid, else why not (for the trace). */
static const char *sample(Nfsu1CarState *o, uint32_t *car_out, int *state_out)
{
    uint32_t rs, mgr, car, attr, ctl;
    *car_out = 0;
    *state_out = -1;
    if (!g_xbox_mem_offset)
        return "no guest memory";
    if (g32(GAMEFLOW) != 6)
        return "not racing";
    rs = g32(RACE_STATE);
    if (!guest_ok(rs, 4))
        return "no race state";
    *state_out = (int)g32(rs);
    if (*state_out == 7 || *state_out == 11)
        return "world frozen";
    if (atomic_load_explicit(&s_menu_open, memory_order_relaxed))
        return "port menu";
    mgr = g32(CAR_MANAGER);
    if (!guest_ok(mgr, 0x2C) || g32(mgr + 0x1C) - 1u > 7u)
        return "no car manager";
    car = *car_out = g32(mgr + 0x28);
    if (!guest_ok(car, CAR_SPAN))
        return "no car";
    attr = g32(car + 0x20);
    if (!guest_ok(attr, 0x1FC))
        return "no car attributes";
    o->rpm = gf(car + 0x3E0);
    o->rpm_max = gf(attr + 0x1F8);
    o->speed = gf(car + 0x3D4);
    o->gear = (int)g32(car + 0x3D8);
    if (!(o->rpm >= 0.0f && o->rpm <= 20000.0f) || !(o->rpm_max > 0.0f && o->rpm_max <= 20000.0f) ||
        !(o->speed >= 0.0f && o->speed <= 150.0f) || o->gear < 0 || o->gear > 10)
        return "value out of range";

    ctl = g32(car + 0x30);
    if (guest_ok(ctl, 0x1E8)) {
        o->throttle = pedal(gf(ctl + 0x1DC));
        o->handbrake = pedal(gf(ctl + 0x1E0));
        o->brake = pedal(gf(ctl + 0x1E4));
    }
    o->airborne = 1;
    for (uint32_t i = 0; i < 4; i++) {
        float x = gf(car + 0x374 + 8 * i), y = gf(car + 0x378 + 8 * i);
        o->on_ground[i] = g8(car + 0x350 + i) != 0;
        o->surface[i] = (uint8_t)g32(car + 0x354 + 4 * i);
        o->slip[i] = clean(sqrtf(x * x + y * y), 0.0f, 1000.0f);
        o->wheel_spin[i] = clean(gf(car + 0x2F0 + 4 * i), -2000.0f, 2000.0f);
        if (o->on_ground[i])
            o->airborne = 0;
    }
    if (o->speed >= DRIFT_MIN_SPEED) {
        float vx = gf(car + 0x70), vy = gf(car + 0x74), vz = gf(car + 0x78);
        float fx = gf(car + 0x90), fy = gf(car + 0x94), fz = gf(car + 0x98);
        float along = vx * fx + vy * fy + vz * fz;
        float lat = sqrtf(fmaxf(0.0f, vx * vx + vy * vy + vz * vz - along * along));
        o->drift_angle = clean(atan2f(fx * vy - fy * vx < 0.0f ? -lat : lat, along), -3.15f, 3.15f);
    }
    if (g32(car + 0x28) == 1) {         /* full physics car: car+0x34 is the physics object */
        uint32_t phys = g32(car + 0x34), eng = guest_ok(phys, 0x4C) ? g32(phys + 0x48) : 0;
        o->nitrous = guest_ok(eng, 0x88) && g32(eng + 0x84) != 0;
    }
    o->drag = g8(DRAG_FLAG) || g32(DRAG_FORCE);
    o->drift_mode = g8(DRIFT_FLAG) || g32(DRIFT_FORCE);
    o->valid = 1;
    return NULL;
}

/* The edges, under s_lock, `now` later than every earlier commit. */
static void edges(Nfsu1CarState *o, uint64_t now, uint32_t car, int state)
{
    if (!o->valid) {
        s.have = 0;
        return;
    }
    if (!s.have || car != s.car || state != s.state)
        s.settle_until = now + SETTLE;
    int settled = now >= s.settle_until;
    float v[3] = { gf(car + 0x70), gf(car + 0x74), gf(car + 0x78) }, fx = gf(car + 0x90), fy = gf(car + 0x94);
    if (s.have) {
        float gap = (float)(now - s.t) * 1e-9f, dv = s.speed - o->speed;
        if (s.air && !o->airborne && settled) {
            o->landing = s.landing_last = (float)(now - s.air_since) * 1e-9f;
            s.landing_seq++;
        }
        if (settled && now - s.t <= IMPACT_MAX_GAP && !o->landing && now - s.impact_at >= IMPACT_HOLD &&
            dv > fmaxf(IMPACT_MIN_DV, IMPACT_DECEL * gap)) {
            o->impact = s.impact_last = dv;
            float dx = v[0] - s.vel[0], dy = v[1] - s.vel[1], dz = v[2] - s.vel[2];
            /* z of forward x dv, drift_angle's sign: + = dv to the left = pushed from the right side */
            float l = (fx * dy - fy * dx) / fmaxf(sqrtf(fx * fx + fy * fy) * sqrtf(dx * dx + dy * dy + dz * dz), 1e-6f);
            s.impact_lat = l != l ? 0.0f : fminf(1.0f, fmaxf(-1.0f, l));   /* NaN (bad guest floats) -> 0 */
            s.impact_seq++;
            s.impact_at = now;
        }
    }
    if (o->airborne && !(s.have && s.air))
        s.air_since = now;
    s.have = 1;
    s.air = o->airborne;
    s.speed = o->speed;
    memcpy(s.vel, v, sizeof v);
    s.car = car;
    s.state = state;
}

static int trace_on(void)
{
    int t = atomic_load_explicit(&s_trace, memory_order_relaxed);
    if (t < 0) {
        const char *e = getenv("NFSU1_CAR_TRACE");
        t = e && e[0] == '1';
        atomic_store_explicit(&s_trace, t, memory_order_relaxed);
    }
    return t;
}

/* What the trace prints for one sample, decided under the lock. */
typedef struct {
    int periodic, surf_mask;
    uint8_t surf_old[4];
    float gap;
} TraceNote;

static void trace_note(TraceNote *n, const Nfsu1CarState *o, uint64_t now)
{
    if (now - s.trace_at >= TRACE_PERIOD) {
        n->periodic = 1;
        s.trace_at = now;
    }
    for (int i = 0; o->valid && i < 4; i++)
        if (o->surface[i] != s.surf_shown[i] && now - s.surf_at[i] >= TRACE_SURF_GAP) {
            n->surf_mask |= 1 << i;
            n->surf_old[i] = (uint8_t)s.surf_shown[i];
            s.surf_shown[i] = o->surface[i];
            s.surf_at[i] = now;
        }
}

static void trace_print(const TraceNote *n, const Nfsu1CarState *o, uint64_t now, const char *why, int state,
                        uint32_t car)
{
    double t = (double)now * 1e-9;
    char line[320];
    if (o->landing > 0.0f)
        fprintf(stderr, "[car] %.3f landing air=%.3fs speed=%.1f #%u\n", t, o->landing, o->speed, o->landing_seq);
    if (o->impact > 0.0f)
        fprintf(stderr, "[car] %.3f impact dv=%.2f dt=%.4f speed=%.1f side %+.2f %c #%u\n", t, o->impact, n->gap,
                o->speed, o->impact_lat, o->impact_lat < -0.5f ? 'L' : o->impact_lat > 0.5f ? 'R' : 'C', o->impact_seq);
    if (n->surf_mask) {
        int k = snprintf(line, sizeof line, "[car] %.3f surface speed=%.1f", t, o->speed);
        for (int i = 0; i < 4; i++)
            if (n->surf_mask & 1 << i)
                k += snprintf(line + k, sizeof line - (size_t)k, " w%d %d->%d", i, n->surf_old[i], o->surface[i]);
        fprintf(stderr, "%s\n", line);
    }
    if (n->periodic && !o->valid)
        fprintf(stderr, "[car] %.3f valid=0 (%s) state=%d car=0x%08X\n", t, why, state, car);
    else if (n->periodic)
        fprintf(stderr,
                "[car] %.3f v=1 st=%d car=0x%08X rpm=%.0f/%.0f spd=%.2f g=%d thr=%.2f brk=%.2f hb=%.2f "
                "gnd=%d%d%d%d surf=%d,%d,%d,%d slip=%.2f,%.2f,%.2f,%.2f spin=%.1f,%.1f,%.1f,%.1f "
                "air=%d drift=%.3f drag=%d dm=%d nos=%d lands=%u impacts=%u\n",
                t, state, car, o->rpm, o->rpm_max, o->speed, o->gear, o->throttle, o->brake, o->handbrake,
                o->on_ground[0], o->on_ground[1], o->on_ground[2], o->on_ground[3],
                o->surface[0], o->surface[1], o->surface[2], o->surface[3],
                o->slip[0], o->slip[1], o->slip[2], o->slip[3],
                o->wheel_spin[0], o->wheel_spin[1], o->wheel_spin[2], o->wheel_spin[3],
                o->airborne, o->drift_angle, o->drag, o->drift_mode, o->nitrous, o->landing_seq, o->impact_seq);
}

int nfsu1_car_state_read(Nfsu1CarState *out)
{
    TraceNote note = {0};
    uint32_t car;
    int state, tracing = trace_on();

    memset(out, 0, sizeof *out);
    pthread_mutex_lock(&s_lock);
    uint64_t now = recomp_now_ns();
    const char *why = sample(out, &car, &state);
    if (why)
        memset(out, 0, sizeof *out);
    if (now > s.t) {                    /* a repeat at the same time gives values, no edges */
        note.gap = s.have ? (float)(now - s.t) * 1e-9f : 0.0f;
        edges(out, now, car, state);
        s.t = now;
        if (tracing)
            trace_note(&note, out, now);
    }
    out->landing_seq = s.landing_seq;   /* kept when not valid */
    out->impact_seq = s.impact_seq;
    out->landing_last = s.landing_last;
    out->impact_last = s.impact_last;
    out->impact_lat = s.impact_lat;
    pthread_mutex_unlock(&s_lock);
    if (tracing)
        trace_print(&note, out, now, why, state, car);
    return out->valid;
}

/* input_ps5.c, each poll of pad 1 (after its lock): the port menu's state,
 * and with the trace on a sample at the game's poll rate. */
void nfsu1_car_state_poll(int menu_open)
{
    atomic_store_explicit(&s_menu_open, menu_open != 0, memory_order_relaxed);
    if (trace_on()) {
        Nfsu1CarState st;
        nfsu1_car_state_read(&st);
    }
}
