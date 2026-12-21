#include "car_feedback.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
Nfsu1CarFeedback nfsu1_car_feedback;
extern volatile int nfsu1_triggers_on;
void nfsu1_triggers_update(unsigned port, int handle, int connected, int menu_open, uint8_t r2);
void nfsu1_triggers_release(unsigned port, int handle);
void nfsu1_triggers_report(void);
int nfsu1_triggers_tune(int i);
void nfsu1_triggers_set_tune(int i, int v);
int nfsu1_triggers_tune_shown(void);
extern const char *nfsu1_triggers_file;
static int shift = 90;
int nfsu1_haptics_drag_shift(void) { return shift; }
static uint64_t now = 5000000000ull;
static int in_race = 1, calls, fail;
static uint8_t last[3][120];            /* by mask: 1 L2, 2 R2 */
uint64_t recomp_now_ns(void) { return now; }
int nfsu1_in_race(void) { return in_race; }
int scePadSetTriggerEffect(int handle, const void *param)
{
    const uint8_t *b = param;
    assert(handle == 7 && (b[0] == 1 || b[0] == 2));
    calls++;
    if (fail) return -1;
    memcpy(last[b[0]], b, 120);
    return 0;
}
static void ms(int n) { now += (uint64_t)n * 1000000ull; }
static void car(float rpm) { nfsu1_car_feedback.rpm = rpm; nfsu1_car_feedback.car_ns = now; nfsu1_car_feedback.car_count++; }
static void poll_pad(uint8_t r2) { nfsu1_triggers_update(0, 7, 1, 0, r2); }
/* Runs `body` in a child: config() is once per process, so each fresh start is a fork. */
static void fresh(void (*body)(void))
{
    pid_t pid = fork();
    if (!pid) { body(); exit(0); }
    int st;
    assert(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
}
static void tune_file(const char *text) { FILE *f = fopen(nfsu1_triggers_file, "w"); assert(f); fputs(text, f); fclose(f); }
/* No file: the defaults. Menu changes clamp, reach the pad at its next read and are written. */
static void menu_tune(void)
{
    assert(nfsu1_triggers_tune_shown());
    assert(nfsu1_triggers_tune(0) == 4 && nfsu1_triggers_tune(1) == 1 && nfsu1_triggers_tune(2) == 0);
    nfsu1_triggers_on = 1;nfsu1_car_feedback.limiter = 7000.0f;car(3000.0f);poll_pad(0);
    assert(calls == 2 && last[1][17] == 4 && last[2][64] == 1 && last[2][73] == 1);
    calls = 0;nfsu1_triggers_set_tune(0, 6);poll_pad(0);assert(calls == 1 && last[1][17] == 6);
    calls = 0;nfsu1_triggers_set_tune(1, 12);poll_pad(0);assert(calls == 1 && last[2][73] == 8);
    assert(nfsu1_triggers_tune(3) == 4);    /* shift kick default */
    nfsu1_triggers_set_tune(2, -1);nfsu1_triggers_set_tune(3, 2);nfsu1_triggers_set_tune(4, 5);
    assert(nfsu1_triggers_tune(1) == 8 && nfsu1_triggers_tune(2) == 0 && nfsu1_triggers_tune(3) == 2
           && nfsu1_triggers_tune(4) == 0);
    calls = 0;car(6900.0f);poll_pad(255);ms(230);car(6900.0f);poll_pad(255);assert(calls == 0);   /* buzz 0: R2 stays */
    char text[64] = { 0 };
    FILE *f = fopen(nfsu1_triggers_file, "r");
    assert(f && fread(text, 1, sizeof text - 1, f) > 0);fclose(f);
    assert(!strcmp(text, "l2=6\nr2=8\nbuzz=0\nkick=2\n"));
}
/* The next start reads them back; unknown keys and values out of range are skipped. */
static void menu_reload(void)
{
    assert(nfsu1_triggers_tune(0) == 6 && nfsu1_triggers_tune(1) == 8 && nfsu1_triggers_tune(2) == 0
           && nfsu1_triggers_tune(3) == 2);
}
/* A file from before the kick row (three values): the kick keeps its default 4. */
static void old_file(void)
{
    assert(nfsu1_triggers_tune(0) == 3 && nfsu1_triggers_tune(1) == 2 && nfsu1_triggers_tune(2) == 5
           && nfsu1_triggers_tune(3) == 4);
}
static void gear(int g) { nfsu1_car_feedback.gear = g; }
/* Each gear change (up or down) kicks R2 for 70 ms: vibration 4 + row/2 at 20 Hz, then R2's resistance again.
 * Gear 0 and a change seen across a pause do not kick; row 0 is off. */
static void shift_kick(void)
{
    nfsu1_triggers_on = 1;nfsu1_car_feedback.limiter = 7000.0f;
    gear(1);car(3000.0f);poll_pad(255);                                     /* first fresh gear: no kick */
    assert(last[2][64] == 1 && last[2][73] == 1);
    calls = 0;gear(2);ms(10);car(3000.0f);poll_pad(255);                    /* 1 -> 2 */
    assert(calls == 1 && last[2][64] == 3 && last[2][73] == 6 && last[2][74] == 20);
    nfsu1_triggers_report();
    calls = 0;ms(60);car(3000.0f);poll_pad(255);assert(calls == 0);         /* still kicking at 60 ms */
    ms(10);car(3000.0f);poll_pad(255);assert(calls == 1 && last[2][64] == 1 && last[2][73] == 1);   /* 70 ms: back */
    calls = 0;gear(1);ms(10);car(3000.0f);poll_pad(255);assert(calls == 1 && last[2][64] == 3);    /* down: kicks too */
    ms(70);car(3000.0f);poll_pad(255);
    calls = 0;gear(0);ms(10);car(3000.0f);poll_pad(255);                    /* to and from 0: nothing */
    gear(1);ms(10);car(3000.0f);poll_pad(255);assert(calls == 0);
    ms(400);poll_pad(255);gear(2);ms(10);car(3000.0f);poll_pad(255);       /* changed while stale: nothing */
    assert(last[2][64] == 1);
    nfsu1_triggers_set_tune(3, 0);calls = 0;gear(3);ms(10);car(3000.0f);poll_pad(255);assert(calls == 0);
}
static void triggers_off(void) { setenv("NFSU1_TRIGGERS", "0", 1);assert(!nfsu1_triggers_tune_shown()); }
int main(void)
{
    char path[64];
    snprintf(path, sizeof path, "/tmp/triggers_test_%d.txt", (int)getpid());
    nfsu1_triggers_file = path;
    unlink(path);
    fresh(menu_tune);
    FILE *f = fopen(path, "a");assert(f);fputs("foo=3\nr2=9\nbad line\n", f);fclose(f);
    fresh(menu_reload);
    fresh(triggers_off);
    tune_file("l2=3\nr2=2\nbuzz=5\n");
    fresh(old_file);
    unlink(path);
    fresh(shift_kick);
    tune_file("l2=6\n");
    /* Tuning: out-of-range values clamp; R2 strength 0 is off. */
    setenv("NFSU1_TRIGGERS_TUNE", "9, -3 ,7,300 # comment", 1);
    /* The env wins over the file (l2=6), its rows are hidden and the menu cannot change it. */
    assert(!nfsu1_triggers_tune_shown() && nfsu1_triggers_tune(0) == 8);
    nfsu1_triggers_set_tune(0, 2);assert(nfsu1_triggers_tune(0) == 8);
    nfsu1_car_feedback.limiter = 7000.0f;
    car(3000.0f);
    /* Option off: the pad is never touched. */
    poll_pad(0);poll_pad(0);assert(calls == 0);
    nfsu1_triggers_on = 1;
    poll_pad(0);    /* L2 feedback at strength 8; R2 off, now that the pad has been touched */
    assert(calls == 2 && last[1][0] == 1 && last[1][8] == 1 && last[1][16] == 0 && last[1][17] == 8);
    assert(last[2][0] == 2 && last[2][64] == 0);
    calls = 0;poll_pad(0);poll_pad(0);assert(calls == 0);                                       /* nothing new */
    /* Top rpm buzzes R2 only after 220 ms. */
    car(6900.0f);poll_pad(255);ms(200);car(6900.0f);poll_pad(255);assert(calls == 0);
    ms(30);car(6900.0f);poll_pad(255);
    assert(calls == 1 && last[2][64] == 3 && last[2][73] == 7 && last[2][74] == 255);
    /* Pause (no stepping race frame for 400 ms): both off; a failed off is tried again in 200 ms, then once a second. */
    calls = 0;fail = 1;ms(400);poll_pad(0);assert(calls == 2);
    calls = 0;ms(100);poll_pad(0);assert(calls == 0);nfsu1_triggers_report();
    fail = 0;ms(100);poll_pad(0);assert(calls == 2 && last[1][8] == 0 && last[2][64] == 0);
    calls = 0;ms(500);poll_pad(0);assert(calls == 0);
    ms(500);poll_pad(0);assert(calls == 2);
    /* Racing again, then a reconnect on the same handle: sent again. */
    car(3000.0f);calls = 0;poll_pad(0);assert(calls == 1 && last[1][8] == 1);
    nfsu1_triggers_update(0, 7, 0, 0, 0);
    calls = 0;car(3000.0f);poll_pad(0);assert(calls == 2 && last[1][8] == 1);
    /* Port menu open, or the option off: off. */
    calls = 0;car(3000.0f);nfsu1_triggers_update(0, 7, 1, 1, 0);assert(calls == 1 && last[1][8] == 0);
    calls = 0;car(3000.0f);poll_pad(0);assert(calls == 1 && last[1][8] == 1);
    nfsu1_triggers_on = 0;calls = 0;poll_pad(0);assert(calls == 1 && last[1][8] == 0);
    /* Drag: R2 buzzes at once from the shift point (90% here), stops when the gear change drops the rpm. */
    nfsu1_triggers_on = 1;nfsu1_car_feedback.drag = 1;car(3000.0f);poll_pad(255);
    calls = 0;car(6400.0f);poll_pad(255);assert(calls == 1 && last[2][64] == 3);
    calls = 0;car(5000.0f);poll_pad(255);assert(calls == 1 && last[2][64] == 0);   /* R2 strength is 0 in this tune */
    /* The menu's Drag Shift Point 93%, read at each update: 6400 (91%) is short; it stops 3% under the start. */
    shift = 93;calls = 0;car(6400.0f);poll_pad(255);assert(calls == 0);
    car(6550.0f);poll_pad(255);assert(calls == 1 && last[2][64] == 3);
    calls = 0;car(6330.0f);poll_pad(255);assert(calls == 0);
    car(6280.0f);poll_pad(255);assert(calls == 1 && last[2][64] == 0);
    nfsu1_car_feedback.drag = 0;
    /* Release: both off before the handle goes. */
    calls = 0;nfsu1_triggers_release(0, 7);assert(calls == 2);
    unlink(path);
    puts("Adaptive triggers: off until used, tune clamps, buzz after 220 ms, off in pause/menu/option off, retry, reconnect,"
         " menu tune live/kept/clamped, env hides rows, drag shift point, R2 shift kick: pass");
}
