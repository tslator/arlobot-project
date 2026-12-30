/* plant.h — sim motor plant: per-wheel first-order lag (PWM -> angular
 * velocity) + encoder quantization (cal-capture-v0 §10 "first-order motor
 * lag + quantization plant").
 *
 * Pure-C11 module (libc headers only, no libm, no RNG): the deterministic
 * ground-truth PWM->CPS curve the cal-capture CI acceptance relies on
 * (recovery tolerance max(2 %, 50 cps), §10). Fault-injection hooks live
 * in faultinj.h and are deliberately absent here.
 *
 * Model, stepped once per 20 ms control tick with the applied per-wheel
 * PWM (signed µs offset from the 1500 µs center, same convention as
 * modectl pwm_l_us/pwm_r_us; the PID now commands wheel cps and the
 * calibration table produces this offset):
 *
 *   1) first-order lag toward the steady-state target
 *          cps_ss  = k_cps_per_us * pwm_us
 *          cps    += (cps_ss - cps) * dt / (dt + tau)
 *      (the discrete backward-Euler form of tau*d(cps)/dt + cps = cps_ss:
 *      unconditionally stable and monotone for any tau >= 0, a first-order
 *      approximation of the exact exponential decay at the tick points
 *      (exact only as dt/tau -> 0)).
 *   2) angular velocity omega = cps * 2*pi / cpr (rad/s at the wheel);
 *      the wheel-linear feedback the PID consumes is omega * wheel_radius.
 *      The PID feedback is the RAW physical velocity — quantization is an
 *      encoder-reporting effect, not a physics effect.
 *   3) encoder quantization with the §10 absolute floor: a measured rate
 *      with |cps| < floor_cps reports 0 (the 30-cps floor from
 *      cal-capture §4/§10), and counts are integers — the fractional
 *      count accumulator carries the sub-count remainder between ticks:
 *          acc += cps_meas * dt/1000;  dN = trunc(acc);  acc -= dN;
 *          enc += dN;   (enc is a wrap-safe i32 quadrature counter,
 *                        forward motion of either wheel = increasing)
 *
 * Steady state is the linear ground-truth curve cps = k_cps_per_us * pwm;
 * the sim defaults put full-scale +-500 us at ~4500 cps (~0.99 m/s at the
 * sim kinematics r = 0.035 m, cpr = 1000), mirroring the reference scale
 * of cal-capture §4 (~4100 cps full scale) without approaching the 8000
 * cps table cap.
 */
#ifndef ARLOBOT_SIM_PLANT_H
#define ARLOBOT_SIM_PLANT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Plant parameters (all finite, dt/tau/cpr/radius > 0 expected; the
 * module does not diagnose bad parameters — the sim owns its defaults). */
typedef struct arlo_sim_plant_params {
    float k_cps_per_us;   /* steady-state cps per us of PWM offset */
    float tau_ms;         /* first-order lag time constant, ms     */
    float dt_ms;          /* tick period, ms (20 ms control tick)  */
    float cpr;            /* quadrature counts per wheel rev (x4)  */
    float wheel_radius_m; /* kin.wheel_radius                      */
    float floor_cps;      /* §10 absolute quantization floor       */
} arlo_sim_plant_params_t;

/* One wheel's plant state (left/right are independent instances). */
typedef struct arlo_sim_plant_wheel {
    float cps;      /* raw lag state, counts/s (pre-floor)          */
    float omega;    /* raw angular velocity, rad/s (= cps*2pi/cpr)  */
    float cps_meas; /* reported cps after the floor (ENCODERS field)*/
    float acc;      /* fractional count accumulator, |acc| < 1      */
    int32_t enc;    /* running i32 quadrature count (wraps)         */
} arlo_sim_plant_wheel_t;

typedef struct arlo_sim_plant {
    arlo_sim_plant_params_t params;
    arlo_sim_plant_wheel_t left;
    arlo_sim_plant_wheel_t right;
} arlo_sim_plant_t;

/* Initialize (or reset to a standstill): lag states, accumulators and
 * both counters zero, params copied. NULL p is a no-op; NULL params keeps
 * the currently installed parameters (zero on a fresh struct). */
void arlo_sim_plant_init(arlo_sim_plant_t *p, const arlo_sim_plant_params_t *params);

/* Advance both wheels one fixed-dt tick with the applied PWM offsets
 * (µs from center; 0 = coasting toward rest). Deterministic: identical
 * init + input sequence => bit-identical state. NULL p is a no-op. */
void arlo_sim_plant_step(arlo_sim_plant_t *p, int pwm_l_us, int pwm_r_us);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_SIM_PLANT_H */
