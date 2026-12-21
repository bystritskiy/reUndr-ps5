/* reUndr PS5, MIT. Player 1's car for pad feedback (adaptive triggers, pad
 * haptics). recomp_manual.c writes it on the guest thread: the car values
 * each race frame while the world steps, the effect table from the title's
 * rumble calls (sub_00132270). Readers on other threads only read it, word
 * by word. The car values mean nothing before car_count is non-zero. */
#ifndef NFSU1_CAR_FEEDBACK_H
#define NFSU1_CAR_FEEDBACK_H
#include <stdint.h>

#define NFSU1_CAR_FX 16                 /* title rumble effect ids kept (0..15) */

typedef struct {
    volatile float rpm;                 /* engine speed (car +0x3E0); may be NaN mid-reset */
    volatile float limiter;             /* the car's top rpm; 6900 when not readable */
    volatile uint64_t car_ns;           /* recomp_now_ns() of the last race frame with the world stepping */
    volatile uint32_t car_count;        /* such frames */
    volatile uint32_t drag;             /* guest byte 0x273784 not 0: a drag race (the title's drag HUD) */
    volatile int32_t gear;              /* car +0x3D8: 0 reverse/neutral area, 1.. forward; changes on each shift */
    /* Every title rumble call by effect id: last intensity, pad argument, count.
     * The title makes them only while its own Vibration is on. */
    volatile float fx_last[NFSU1_CAR_FX];
    volatile uint32_t fx_pad[NFSU1_CAR_FX];
    volatile uint32_t fx_count[NFSU1_CAR_FX];
} Nfsu1CarFeedback;

extern Nfsu1CarFeedback nfsu1_car_feedback;
#endif
