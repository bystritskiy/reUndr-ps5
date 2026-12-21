/* Behaviour of haptics_ps5.c: fallback to rumble, pad mode, disconnect, silence, bounded smooth output, the shift tick. */
#define HAPTICS_TEST 1
#include <stdint.h>
static char opt_path[] = "/tmp/haptics_test_XXXXXX";
#define HAPTICS_FILE opt_path
volatile int nfsu1_vibration_pct = 100;
#include <stdio.h>
static FILE *log_f;
#define HAPTICS_LOG (log_f ? log_f : stderr)
#include "haptics_ps5.c"
Nfsu1CarFeedback nfsu1_car_feedback;
#include <assert.h>

static int fail_port_create, fail_push, users_live, ports_live, port_creates, contexts;
static int last_type, last_format, last_mode, mode_calls, vib_calls, fail_mode;
static uint8_t vib[2];
static const float *pcm[64];
int sceAudioOut2Initialize(void) { return (int)0x80268004u; }   /* the game's audio got there first */
int sceAudioOut2UserCreate(uint32_t id, uintptr_t *u) { assert(id == 10 || id == 20); *u = id + 1000; users_live++; return 0; }
int sceAudioOut2UserDestroy(uintptr_t u) { assert(u == 1010 || u == 1020); users_live--; return 0; }
int sceAudioOut2ContextResetParam(AudioContextParam *p) { memset(p, 0, sizeof *p); return 0; }
int sceAudioOut2ContextQueryMemory(const AudioContextParam *p, size_t *n)
{ assert(p->max_ports == 2 && p->queue_depth == 2 && p->num_grains == 256 && p->flags == 1); *n = 4096; return 0; }
int sceAudioOut2ContextCreate(const AudioContextParam *p, void *b, size_t n, AudioContext *c)
{ (void)p; assert(b && (uintptr_t)b % 16384 == 0 && n == 4096); *c = 7; contexts++; return 0; }
int sceAudioOut2PortCreate(AudioContext c, const AudioPortParam *p, AudioPort *out)
{
    assert(c == 7 && p->sampling_freq == 48000 && p->flags == 0 && (p->user_handle == 1010 || p->user_handle == 1020));
    last_type = p->port_type; last_format = (int)p->data_format;
    if (fail_port_create) return -1;
    *out = (AudioPort)port_creates++; ports_live++; return 0;
}
int sceAudioOut2PortDestroy(AudioPort p) { assert(p < 64); ports_live--; return 0; }
int sceAudioOut2PortGetState(AudioPort p, AudioPortState *s) { (void)p; s->output = 1; s->channels = 2; return 0; }
int sceAudioOut2PortSetAttributes(AudioPort p, const AudioAttribute *a, uint32_t n)
{ assert(p < 64 && n == 1 && a->id == 0 && a->size == 8); pcm[p] = *(const float *const *)a->value; return 0; }
int sceAudioOut2ContextAdvance(AudioContext c) { assert(c == 7); return 0; }
int sceAudioOut2ContextPush(AudioContext c, uint32_t b) { assert(c == 7 && b == 1); return fail_push ? -1 : 0; }
int scePadSetVibrationMode(int h, int m) { assert(h >= 100); mode_calls++; last_mode = m; return fail_mode && m != 2 ? -1 : 0; }
int scePadSetVibration(int h, const void *d) { assert(h >= 100); memcpy(vib, d, 2); vib_calls++; return 0; }

/* `grains` grains of pad 1 (port `p`): both channels equal, within the limit, no step bigger than `max_step`. */
static float last, max_step, max_abs;
static void run(AudioPort p, int grains)
{
    for (int g = 0; g < grains; g++) {
        assert(step());
        for (int n = 0; n < GRAIN; n++) {
            float l = pcm[p][2 * n], r = pcm[p][2 * n + 1];
            assert(l == r && fabsf(l) <= LIMIT);
            if (fabsf(l - last) > max_step) max_step = fabsf(l - last);
            if (fabsf(l) > max_abs) max_abs = fabsf(l);
            last = l;
        }
    }
}
static int silent(AudioPort p) { for (int n = 0; n < GRAIN * 2; n++) if (pcm[p][n] != 0.0f) return 0; return 1; }

/* The car as the reader would give it; invalid unless a test says so. */
static Nfsu1CarState g_car;
int nfsu1_car_state_read(Nfsu1CarState *out)
{
    *out = g_car;
    if (!g_car.valid) {                 /* zeroed, the counters kept: as car_state_ps5.c */
        memset(out, 0, offsetof(Nfsu1CarState, landing_seq));
    }
    return out->valid;
}
/* Grains of car feel on pad 1, within the limit on both sides. Since cstart(): the left samples that were not 0,
 * the last of them, and each side's largest value. */
static int car_on, car_last, car_at, car_bursts, car_quiet;   /* bursts: left onsets after >= 5 ms of 0 */
static float car_max[2];
static void cstart(void) { car_on = car_at = car_bursts = 0; car_quiet = 240; car_last = -1; car_max[0] = car_max[1] = 0.0f; }
static void crun(AudioPort p, int grains)
{
    for (int g = 0; g < grains; g++) {
        assert(step());
        for (int n = 0; n < GRAIN; n++, car_at++)
            for (int c = 0; c < 2; c++) {
                float v = fabsf(pcm[p][2 * n + c]);
                assert(v <= LIMIT);
                if (v > car_max[c]) car_max[c] = v;
                if (c == 0 && v == 0.0f) car_quiet++;
                if (v != 0.0f && c == 0) { car_on++; car_last = car_at; car_bursts += car_quiet >= 240; car_quiet = 0; }
            }
    }
}
/* A car doing everything at once: fast, on the throttle near the limiter, sliding, wheels spinning, on nitrous. */
static void busy(void)
{
    memset(&g_car, 0, offsetof(Nfsu1CarState, landing_seq));
    g_car.valid = 1; g_car.rpm = 7500; g_car.rpm_max = 8000; g_car.speed = 50; g_car.throttle = 1; g_car.gear = 3;
    for (int w = 0; w < 4; w++) { g_car.on_ground[w] = 1; g_car.slip[w] = 6; g_car.wheel_spin[w] = 220; }
    g_car.drift_angle = 0.4f; g_car.nitrous = 1;
}
/* A landing or an impact as the reader counts it; its one-shot field went to another reader (the car trace). */
static void land(float s) { g_car.landing = 0; g_car.landing_last = s; g_car.landing_seq++; }
static void crash(float v) { g_car.impact = 0; g_car.impact_last = v; g_car.impact_lat = 0; g_car.impact_seq++; }
static int log_lines(const char *what)
{
    char line[256]; int n = 0;
    fflush(log_f); rewind(log_f);
    while (fgets(line, sizeof line, log_f)) n += strstr(line, what) != NULL;
    return n;
}
/* An impact of `v` m/s on side `lat` (the reader's sign), then 100 grains (past the cooldown): each side's peak, the
 * length in samples, and the shortest and longest half period of the louder side (between zero crossings). */
static void thud(AudioPort p, float v, float lat, float pk[2], int *len, int *hp_min, int *hp_max)
{
    crash(v); g_car.impact_lat = lat;
    pk[0] = pk[1] = 0.0f; *len = 0; *hp_min = 1 << 30; *hp_max = 0;
    float prev = 0.0f;
    for (int g = 0, at = 0, cross = -1; g < 100; g++) {
        assert(step());
        for (int n = 0; n < GRAIN; n++, at++) {
            float l = pcm[p][2 * n], r = pcm[p][2 * n + 1], y = fabsf(l) >= fabsf(r) ? l : r;
            pk[0] = fmaxf(pk[0], fabsf(l)); pk[1] = fmaxf(pk[1], fabsf(r));
            if (y == 0.0f) continue;
            *len = at + 1;
            if (prev != 0.0f && (prev < 0.0f) != (y < 0.0f)) {
                if (cross >= 0) { *hp_min = at - cross < *hp_min ? at - cross : *hp_min; *hp_max = at - cross > *hp_max ? at - cross : *hp_max; }
                cross = at;
            }
            prev = y;
        }
    }
}
/* The shift tick alone: its length in samples and its peak. */
static int tick_drag;
static void tick(AudioPort p, int *len, float *peak)
{
    *len = 0; *peak = 0.0f;
    assert(nfsu1_haptics_shift(0, tick_drag) == 1);
    for (int g = 0, at = 0; g < 16; g++) {
        assert(step());
        for (int n = 0; n < GRAIN; n++, at++)
            if (pcm[p][2 * n] != 0.0f) { *len = at + 1; if (fabsf(pcm[p][2 * n]) > *peak) *peak = fabsf(pcm[p][2 * n]); }
    }
}

int main(void)
{
    int fd = mkstemp(opt_path); assert(fd >= 0); close(fd); unlink(opt_path);
    setenv("NFSU1_HAPTICS", "1", 1);
    setenv("NFSU1_CAR_TRACE", "1", 1);      /* the event lines */
    const uint8_t legacy[2] = { 0x80, 0x80 }, legacy2[2] = { 0x33, 0x44 };

    /* Port open fails: the pad keeps its rumble and mode, and nothing is retried until the pad comes again. */
    fail_port_create = 1;
    nfsu1_haptics_bind(0, 10);
    assert(atomic_load(&s_strength) == 200);     /* the default; the numbers below are at 100% */
    atomic_store(&s_strength, 100);
    assert(!step() && !ports_live && !users_live && contexts == 1);
    assert(!nfsu1_haptics_motors(0, 0x8000, 0, legacy));
    nfsu1_haptics_update(0, 100, 0);
    assert(!mode_calls && !vib_calls);
    int creates = port_creates;
    assert(!step() && port_creates == creates);

    /* A reconnect opens it: port type 6, 2 ch float; the motors get 0 and the pad mode 1, once per handle. */
    fail_port_create = 0;
    nfsu1_haptics_bind(0, -1); nfsu1_haptics_bind(0, 10);
    AudioPort p = (AudioPort)port_creates;
    assert(step() && ports_live == 1 && users_live == 1 && last_type == 6 && last_format == 0x200);
    assert(nfsu1_haptics_motors(0, 0xFFFF, 0xFFFF, legacy) == 1);
    nfsu1_haptics_update(0, 100, 0);
    assert(last_mode == 1 && vib_calls == 1 && !vib[0] && !vib[1]);
    nfsu1_haptics_update(0, 100, 0); assert(vib_calls == 1 && mode_calls == 1);
    nfsu1_haptics_update(0, 101, 0); assert(mode_calls == 2 && last_mode == 1);   /* a new handle starts in mode 2 */

    /* Full motors plus a drag tick: bounded, both actuators, no clicks. */
    s_shift = 2;
    assert(nfsu1_haptics_shift(0, 0) == 1);
    last = pcm[p][2 * (GRAIN - 1)];     /* where the grain before ended */
    run(p, 120);
    assert(max_abs > 0.6f && max_step < 0.08f);     /* the knee bends the sum */

    /* Vibration 0 (read every grain, the title sends nothing new): exact silence, and no tick. */
    nfsu1_vibration_pct = 0;
    run(p, 60); run(p, 1); assert(silent(p));
    assert(nfsu1_haptics_shift(0, 1) == 1);
    run(p, 12); assert(silent(p));
    nfsu1_vibration_pct = 100;

    /* The tick alone (not through the knee): the normal clunk 70 ms near 0.7, drag 40 ms near 0.85 (x Vibration). */
    int len; float peak;
    nfsu1_haptics_motors(0, 0, 0, legacy);
    run(p, 60); assert(silent(p));
    s_shift = 1; tick(p, &len, &peak);
    assert(len > 3300 && len <= 3360 && peak > 0.6f && peak <= 0.71f);
    /* A click: up from nothing within 1 ms (the attack is 0.5 ms). */
    assert(nfsu1_haptics_shift(0, 0) == 1); assert(step());
    float early = 0.0f;
    for (int n = 0; n < 48; n++) early = fmaxf(early, fabsf(pcm[p][2 * n]));
    assert(early > 0.4f);
    run(p, 12);
    s_shift = 2; tick(p, &len, &peak);
    assert(len > 1880 && len <= 1920 && peak > 0.65f && peak <= 0.86f);
    /* Default: the drag style only in a drag race; NFSU1_HAPTICS_SHIFT=1 keeps it light there too. */
    s_shift = 3; tick(p, &len, &peak); assert(len > 3300);
    /* (the drag tick's phase runs on from the tick before, so its peak through the knee moves a little) */
    tick_drag = 1; tick(p, &len, &peak); assert(len > 1880 && len <= 1920 && peak > 0.6f);
    s_shift = 1; tick(p, &len, &peak); assert(len > 3300 && peak <= 0.71f);
    s_shift = 3;
    nfsu1_vibration_pct = 50; tick(p, &len, &peak); assert(peak > 0.32f && peak <= 0.43f);
    nfsu1_vibration_pct = 100;

    /* The port menu open on pad 1: motors fade out and no tick. */
    nfsu1_haptics_motors(0, 0xFFFF, 0xFFFF, legacy);
    nfsu1_haptics_update(0, 101, 1);
    run(p, 60); run(p, 1); assert(silent(p));
    assert(nfsu1_haptics_shift(0, 0) == 1); run(p, 12); assert(silent(p));
    nfsu1_haptics_update(0, 101, 0);
    run(p, 20); assert(!silent(p));

    /* A second pad bound but idle: still one player, the tick stays. Rumbled by the title: two players, no tick
     * (both cars feed the one gear value). */
    nfsu1_haptics_bind(1, 20);
    assert(step() && ports_live == 2);
    unsigned seq = atomic_load(&s_shift_seq);
    assert(nfsu1_haptics_shift(0, 0) == 1 && atomic_load(&s_shift_seq) == seq + 1);
    nfsu1_haptics_motors(1, 0x2000, 0, legacy);
    seq = atomic_load(&s_shift_seq);
    assert(nfsu1_haptics_shift(0, 0) == 1 && atomic_load(&s_shift_seq) == seq);
    nfsu1_haptics_bind(1, -1);
    assert(step() && ports_live == 1 && users_live == 1);

    /* Push fails: ports closed, mode 2 back and the title's last motor bytes resent; no retry until a new bind. */
    nfsu1_haptics_motors(0, 0x3333, 0x4444, legacy2);
    fail_push = 1;
    assert(step() && !ports_live && !users_live);
    fail_push = 0;
    assert(!nfsu1_haptics_motors(0, 0x3333, 0x4444, legacy2));
    nfsu1_haptics_update(0, 101, 0);
    assert(last_mode == 2 && vib[0] == 0x33 && vib[1] == 0x44);
    assert(!step() && !ports_live);

    /* Disconnect closes the port at once; the next connect opens a new one. */
    nfsu1_haptics_bind(0, 10);
    assert(step() && ports_live == 1);
    nfsu1_haptics_bind(0, -1);
    assert(!step() && !ports_live && !users_live && !nfsu1_haptics_motors(0, 0, 0, legacy));
    /* Back on a new handle with no port (it fails to open): nothing old is resent to it. */
    nfsu1_haptics_motors(0, 0x9000, 0x9000, legacy2);
    nfsu1_haptics_update(0, 101, 0);
    nfsu1_haptics_bind(0, -1); fail_port_create = 1; nfsu1_haptics_bind(0, 10);
    assert(!step());
    int vc = vib_calls, mc = mode_calls;
    nfsu1_haptics_update(0, 104, 0);
    assert(vib_calls == vc && mode_calls == mc);
    fail_port_create = 0;
    nfsu1_haptics_bind(0, -1); assert(!step());

    /* The pad refuses the haptics mode: rumble at once (mode 2, the title's bytes), the port closes, no retry. */
    fail_mode = 1;
    nfsu1_haptics_bind(0, 10);
    assert(step() && ports_live == 1);
    nfsu1_haptics_motors(0, 0x3333, 0x4444, legacy2);
    nfsu1_haptics_update(0, 105, 0);
    assert(last_mode == 2 && vib[0] == 0x33 && vib[1] == 0x44);
    assert(!nfsu1_haptics_motors(0, 0x3333, 0x4444, legacy2));
    assert(!step() && !ports_live && !users_live);
    vc = vib_calls; nfsu1_haptics_update(0, 105, 0); assert(vib_calls == vc);
    fail_mode = 0;
    nfsu1_haptics_bind(0, -1); assert(!step());

    /* Switched off in the menu: a fade, a silent grain, then the port closes; rumble back. */
    nfsu1_haptics_bind(0, 10);
    p = (AudioPort)port_creates;
    assert(step() && ports_live == 1);
    nfsu1_haptics_motors(0, 0xFFFF, 0xFFFF, legacy);
    nfsu1_haptics_update(0, 102, 0);
    last = 0; max_step = 0; run(p, 40);
    s_env_on = 0;
    run(p, 1); assert(pcm[p][2 * (GRAIN - 1)] == 0.0f || fabsf(pcm[p][2 * (GRAIN - 1)]) < 0.01f);
    assert(!nfsu1_haptics_motors(0, 0xFFFF, 0xFFFF, legacy));
    run(p, 1); assert(silent(p));
    assert(!step() && !ports_live && !users_live && max_step < 0.08f);

    /* The menu row: kept in its own file; the env hides it. */
    assert(!nfsu1_haptics_option_shown());
    nfsu1_haptics_set_option(0); nfsu1_haptics_set_option(1);     /* on is the default: 1 alone saves nothing */
    FILE *f = fopen(opt_path, "r"); int on = 0;
    assert(f && fscanf(f, "haptics=%d", &on) == 1 && on == 1); fclose(f);
    unsetenv("NFSU1_HAPTICS"); s_env_on = -1; atomic_store(&s_menu_on, 0);
    settings();
    assert(enabled() && nfsu1_haptics_option() && nfsu1_haptics_option_shown());
    /* Haptics Strength: kept next to it, read back; a file from before it (haptics= only) gets 200%. */
    assert(nfsu1_haptics_strength_shown() && nfsu1_haptics_strength() == 1);
    nfsu1_haptics_set_strength(5);
    char line[64]; int pct = 0;
    f = fopen(opt_path, "r"); assert(f && fgets(line, sizeof line, f) && fscanf(f, "strength=%d", &pct) == 1 && pct == 400);
    fclose(f);
    atomic_store(&s_strength, 100); settings(); assert(nfsu1_haptics_strength() == 5 && nfsu1_haptics_option());
    f = fopen(opt_path, "w"); fputs("haptics=1\n", f); fclose(f);
    settings(); assert(atomic_load(&s_strength) == 200 && nfsu1_haptics_option());
    f = fopen(opt_path, "w"); fputs("haptics=0\nstrength=333\n", f); fclose(f);
    settings(); assert(atomic_load(&s_strength) == 200 && !nfsu1_haptics_strength_shown());
    unlink(opt_path);
    /* No file: on, 200%, every effect 100%, drag shift 91%. A file without haptics= is on too; NFSU1_HAPTICS=0 wins. */
    settings();
    assert(enabled() && nfsu1_haptics_option() && atomic_load(&s_strength) == 200 && nfsu1_haptics_drag_shift() == 91);
    for (int e = 0; e < E_COUNT; e++) assert(nfsu1_haptics_effect(e) == 100);
    f = fopen(opt_path, "w"); fputs("strength=300\n", f); fclose(f);
    settings(); assert(enabled() && atomic_load(&s_strength) == 300);
    setenv("NFSU1_HAPTICS", "0", 1); settings(); assert(!enabled() && !nfsu1_haptics_option_shown());
    unsetenv("NFSU1_HAPTICS"); s_env_on = -1;
    /* Without NFSU1_CAR_TRACE no event is kept for the log. */
    unsigned head = atomic_load(&s_ev_head);
    unsetenv("NFSU1_CAR_TRACE"); settings(); ev_log(EV_AIR, 0, 1.0f, 0.0f); assert(atomic_load(&s_ev_head) == head);
    setenv("NFSU1_CAR_TRACE", "1", 1); settings(); ev_log(EV_AIR, 0, 1.0f, 0.0f); assert(atomic_load(&s_ev_head) == head + 1);
    atomic_store(&s_strength, 100);
    unlink(opt_path);

    /* NFSU1_HAPTICS_FMT=s16: the same port as 2 ch S16. */
    s_fmt_s16 = 1;
    nfsu1_haptics_bind(0, -1); nfsu1_haptics_bind(0, 10);
    assert(step() && last_format == 0x201);
    s_fmt_s16 = 0;

    /* ── Car layers ── */
    assert(parse_layers("road,skid") == (L_ROAD | L_SKID) && parse_layers("-engine,-speed") == (L_ALL & ~(L_ENGINE | L_SPEED)));
    assert(parse_layers("bogus") == 0 && parse_layers("") == L_ALL);
    nfsu1_haptics_bind(0, -1); nfsu1_haptics_bind(0, 10);
    p = (AudioPort)port_creates;
    assert(step());
    nfsu1_haptics_update(0, 103, 0);
    atomic_store(&s_ev_tail, atomic_load(&s_ev_head)); atomic_store(&s_ev_lost, 0);   /* the log from here on */

    /* No car (the reader says invalid): the title's rumble at the reduced weight, both sides alike. */
    nfsu1_haptics_motors(0, 0xFFFF, 0xFFFF, legacy);
    memset(&g_car, 0, sizeof g_car);
    last = pcm[p][2 * (GRAIN - 1)]; max_abs = max_step = 0; run(p, 60);
    assert(max_abs > 0.45f && max_abs <= 0.6f * BAND_GAIN * 2 + 0.001f && max_step < 0.08f);

    /* The car found, every input 0, the title still rumbling: silence. The rumble is not the basis. */
    g_car.valid = 1; g_car.rpm_max = 8000;
    for (int w = 0; w < 4; w++) g_car.on_ground[w] = 1;
    crun(p, 60); cstart(); crun(p, 1); assert(!car_on);

    /* Each continuous layer alone: heard with its input, exactly silent with its input at 0 (the rest still busy). */
    static const int one[] = { L_ROAD, L_SPEED, L_SKID, L_SPIN, L_ENGINE, L_NITROUS };
    for (unsigned j = 0; j < sizeof one / sizeof *one; j++) {
        s_layers = one[j];
        busy(); cstart(); crun(p, 60); assert(car_on > 0);
        switch (one[j]) {
        case L_ROAD: g_car.speed = 0; break;
        case L_SPEED: g_car.speed = 30; break;          /* under 120 km/h */
        case L_SKID: g_car.drift_angle = 0; for (int w = 0; w < 4; w++) g_car.slip[w] = 0; break;
        case L_SPIN: for (int w = 0; w < 4; w++) g_car.wheel_spin[w] = 50 / WHEEL_R; break;   /* rolling, no spin */
        case L_ENGINE: g_car.throttle = 0; break;
        case L_NITROUS: g_car.nitrous = 0; break;
        }
        crun(p, 400); cstart(); crun(p, 2); assert(!car_on);
    }
    /* In the air: no grip, so road, speed, skid and spin go quiet fast; the engine stays, lighter. */
    s_layers = L_ROAD | L_SPEED | L_SKID | L_SPIN; busy(); g_car.speed = 60; cstart(); crun(p, 60); assert(car_on > 0);
    g_car.airborne = 1; for (int w = 0; w < 4; w++) g_car.on_ground[w] = 0;
    crun(p, 80); cstart(); crun(p, 2); assert(!car_on);
    s_layers = L_ENGINE; crun(p, 60); cstart(); crun(p, 60);
    assert(car_on > 0 && car_max[0] <= ENGINE_MAX * 1.5f * AIR_ENGINE + 0.001f);

    /* Landing after 2 s in the air: one transient (a double hit, 250 ms), by the counter, though another reader
     * took the one-shot value. */
    s_layers = L_LANDING; busy(); crun(p, 200); cstart(); crun(p, 2); assert(!car_on);
    cstart(); land(2.0f); crun(p, 200);
    assert(car_on > 0 && car_last < 12000 + GRAIN && car_max[0] > 0.4f && car_max[0] <= 0.9f * 0.625f + 0.01f);
    /* Impacts: big from 6 m/s = 300 ms, clipped at the limit; small = 150 ms, still clearly felt; a nudge = nothing. */
    s_layers = L_IMPACT; cstart(); crash(15.0f); crun(p, 200);
    assert(car_on > 0 && car_last < 14400 + GRAIN && car_max[0] >= LIMIT);
    cstart(); crash(1.5f); crun(p, 200);
    assert(car_on > 0 && car_last < 7200 + GRAIN && car_max[0] > 0.3f && car_max[0] < LIMIT);
    cstart(); crash(0.5f); crun(p, 10); assert(!car_on);
    /* A wall scrape: hits every 50 ms play once a cooldown, not each time. */
    cstart(); crash(3.0f); crun(p, 2);
    for (int n = 0; n < 9; n++) { crash(3.0f); crun(p, 9); }
    assert(car_last < 48000);
    unsigned before = atomic_load(&s_ev_head);
    cstart(); for (int n = 0; n < 4; n++) { crash(3.0f); crun(p, 9); }
    assert(atomic_load(&s_ev_head) - before <= 2);
    crun(p, 200);
    /* An impact is the strongest thing: everything busy peaks lower than a big hit, which ducks the rest. */
    s_layers = L_ALL; busy(); g_car.nitrous = 0; cstart(); crun(p, 200); float busy_max = fmaxf(car_max[0], car_max[1]);
    cstart(); crash(8.0f); crun(p, 2);
    assert(busy_max < 0.9f && car_max[0] >= LIMIT);
    crun(p, 200); s_layers = L_ALL;

    /* The title's own rumble calls (events, not its motor mix): Impact also fires ours, the stronger one wins within
     * 100 ms (one transient); Gear Grind and Burnout are logged; nothing with the title's call for a lost car. */
    s_layers = L_IMPACT | L_TITLE | L_SHIFT | L_SPIN; busy(); crun(p, 100);
    for (int w = 0; w < 4; w++) g_car.wheel_spin[w] = 50 / WHEEL_R;     /* rolling: spin quiet until the burnout */
    crun(p, 100);
    before = atomic_load(&s_ev_head);
    cstart(); crash(2.0f);
    nfsu1_car_feedback.fx_last[0] = 40.0f; nfsu1_car_feedback.fx_count[0]++;
    crun(p, 200);
    assert(car_max[0] >= LIMIT && car_last < 19200 + GRAIN);
    nfsu1_car_feedback.fx_count[7]++; nfsu1_car_feedback.fx_last[7] = 1.0f;
    nfsu1_car_feedback.fx_count[11]++; nfsu1_car_feedback.fx_last[11] = 8.0f;
    crun(p, 100);
    g_car.valid = 0; nfsu1_car_feedback.fx_count[0]++; crun(p, 100);
    g_car.valid = 1; crun(p, 100);

    /* Skid on the left wheels only: the left actuator; NFSU1_HAPTICS_SWAP_LR=1 moves it right. */
    s_layers = L_SKID; busy(); g_car.drift_angle = 0;
    g_car.slip[0] = g_car.slip[2] = 9; g_car.slip[1] = g_car.slip[3] = 0;
    cstart(); crun(p, 100); assert(car_max[0] > 0.2f && car_max[1] == 0.0f);
    s_swap_lr = 1; crun(p, 400); cstart(); crun(p, 100); assert(car_max[1] > 0.2f && car_max[0] == 0.0f);
    s_swap_lr = 0;

    /* Everything at once, gain 2, with a landing, a big impact, a road bump and a drag tick: within the limit. */
    s_layers = L_ALL; s_gain = 2.0f; busy();
    land(3.0f); crash(20.0f); g_car.surface[0] = g_car.surface[1] = 25;
    assert(nfsu1_haptics_shift(0, 1) == 1);
    cstart(); crun(p, 1); crun(p, 100);
    assert(car_max[0] > 0.9f && car_max[1] > 0.9f);
    s_gain = 1.0f;

    /* The port menu with a car: silence. */
    nfsu1_haptics_update(0, 103, 1);
    crun(p, 400); cstart(); crun(p, 1); assert(!car_on);
    nfsu1_haptics_update(0, 103, 0);

    /* The gear tick takes the drag style from the car's own drag flag (default auto); SHIFT=1 keeps it light. */
    s_layers = L_SHIFT; memset(&g_car, 0, offsetof(Nfsu1CarState, landing_seq)); g_car.valid = 1; g_car.drag = 1;
    nfsu1_haptics_motors(0, 0, 0, legacy);
    crun(p, 400); cstart(); crun(p, 1); assert(!car_on);
    s_shift = 3; tick_drag = 0; tick(p, &len, &peak); assert(len > 1880 && len <= 1920 && peak > 0.65f);
    s_shift = 1; tick(p, &len, &peak); assert(len > 3300 && peak <= 0.71f);
    g_car.drag = 0; s_shift = 3; tick(p, &len, &peak); assert(len > 3300);
    s_layers = L_ALL & ~L_SHIFT; g_car.drag = 1; tick(p, &len, &peak); assert(len == 0);
    /* Drag: the "shift now" cue in the window (0.91-0.97 of rpm_max): ~12 ticks a second, none under it, stopped by the
     * gear change until the rpm has fallen under the window, a buzz (no ticks) above it. */
    s_layers = L_DRAG; memset(&g_car, 0, offsetof(Nfsu1CarState, landing_seq));
    g_car.valid = 1; g_car.drag = 1; g_car.rpm_max = 8000; g_car.gear = 3; g_car.throttle = 1;
    for (int w = 0; w < 4; w++) g_car.on_ground[w] = 1;
    g_car.rpm = 6400; crun(p, 100); cstart(); crun(p, 20);
    assert(!car_on);
    g_car.rpm = 7440; cstart(); crun(p, 188);
    assert(car_bursts >= 10 && car_bursts <= 13 && car_max[0] > 0.2f && car_max[0] < LIMIT);
    g_car.rpm = 6800; crun(p, 20); cstart(); crun(p, 20); assert(!car_on);
    g_car.rpm = 7440; cstart(); crun(p, 40); assert(car_on > 0);
    g_car.gear = 4; crun(p, 10); cstart(); crun(p, 40); assert(!car_on);
    g_car.rpm = 5000; crun(p, 2); g_car.rpm = 7440; cstart(); crun(p, 40); assert(car_on > 0);
    g_car.rpm = 7900; crun(p, 10); cstart(); crun(p, 40); assert(car_on > 0 && car_bursts <= 1 && car_max[0] < LIMIT);
    /* The drag engine follows the whole range (40..220 Hz), louder with rpm; outside drag a pulse per firing. */
    s_layers = L_ENGINE; g_car.rpm = 7000; crun(p, 2);
    float hz_hi = s_car.hz_eng, eng_hi = s_car.to_eng;
    g_car.rpm = 2000; crun(p, 2);
    assert(hz_hi > 190.0f && hz_hi < 200.0f && s_car.hz_eng < 90.0f && eng_hi > 1.5f * s_car.to_eng);
    g_car.drag = 0; g_car.rpm = 7000; crun(p, 2); assert(s_car.hz_eng == 120.0f);
    g_car.drag = 1; s_layers = 0; crun(p, 400);
    /* The drag tick by shift: in the window crisp and full, early duller and shorter, late (over-rev) rough. */
    s_layers = L_SHIFT; s_shift = 3; tick_drag = 0;
    g_car.gear = 2; g_car.rpm = 7440; crun(p, 40);
    g_car.gear = 3; g_car.rpm = 5200; tick(p, &len, &peak);
    assert(len > 1880 && len <= 1920 && peak > 0.6f);   /* the phase runs on from the tick before */
    g_car.rpm = 6400; crun(p, 40); g_car.gear = 4; g_car.rpm = 4800; tick(p, &len, &peak);
    assert(len <= 1200 && peak < 0.5f);
    g_car.rpm = 8000; crun(p, 40); g_car.gear = 5; g_car.rpm = 6000; tick(p, &len, &peak);
    assert(len > 1880 && peak > 0.3f && peak <= 0.86f);
    crun(p, 40);

    /* NaN from the reader does not latch the engine silent. */
    s_layers = L_ENGINE; busy(); g_car.throttle = NAN; g_car.rpm = NAN; crun(p, 2);
    busy(); cstart(); crun(p, 60); assert(car_on > 0);
    /* Strength scales everything: the road at 200% is twice 100% (cap included), gain on top; engine 400% / 50% = 8. */
    s_layers = L_ROAD; busy(); g_car.speed = VMAX; crun(p, 2);
    float road100 = s_car.to_road[0];
    atomic_store(&s_strength, 200); crun(p, 2); assert(fabsf(s_car.to_road[0] - 2 * road100) < 1e-6f);
    s_gain = 2.0f; crun(p, 2); assert(fabsf(s_car.to_road[0] - 4 * road100) < 1e-6f);
    s_gain = 1.0f;
    s_layers = L_ENGINE; busy();
    atomic_store(&s_strength, 50); crun(p, 400); cstart(); crun(p, 60); float e50 = car_max[0];  /* road gone */
    atomic_store(&s_strength, 400); crun(p, 100); cstart(); crun(p, 60); float e400 = car_max[0];
    assert(e400 / e50 > 7.5f && e400 / e50 < 8.5f);
    /* At 200% everything steady at once is felt but under the limit; at 400% with every event the limit holds and an
     * impact still tops the rest. */
    atomic_store(&s_strength, 200); s_layers = L_ALL; busy(); crun(p, 100); cstart(); crun(p, 200);
    assert(car_max[0] > 0.5f && car_max[0] < 0.9f && car_max[1] < 0.9f);
    atomic_store(&s_strength, 400); land(3.0f); crash(20.0f); cstart(); crun(p, 100);
    assert(car_max[0] >= LIMIT && car_max[1] >= LIMIT);
    crun(p, 200); atomic_store(&s_strength, 100);

    /* The event lines: printed by the report, at most 10 a second; what was held back comes in the next second. */
    log_f = tmpfile(); assert(log_f);
    s_rep_window = 0;
    nfsu1_haptics_report();
    assert(log_lines("[PS5 haptics]") == 10 && atomic_load(&s_ev_head) != atomic_load(&s_ev_tail));
    nfsu1_haptics_report(); assert(log_lines("[PS5 haptics]") == 10);       /* the same second */
    for (int n = 0; n < 40 && atomic_load(&s_ev_head) != atomic_load(&s_ev_tail); n++) {
        s_rep_window = 0; nfsu1_haptics_report();
    }
    assert(atomic_load(&s_ev_head) == atomic_load(&s_ev_tail));
    assert(log_lines("event impact 15.0 m/s amp 0.95 side C +0.00 (src car)") == 1 && log_lines("not logged") == 0);
    assert(log_lines("event impact 40.0 lvl amp 0.95 side C +0.00 (src title)") == 1);
    assert(log_lines("event landing 2.00 s air") == 1 && log_lines("event shift drag y") >= 1);
    assert(log_lines("event grind") == 1 && log_lines("event burnout 8.0 lvl") == 1 && log_lines("car found") >= 1);
    assert(log_lines("airborne at") >= 1);
    assert(log_lines("event shift drag y gear 2->3 rpm 7440/8000 (0.93 in window)") == 1);
    assert(log_lines("gear 3->4 rpm 6400/8000 (0.80 early)") == 1 && log_lines("gear 4->5 rpm 8000/8000 (1.00 late)") == 1);
    fclose(log_f); log_f = NULL;

    /* ── Effect rows, smooth/rough road, the impact's onset ── */
    log_f = tmpfile(); assert(log_f);
    /* Rows: percent, default 100, clamped; live; kept in the file next to the rest; a file from before them (or with
     * unknown keys, bad values) gives 100 each and the drag shift 91. */
    assert(!strcmp(nfsu1_haptics_effect_name(0), "Road (smooth)") && !strcmp(nfsu1_haptics_effect_name(12), "Title Rumble"));
    assert(!nfsu1_haptics_effect_name(13) && !nfsu1_haptics_effect_name(-1));
    for (int e = 0; e < E_COUNT; e++) assert(nfsu1_haptics_effect(e) == 100);
    assert(nfsu1_haptics_drag_shift() == 91);
    nfsu1_haptics_set_effect(E_IMPACT, 120); nfsu1_haptics_set_effect(E_SKID, 250); nfsu1_haptics_set_effect(E_RUMBLE, -5);
    nfsu1_haptics_set_drag_shift(93);
    assert(nfsu1_haptics_effect(E_IMPACT) == 120 && nfsu1_haptics_effect(E_SKID) == 200 && nfsu1_haptics_effect(E_RUMBLE) == 0);
    assert(log_lines("[PS5 haptics] impact 120%") == 1 && log_lines("[PS5 haptics] drag shift 0.93") == 1);
    for (int e = 0; e < E_COUNT; e++) atomic_store(&s_fx_pct[e], 100);
    atomic_store(&s_drag_pct, 90);
    settings();
    assert(nfsu1_haptics_effect(E_IMPACT) == 120 && nfsu1_haptics_effect(E_SKID) == 200 && nfsu1_haptics_effect(E_RUMBLE) == 0);
    assert(nfsu1_haptics_drag_shift() == 93 && nfsu1_haptics_option() && atomic_load(&s_strength) == 100);
    f = fopen(opt_path, "w"); fputs("haptics=1\nstrength=150\nbogus=3\nimpact=201\nengine=x\nspeed=40\ndrag_shift=99\n", f); fclose(f);
    settings();
    assert(nfsu1_haptics_effect(E_IMPACT) == 100 && nfsu1_haptics_effect(E_ENGINE) == 100 && nfsu1_haptics_effect(E_SPEED) == 40);
    assert(nfsu1_haptics_drag_shift() == 91 && atomic_load(&s_strength) == 150);
    f = fopen(opt_path, "w"); fputs("haptics=1\nstrength=100\n", f); fclose(f);
    settings();
    for (int e = 0; e < E_COUNT; e++) assert(nfsu1_haptics_effect(e) == 100);
    /* A layer off by NFSU1_HAPTICS_LAYERS shows 0; moving its row turns it on. */
    s_layers = L_ALL & ~L_IMPACT; assert(nfsu1_haptics_effect(E_IMPACT) == 0);
    nfsu1_haptics_set_effect(E_IMPACT, 100); assert(s_layers == L_ALL && nfsu1_haptics_effect(E_IMPACT) == 100);
    unlink(opt_path);

    /* Each continuous row scales its goal: 200% is twice 100%, 0% is none (and silent). */
    struct { int e; float *goal; } rows[] = {
        { E_ROAD_ROUGH, &s_car.to_road[0] }, { E_SPEED, &s_car.to_fast }, { E_SKID, &s_car.to_skid[0] },
        { E_SPIN, &s_car.to_spin[0] }, { E_ENGINE, &s_car.to_eng }, { E_NITROUS, &s_car.to_nos },
    };
    s_rough_ids[0] = 5;                 /* none is known yet: the test names one */
    s_layers = L_ALL; busy(); g_car.speed = 60;
    for (int w = 0; w < 4; w++) g_car.surface[w] = 5;
    crun(p, 4);
    for (unsigned j = 0; j < sizeof rows / sizeof *rows; j++) {
        float g100 = *rows[j].goal;
        assert(g100 > 0.0f);
        nfsu1_haptics_set_effect(rows[j].e, 200); crun(p, 1); assert(fabsf(*rows[j].goal - 2 * g100) < 1e-6f);
        nfsu1_haptics_set_effect(rows[j].e, 0); crun(p, 1); assert(*rows[j].goal == 0.0f);
        nfsu1_haptics_set_effect(rows[j].e, 100);
    }
    for (int e = 0; e < E_COUNT; e++) nfsu1_haptics_set_effect(e, 0);
    crun(p, 400); cstart(); crun(p, 2); assert(!car_on);     /* every row at 0: the busy car is silent */
    /* The events at 0%: a big impact, a landing, a road bump, a tick: nothing. */
    land(3.0f); crash(20.0f); g_car.surface[0] = 25; nfsu1_haptics_shift(0, 0);
    cstart(); crun(p, 100); assert(!car_on);
    g_car.surface[0] = 5;
    for (int e = 0; e < E_COUNT; e++) nfsu1_haptics_set_effect(e, 100);
    /* The title's rumble (no car) at 0%: silent. */
    nfsu1_haptics_motors(0, 0xFFFF, 0xFFFF, legacy); g_car.valid = 0;
    nfsu1_haptics_set_effect(E_RUMBLE, 0); crun(p, 100); cstart(); crun(p, 2); assert(!car_on);
    nfsu1_haptics_set_effect(E_RUMBLE, 100); cstart(); crun(p, 20); assert(car_on > 0);
    nfsu1_haptics_motors(0, 0, 0, legacy);

    /* Smooth road (ids 1, 2, 13, 14, 16) is a third of the rough at 125 km/h, and nearly flat over speed; the bump stays. */
    s_layers = L_ROAD; busy(); g_car.speed = 35;
    for (int w = 0; w < 4; w++) g_car.surface[w] = 5;
    crun(p, 2); float rough35 = s_car.to_road[0];
    for (int w = 0; w < 4; w++) g_car.surface[w] = 1;
    crun(p, 2); float smooth35 = s_car.to_road[0];
    assert(smooth35 / rough35 > 0.25f && smooth35 / rough35 < 0.42f);
    g_car.speed = 70; crun(p, 2); assert(s_car.to_road[0] < 1.25f * smooth35);
    for (int w = 0; w < 4; w++) g_car.surface[w] = 16;
    crun(p, 2); assert(s_car.to_road[0] < 1.25f * smooth35);
    /* An id nobody has named yet (sprint, drag) is smooth too: only listed ids are rough. */
    g_car.speed = 35; for (int w = 0; w < 4; w++) g_car.surface[w] = 77;
    crun(p, 2); assert(s_car.to_road[0] == smooth35);
    g_car.surface[0] = 25; crun(p, 1); assert(s_car.bump[(0 ^ s_swap_lr) & 1].key);
    crun(p, 100);
    /* Each id is logged once, smooth or rough. */
    for (int n = 0; n < 10 && atomic_load(&s_ev_head) != atomic_load(&s_ev_tail); n++) { s_rep_window = 0; nfsu1_haptics_report(); }
    assert(log_lines("surface 5 first seen (wheel 0, speed 60.0 m/s, rough)") == 1);
    assert(log_lines("surface 77 first seen (wheel 0, speed 35.0 m/s, smooth)") == 1);
    assert(log_lines("surface 1 first seen") == 1 && log_lines("surface 16 first seen") == 1);
    assert(log_lines("surface 5 first seen") == 1 && log_lines("surface 25 first seen") == 0);   /* 25: seen above */

    /* The impact's onset: on a busy car at 200%, at the limit within 2 ms on both sides (nothing cancels it). */
    s_layers = L_ALL; atomic_store(&s_strength, 200); busy(); crun(p, 100);
    crash(12.0f); assert(step());
    int at[2] = { -1, -1 };
    for (int n = 0; n < 96; n++)
        for (int c = 0; c < 2; c++) if (at[c] < 0 && fabsf(pcm[p][2 * n + c]) >= 0.9f) at[c] = n;
    assert(at[0] >= 0 && at[1] >= 0);
    crun(p, 200); atomic_store(&s_strength, 100);
    /* The ticks at the default 200%: the drag tick through the knee (under 0.8), the normal
     * click raw (at the limit). */
    for (int w = 0; w < 4; w++) g_car.surface[w] = 0;
    atomic_store(&s_strength, 200); s_layers = L_SHIFT; memset(&g_car, 0, offsetof(Nfsu1CarState, landing_seq));
    g_car.valid = 1; crun(p, 400);
    s_shift = 2; tick(p, &len, &peak); assert(len > 1880 && len <= 1920 && peak > 0.7f && peak < 0.8f);
    s_shift = 1; tick(p, &len, &peak); assert(len > 3300 && peak >= LIMIT);
    s_shift = 3; atomic_store(&s_strength, 100);
    /* Skid: SKID_MAX at full slip, x Skid 100%. */
    s_layers = L_SKID; busy(); for (int w = 0; w < 4; w++) g_car.slip[w] = 9;
    crun(p, 2); assert(fabsf(s_car.to_skid[0] - SKID_MAX) < 1e-6f);

    /* Drag Shift Point moves the cue's window: at 0.91 of top no cue with the point at 93%, a cue at 94%. */
    s_layers = L_DRAG; nfsu1_haptics_set_drag_shift(93);
    memset(&g_car, 0, offsetof(Nfsu1CarState, landing_seq));
    g_car.valid = 1; g_car.drag = 1; g_car.rpm_max = 8000; g_car.gear = 3; g_car.throttle = 1;
    for (int w = 0; w < 4; w++) g_car.on_ground[w] = 1;
    g_car.rpm = 7280; crun(p, 40); assert(s_car.to_cue == 0.0f);
    g_car.rpm = 7520; crun(p, 2); assert(s_car.to_cue > 0.0f);
    nfsu1_haptics_set_drag_shift(80); assert(nfsu1_haptics_drag_shift() == 85);
    nfsu1_haptics_set_drag_shift(90); crun(p, 100); s_layers = L_ALL;
    unlink(opt_path);
    /* The file is replaced whole (via .tmp + rename): a save that cannot write keeps the old file, logged once. */
    nfsu1_haptics_set_effect(E_IMPACT, 130);
    char tmp[sizeof opt_path + 8]; snprintf(tmp, sizeof tmp, "%s.tmp", opt_path);
    assert(access(tmp, F_OK) != 0);
    assert(mkdir(tmp, 0700) == 0);      /* the .tmp cannot be opened */
    nfsu1_haptics_set_effect(E_IMPACT, 140); nfsu1_haptics_set_effect(E_IMPACT, 150);
    assert(log_lines("cannot write") == 1);
    atomic_store(&s_fx_pct[E_IMPACT], 100); settings(); assert(nfsu1_haptics_effect(E_IMPACT) == 130 && nfsu1_haptics_option());
    rmdir(tmp);
    nfsu1_haptics_set_effect(E_IMPACT, 110); atomic_store(&s_fx_pct[E_IMPACT], 100);
    settings(); assert(nfsu1_haptics_effect(E_IMPACT) == 110 && access(tmp, F_OK) != 0);
    /* A BOM from a Windows editor does not hide the first key. */
    f = fopen(opt_path, "w"); fputs("\xEF\xBB\xBFhaptics=1\r\nimpact=60\r\n", f); fclose(f);
    atomic_store(&s_menu_on, 0); settings(); assert(nfsu1_haptics_option() && nfsu1_haptics_effect(E_IMPACT) == 60);
    unlink(opt_path);
    fclose(log_f); log_f = NULL;

    /* ── The impact is a thud on the side that was hit; a normal shift is a clunk with a clutch gap ── */
    log_f = tmpfile(); assert(log_f);
    atomic_store(&s_strength, 100); s_layers = L_IMPACT; atomic_store(&s_fx_pct[E_IMPACT], 100);
    memset(&g_car, 0, offsetof(Nfsu1CarState, landing_seq)); g_car.valid = 1; g_car.rpm_max = 8000;
    for (int w = 0; w < 4; w++) g_car.on_ground[w] = 1;
    crun(p, 200);
    atomic_store(&s_ev_tail, atomic_load(&s_ev_head));
    /* A big hit: both hands alike, at the limit, one pitch (100 Hz: every half period 240 samples, no sweep), 120 ms;
     * a small one shorter. */
    float pk[2]; int tl, hp0, hp1;
    thud(p, 15.0f, 0.0f, pk, &tl, &hp0, &hp1);
    assert(pk[0] >= LIMIT && pk[1] == pk[0] && tl > 5400 && tl <= 5770 && hp0 >= 239 && hp1 <= 241);
    int big_len = tl;
    thud(p, 1.5f, 0.0f, pk, &tl, &hp0, &hp1);
    assert(pk[0] > 0.3f && pk[0] < LIMIT && tl < big_len && tl < 3600 && hp0 >= 239 && hp1 <= 241);
    /* Left side: the left hand, the right at most 15%; right side the other way; front/rear (|lat| small) both alike;
     * half way a pan between. */
    thud(p, 15.0f, -1.0f, pk, &tl, &hp0, &hp1); assert(pk[0] >= LIMIT && pk[1] < 0.15f * pk[0]);
    thud(p, 15.0f, 1.0f, pk, &tl, &hp0, &hp1); assert(pk[1] >= LIMIT && pk[0] < 0.15f * pk[1]);
    thud(p, 15.0f, 0.15f, pk, &tl, &hp0, &hp1); assert(pk[0] >= LIMIT && pk[1] == pk[0]);
    thud(p, 15.0f, -0.45f, pk, &tl, &hp0, &hp1); assert(pk[0] >= LIMIT && pk[1] > 0.3f && pk[1] < 0.9f);
    /* NFSU1_HAPTICS_SWAP_LR moves it with the wheels; NFSU1_HAPTICS_IMPACT_FLIP=1 turns the reader's side. */
    s_swap_lr = 1; thud(p, 15.0f, -1.0f, pk, &tl, &hp0, &hp1); assert(pk[1] >= LIMIT && pk[0] < 0.15f * pk[1]);
    s_swap_lr = 0;
    setenv("NFSU1_HAPTICS_IMPACT_FLIP", "1", 1); settings(); assert(s_impact_flip);
    atomic_store(&s_menu_on, 1); atomic_store(&s_strength, 100);      /* settings() read no file */
    thud(p, 15.0f, -1.0f, pk, &tl, &hp0, &hp1); assert(pk[1] >= LIMIT && pk[0] < 0.15f * pk[1]);
    unsetenv("NFSU1_HAPTICS_IMPACT_FLIP"); settings(); assert(!s_impact_flip);
    atomic_store(&s_menu_on, 1); atomic_store(&s_strength, 100);
    /* The title's Impact alone has no side: centred, whatever the reader's last side was; with the car's own hit in
     * the same grain the stronger title call keeps the car's side. */
    s_layers = L_IMPACT | L_TITLE; g_car.impact_lat = -1.0f;
    nfsu1_car_feedback.fx_last[0] = 40.0f; nfsu1_car_feedback.fx_count[0]++;
    cstart(); crun(p, 100); assert(car_max[0] >= LIMIT && car_max[1] == car_max[0]);
    crash(2.0f); g_car.impact_lat = -1.0f; nfsu1_car_feedback.fx_count[0]++;
    cstart(); crun(p, 100); assert(car_max[0] >= LIMIT && car_max[1] < 0.15f);
    for (int n = 0; n < 10 && atomic_load(&s_ev_head) != atomic_load(&s_ev_tail); n++) { s_rep_window = 0; nfsu1_haptics_report(); }
    assert(log_lines("event impact 15.0 m/s amp 0.95 side L -1.00 (src car)") == 2);   /* left, and swapped */
    assert(log_lines("side R +1.00 (src car)") == 2 && log_lines("side C +0.15 (src car)") == 1);
    assert(log_lines("event impact 40.0 lvl amp 0.95 side C +0.00 (src title)") == 1);
    assert(log_lines("event impact 40.0 lvl amp 0.95 side L -1.00 (src title)") == 1);
    fclose(log_f); log_f = NULL;

    /* The clutch gap: at a normal change engine (and road, speed) drop to a quarter for 50 ms, back by ~80 ms; the
     * Gear Shift row at 1% keeps the clunk out of the measure. Not in drag. */
    s_layers = L_ENGINE | L_SHIFT; s_shift = 3; atomic_store(&s_fx_pct[E_SHIFT], 1);
    busy(); g_car.nitrous = 0; nfsu1_car_feedback.gear = 3;
    crun(p, 100); cstart(); crun(p, 20); float e_on = car_max[0];
    assert(e_on > 0.05f && s_car.clutch > 0.99f);
    assert(nfsu1_haptics_shift(0, 0) == 1); crun(p, 2);
    cstart(); crun(p, 7); assert(car_max[0] < 0.4f * e_on);              /* 10..48 ms */
    crun(p, 8); cstart(); crun(p, 20); assert(car_max[0] > 0.9f * e_on && s_car.clutch > 0.95f);
    nfsu1_car_feedback.gear = 0; crun(p, 20);   /* into reverse: the clunk, no gap */
    assert(nfsu1_haptics_shift(0, 0) == 1); crun(p, 2); assert(s_car.gap_left == 0 && s_car.clutch > 0.99f);
    nfsu1_car_feedback.gear = 3;
    g_car.drag = 1; crun(p, 20);
    assert(nfsu1_haptics_shift(0, 1) == 1); crun(p, 2); assert(s_car.gap_left == 0 && s_car.clutch > 0.99f);
    atomic_store(&s_fx_pct[E_SHIFT], 100); s_layers = L_ALL;
    puts("PASS: impact thud (one pitch, 60-120 ms), panned to the hit side (swap, flip env, title centred), "
         "clutch gap at a normal shift (not drag), shift clunk 70 ms");
    puts("PASS: effect rows (file, old files, clamps, layers env), each row scales its layer, smooth vs rough road, "
         "surface log, impact at the limit within 2 ms, skid level, drag shift point, defaults");
    puts("PASS: car layers: no car -> rumble at 0.6, car found -> rumble ignored, each layer silent at 0 input, "
         "no grip in the air (engine stays), landing/impact by counter, impact strongest and rate-limited, title "
         "effects as events, swap L/R, bounded at gain 2, menu silence, drag tick, NaN, road cap, event log");
    puts("PASS: haptics port recipe, rumble fallback with pad mode and last motors, disconnect, silence at Vibration 0 "
         "and in the menu, bounded click-free output, gear tick length and peak, menu row file");
}
