/* plant.c — sim motor plant implementation (the model contract is in
 * plant.h). No libm: 2*pi is a literal and the floor test uses a
 * hand-rolled absolute value. */
#include "plant.h"

/* 2*pi as a float32 literal (the module links no libm). */
#define PLANT_TWO_PI 6.28318530718f

/* Hand-rolled |x| (no libm, per the module rule). Exact for all finite
 * x; NaN in, NaN out. */
static float plant_abs(float x) {
    return x < 0.0f ? -x : x;
}

void arlo_sim_plant_init(arlo_sim_plant_t *p, const arlo_sim_plant_params_t *params) {
    if (p == NULL) {
        return;
    }
    if (params != NULL) {
        p->params = *params;
    }
    p->left.cps = 0.0f;
    p->left.omega = 0.0f;
    p->left.cps_meas = 0.0f;
    p->left.acc = 0.0f;
    p->left.enc = 0;
    p->right.cps = 0.0f;
    p->right.omega = 0.0f;
    p->right.cps_meas = 0.0f;
    p->right.acc = 0.0f;
    p->right.enc = 0;
}

/* Advance one wheel a single fixed-dt tick: lag -> floor -> integer-count
 * quantization (model contract in plant.h). w and p are non-NULL (only the
 * top-level entry point null-checks). pwm_us is the applied PWM offset in
 * microseconds from the 1500 µs center, signed (negative = reverse). */
static void plant_step_wheel(arlo_sim_plant_wheel_t *w, const arlo_sim_plant_params_t *p,
                             int pwm_us) {
    float alpha = p->dt_ms / (p->dt_ms + p->tau_ms);
    float cps_ss = (float)pwm_us * p->k_cps_per_us;
    int32_t dn;

    w->cps += (cps_ss - w->cps) * alpha;
    w->omega = w->cps * PLANT_TWO_PI / p->cpr;

    /* §10 absolute floor: sub-floor rates report as zero motion. */
    w->cps_meas = plant_abs(w->cps) < p->floor_cps ? 0.0f : w->cps;

    /* Integer quadrature counts per tick; the remainder carries over. */
    w->acc += w->cps_meas * p->dt_ms / 1000.0f;
    dn = (int32_t)w->acc; /* C truncates toward zero, both signs */
    w->acc -= (float)dn;
    /* i32 wrap is the §4.1 two's-complement convention; the unsigned-cast
     * form keeps the accumulation defined (signed overflow is UB, the
     * wrap itself is the intended contract). */
    w->enc = (int32_t)((uint32_t)w->enc + (uint32_t)dn);
}

void arlo_sim_plant_step(arlo_sim_plant_t *p, int pwm_l_us, int pwm_r_us) {
    if (p == NULL) {
        return;
    }
    plant_step_wheel(&p->left, &p->params, pwm_l_us);
    plant_step_wheel(&p->right, &p->params, pwm_r_us);
}
