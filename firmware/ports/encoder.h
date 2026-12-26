/* ports/encoder.h — raw encoder counter port interface (repo-plan §3.1: "raw
 * counter read"; mcu-firmware §4.1: "raw counter read (quadrature decode is
 * adapter-side)").
 *
 * Header-only port (ports/nvm.h precedent). The seam exposes only cumulative
 * signed counts: quadrature decoding (×4), direction, and any counter
 * maintenance are adapter-side responsibilities
 * (psoc5-adapter-mapping §4 encoder row, Q4 — the adapter computes state
 * from its hardware counters between reads and never relies on the app
 * zeroing counters outside encoder_clear). The core converts counts to
 * velocities/pose with wrap-safe i32 deltas at the fixed 20 ms tick
 * (protocol §4.1, safety §6); plausibility bounds and spike handling are
 * core policy in core/safety.c (safety §6), not port behavior.
 * Adapters bind this seam per target:
 *   - Linux sim: counters derived from the motor plant (adapters/sim/plant.c)
 *   - PSoC 5LP: hardware QuadDec counters (adapters/psoc5/adapters/
 *     encoder_hw.c, F2)
 */
#ifndef ARLO_PORTS_ENCODER_H
#define ARLO_PORTS_ENCODER_H

#include <stdint.h>

/* Wheel selector: left/right as seen from above the robot (same convention
 * as protocol §4.1: forward motion of either wheel = increasing count). */
typedef enum {
    ENCODER_LEFT = 0,
    ENCODER_RIGHT = 1
} encoder_t;

/* Return the cumulative quadrature count (×4 decode, protocol §4.1) of
 * wheel `which` since its last encoder_clear. The count is a free-running
 * signed i32: it is expected to wrap at 2^32 under sustained driving
 * (≈ 3.4 days at full speed, safety §6) and callers must use wrap-safe
 * two's-complement delta math, dN = (int32_t)(now - last) (protocol §4.1,
 * safety §6) — overflow is a math rule, never a fault. The read returns a
 * consistent snapshot even while the adapter's decode ISR updates the
 * counter (adapter takes the snapshot atomically, e.g. latch-on-read or
 * interrupt-guarded copy) and never blocks. */
int32_t encoder_get_counts(encoder_t which);

/* Reset wheel `which`'s cumulative count to 0 (the ENCODER_CLEAR command,
 * protocol §4.1: zeroes both counters, pose unaffected — deciding when is
 * core/session policy). The adapter must make the clear race-free against
 * its decode ISR so a count change during the clear is never lost or
 * double-counted. Nonblocking. */
void encoder_clear(encoder_t which);

#endif /* ARLO_PORTS_ENCODER_H */
