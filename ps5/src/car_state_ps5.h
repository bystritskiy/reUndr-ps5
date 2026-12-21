/* reUndr PS5, MIT. Read-only sampler of player 1's car state from the Xbox image, for the pad haptics.
 * Addresses: car_state_ps5.c. All reads bounds-checked; never writes. */
#ifndef NFSU1_CAR_STATE_PS5_H
#define NFSU1_CAR_STATE_PS5_H
#include <stdint.h>
typedef struct {
    int valid;              /* 1 = player-1 car found and race simulating (not paused/menu/loading) */
    float rpm, rpm_max;     /* rpm_max > 0 when valid */
    float speed;            /* m/s, total */
    float throttle, brake, handbrake; /* game-side, 0..1 */
    int gear;
    uint8_t on_ground[4];   /* wheel order: 0,1 front; 2,3 rear (left/right order unconfirmed) */
    uint8_t surface[4];     /* game surface id per wheel (25 = road bump; others unnamed yet) */
    float slip[4];          /* per-wheel slip magnitude, game units */
    float wheel_spin[4];    /* wheel angular speed, rad/s */
    float drift_angle;      /* rad, signed, heading vs velocity; 0 when slow */
    int airborne;           /* no wheel on the ground */
    float landing;          /* > 0 for one sample when the car lands: seconds spent in the air */
    float impact;           /* > 0 for one sample on a collision-like deceleration: delta speed, m/s */
    int drag, drift_mode, nitrous;
    /* landing/impact above go to the one call that saw the edge; with more than one reader, watch these instead.
     * Filled even when invalid (not zeroed); never reset. */
    uint32_t landing_seq, impact_seq;   /* +1 per landing / impact since start */
    float landing_last, impact_last;    /* size of the latest one: seconds in the air / delta speed, m/s */
    /* Side of the latest impact, same lifetime as impact_last: the lateral share of the
     * velocity change in the car frame, -1 hit on the LEFT side .. 0 front/rear .. +1 hit on the RIGHT side. */
    float impact_lat;
} Nfsu1CarState;
/* Fills *out for player 1 (zeroed when invalid, except the *_seq / *_last fields). Thread-safe to call from any
 * thread; cheap (< 2 us). */
int nfsu1_car_state_read(Nfsu1CarState *out);
#endif
