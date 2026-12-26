/* ports/time.h — monotonic millisecond clock port interface (repo-plan
 * §3.1: "monotonic ms clock"; mcu-firmware §4.1: "monotonic ms clock (`t_ms`
 * basis)").
 *
 * Header-only port (ports/nvm.h precedent). One clock, one reading: the
 * adapter owns the tick source (PSoC: a 1 kHz SysTick-style ms counter,
 * psoc5-adapter-mapping Q8; sim: the host monotonic clock) and this seam
 * exposes only the reading. All timing policy is core-owned and expressed as
 * elapsed-time comparisons against this clock: the protocol §1.3 byte-gap
 * flush, the RAW watchdog (200 ms), the PID command timeout, telemetry
 * scheduling, and the loop-health monitor (protocol §9 timing summary,
 * safety §4). The port carries no deadlines, tick counters, or due-flag
 * policy.
 *
 * Host-shadow shim (required, not incidental): this file is named time.h per
 * the frozen repo-plan §2 tree, and ports/ is on the include path of every
 * consumer of arlobot_core, so on a hosted build a plain `#include <time.h>`
 * would resolve HERE instead of the libc header — silently breaking every
 * host adapter that uses libc time (the sim's main.c/wdt.c/faultinj.c call
 * clock_gettime/nanosleep). On unix-like hosts we therefore include_next the
 * shadowed system <time.h> first, so both the port contract and the libc
 * declarations are visible; on a bare-metal target (no __unix__/__APPLE__,
 * no system time.h) the shim compiles away and the header is pure port.
 */
#ifndef ARLO_PORTS_TIME_H
#define ARLO_PORTS_TIME_H

#if defined(__unix__) || defined(__APPLE__)
#include_next <time.h> /* restore the libc header this name shadows on hosts */
#endif

#include <stdint.h>

/* Milliseconds since boot, strictly monotonic within a boot. The counter is
 * u32 and wraps at 2^32 ms (≈ 49.7 days); every elapsed-time computation
 * must use wrap-safe two's-complement delta math, dt = (uint32_t)(now -
 * then) — the same rule as the telemetry t_ms field (protocol §9 timing
 * summary) and the encoder counters (safety §6). Never steps backward
 * (no wall-clock discipline: this is an uptime counter, not a time-of-day).
 * ISR-safe and nonblocking: a plain register/memory read of the adapter's
 * ms counter. */
uint32_t time_ms(void);

#endif /* ARLO_PORTS_TIME_H */
