/* Behaviour of the car sampler on a stubbed guest RAM: bad pointers and
 * values give valid=0, landing and impact are one-sample edges. */
#include "car_state_ps5.h"
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

ptrdiff_t g_xbox_mem_offset;
static uint64_t now_ns = 1000000000ull;
uint64_t recomp_now_ns(void) { return now_ns; }
void nfsu1_car_state_poll(int menu_open);

#define RS   0x00100000u
#define MGR  0x00200000u
#define CAR  0x00300000u
#define ATTR 0x00400000u
#define CTL  0x00500000u
static void w32(uint32_t va, uint32_t v) { memcpy((void *)((uintptr_t)va + g_xbox_mem_offset), &v, 4); }
static void wf(uint32_t va, float v) { memcpy((void *)((uintptr_t)va + g_xbox_mem_offset), &v, 4); }
static void ground(int on) { for (uint32_t i = 0; i < 4; i++) *(uint8_t *)((uintptr_t)CAR + 0x350 + i + g_xbox_mem_offset) = (uint8_t)on; }

static Nfsu1CarState read_at(uint64_t ms)
{
    Nfsu1CarState st;
    memset(&st, 0xAB, sizeof st);
    now_ns = 1000000000ull + ms * 1000000ull;
    int r = nfsu1_car_state_read(&st);
    assert(r == st.valid);
    if (!st.valid) {                    /* zeroed up to the event counters, which are kept */
        Nfsu1CarState zero;
        memset(&zero, 0, sizeof zero);
        assert(!memcmp(&st, &zero, offsetof(Nfsu1CarState, landing_seq)));
    }
    return st;
}

static void race(void)
{
    w32(0x00283434u, 6);
    w32(0x00265B18u, RS); w32(RS, 3);
    w32(0x00265AF4u, MGR); w32(MGR + 0x1C, 1); w32(MGR + 0x28, CAR);
    w32(CAR + 0x20, ATTR); wf(ATTR + 0x1F8, 7000.0f);
    w32(CAR + 0x30, CTL); wf(CTL + 0x1DC, 1.0f); wf(CTL + 0x1E4, 2.0f); wf(CTL + 0x1E0, NAN);
    wf(CAR + 0x3E0, 3000.0f); wf(CAR + 0x3D4, 20.0f); w32(CAR + 0x3D8, 3);
    w32(CAR + 0x354 + 8, 25);
    wf(CAR + 0x70, 20.0f); wf(CAR + 0x74, 0.0f); wf(CAR + 0x90, 1.0f); wf(CAR + 0x94, 0.0f);
    ground(1);
}

int main(void)
{
    setenv("NFSU1_CAR_TRACE", "1", 1);   /* read once, at the first sample: exercised throughout */
    void *ram = mmap(NULL, 0x04000000u, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    assert(ram != MAP_FAILED);
    Nfsu1CarState st = read_at(0);
    assert(!st.valid);                  /* guest memory not mapped yet */
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram;
    race();

    st = read_at(10);
    assert(st.valid && st.rpm == 3000.0f && st.rpm_max == 7000.0f && st.speed == 20.0f && st.gear == 3);
    assert(st.throttle == 1.0f && st.brake == 1.0f && st.handbrake == 0.0f);   /* clamped, NaN -> 0 */
    assert(st.surface[2] == 25 && st.on_ground[3] && !st.airborne && !st.landing && !st.impact);
    assert(fabsf(st.drift_angle) < 1e-6f);

    /* Pointers outside guest RAM, or running off its end: not valid, no fault. */
    const uint32_t bad[] = { 0, 0x0000FFF0u, 0x03FFFFFEu, 0x05000000u, 0x7FFFFFFCu, 0xFFFFFFF0u };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        w32(MGR + 0x28, bad[i]); assert(!read_at(20).valid); w32(MGR + 0x28, CAR);
        w32(0x00265AF4u, bad[i]); assert(!read_at(20).valid); w32(0x00265AF4u, MGR);
        w32(CAR + 0x20, bad[i]); assert(!read_at(20).valid); w32(CAR + 0x20, ATTR);
        w32(0x00265B18u, bad[i]); assert(!read_at(20).valid); w32(0x00265B18u, RS);
        w32(CAR + 0x30, bad[i]); st = read_at(20); assert(st.valid && !st.throttle); w32(CAR + 0x30, CTL);
    }
    /* Paused world, port menu, front end: not valid. */
    w32(RS, 7); assert(!read_at(30).valid); w32(RS, 11); assert(!read_at(30).valid); w32(RS, 3);
    nfsu1_car_state_poll(1); assert(!read_at(30).valid); nfsu1_car_state_poll(0);
    w32(0x00283434u, 4); assert(!read_at(30).valid); w32(0x00283434u, 6);
    /* NaN / absurd core values. */
    wf(CAR + 0x3E0, NAN); assert(!read_at(40).valid);
    wf(CAR + 0x3E0, 25000.0f); assert(!read_at(40).valid);
    wf(CAR + 0x3E0, 3000.0f); wf(CAR + 0x3D4, INFINITY); assert(!read_at(40).valid);
    wf(CAR + 0x3D4, 20.0f); wf(ATTR + 0x1F8, 0.0f); assert(!read_at(40).valid);
    wf(ATTR + 0x1F8, 7000.0f); assert(read_at(40).valid);

    /* Settling: the first second after becoming valid has no events (restart, teleport). */
    assert(read_at(100).valid);
    wf(CAR + 0x3D4, 10.0f); st = read_at(116); assert(st.valid && !st.impact && !st.impact_seq);
    wf(CAR + 0x3D4, 20.0f); read_at(132);

    /* Jump: 600 ms in the air, the landing reports it once; a repeat at the same time has no edge. */
    ground(0);
    for (uint64_t t = 1200; t <= 1700; t += 100) {
        st = read_at(t);
        assert(st.valid && st.airborne && !st.landing);
    }
    ground(1);
    st = read_at(1800);
    assert(!st.airborne && fabsf(st.landing - 0.6f) < 1e-3f && !st.impact);
    assert(st.landing_seq == 1 && st.landing_last == st.landing);
    st = read_at(1800);                 /* a second reader, same instant */
    assert(!st.landing && st.landing_seq == 1 && fabsf(st.landing_last - 0.6f) < 1e-3f);
    assert(!read_at(1816).landing && read_at(1816).landing_seq == 1);

    /* Braking at 12 m/s^2 in 16 ms steps: no impact; a 10 m/s drop: one. */
    float v = 20.0f;
    for (uint64_t t = 1832; t < 2000; t += 16) {
        v -= 0.192f; wf(CAR + 0x3D4, v);
        assert(!read_at(t).impact);
    }
    wf(CAR + 0x3D4, v - 10.0f);
    st = read_at(2016);
    assert(fabsf(st.impact - 10.0f) < 1e-3f && st.impact_seq == 1 && st.impact_last == st.impact);
    wf(CAR + 0x3D4, v - 12.0f);
    assert(!read_at(2032).impact);      /* same crash, within the hold */
    assert(!read_at(2048).impact);
    /* A race state change (results, restart) settles again: a drop there is no impact. */
    w32(RS, 5); wf(CAR + 0x3D4, 30.0f); read_at(2300);
    wf(CAR + 0x3D4, 0.0f); st = read_at(2316);
    assert(st.valid && !st.impact && st.impact_seq == 1);
    w32(RS, 3);
    w32(RS, 7); st = read_at(2400); assert(!st.valid && st.impact_seq == 1 && st.landing_seq == 1); w32(RS, 3);

    /* Drift: velocity 30 / 120 degrees off the heading at 20 m/s, reversing ~pi; 0 when slow. */
    wf(CAR + 0x3D4, 20.0f);
    wf(CAR + 0x70, 20.0f * cosf(0.5236f)); wf(CAR + 0x74, 20.0f * sinf(0.5236f));
    st = read_at(2500);
    assert(fabsf(st.drift_angle - 0.5236f) < 1e-3f);
    wf(CAR + 0x74, -20.0f * sinf(0.5236f));
    assert(fabsf(read_at(2516).drift_angle + 0.5236f) < 1e-3f);
    wf(CAR + 0x70, 20.0f * cosf(2.0944f)); wf(CAR + 0x74, 20.0f * sinf(2.0944f));
    assert(fabsf(read_at(2532).drift_angle - 2.0944f) < 1e-3f);
    wf(CAR + 0x70, -20.0f); wf(CAR + 0x74, 0.0f);
    assert(fabsf(fabsf(read_at(2548).drift_angle) - 3.14159f) < 1e-3f);
    wf(CAR + 0x3D4, 2.0f);
    assert(read_at(2564).drift_angle == 0.0f);

    /* Not valid in between: the edges start over (no landing, no impact). */
    wf(CAR + 0x3D4, 30.0f); ground(0); read_at(3600);
    w32(RS, 7); assert(!read_at(3700).valid); w32(RS, 3);
    ground(1); wf(CAR + 0x3D4, 5.0f);
    st = read_at(5000);
    assert(st.valid && !st.landing && !st.impact);

    /* Impact side, heading +x (z up). The speed-only drop above had no velocity change: side 0. A head-on / rear-end
     * (dv along the heading) reads ~0; a hit on the LEFT pushes the car right (dv toward -y): negative, kept after. */
    assert(st.impact_seq == 1 && st.impact_lat == 0.0f);
    wf(CAR + 0x3D4, 20.0f); wf(CAR + 0x70, 20.0f); wf(CAR + 0x74, 0.0f); read_at(6100);
    wf(CAR + 0x3D4, 12.0f); wf(CAR + 0x70, 12.0f); wf(CAR + 0x74, 0.3f);
    st = read_at(6116);
    assert(st.impact_seq == 2 && fabsf(st.impact_lat) < 0.1f);
    wf(CAR + 0x3D4, 20.0f); wf(CAR + 0x70, 20.0f); wf(CAR + 0x74, 0.0f); read_at(6400);
    wf(CAR + 0x3D4, 17.0f); wf(CAR + 0x70, 17.0f); wf(CAR + 0x74, -6.0f);
    st = read_at(6416);
    assert(st.impact_seq == 3 && st.impact_lat < -0.8f && st.impact_lat >= -1.0f);
    w32(RS, 7); st = read_at(6500); assert(!st.valid && st.impact_lat < -0.8f); w32(RS, 3);

    /* The trace (on since the start) at its periodic, surface and invalid lines. */
    nfsu1_car_state_poll(0);
    now_ns += 2000000000ull; nfsu1_car_state_poll(0);
    w32(CAR + 0x354, 7); now_ns += 200000000ull; nfsu1_car_state_poll(0);
    w32(MGR + 0x28, 0); now_ns += 2000000000ull; nfsu1_car_state_poll(0);
    puts("car_state: OK");
    return 0;
}
