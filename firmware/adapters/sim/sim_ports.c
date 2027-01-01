/* =========================================================================
 * sim_ports.c — the sim's implementations of the frozen port contracts
 * (firmware/ports/) driven by core/app.c (bead arlobot-8yy).
 *
 * The plant steps behind motor_set_pwm: the app applies one left+right
 * pair per control tick, and the pair's arrival is the tick boundary for
 * the machine model (the old main.c stepped the plant at exactly that
 * point in its control tick). The fault-injection hooks (fi build) run
 * between the step and the first encoder read — the same slot they held
 * in the old control tick — timed against this module's own since-boot
 * uptime, which the encoder_clear pair re-zeroes at every boot so the
 * env-armed injection thresholds keep counting from the reboot.
 *
 * The link port wraps one nonblocking client socket (link_tcp.c). EOF or a
 * hard read error latches the closed flag for the shell; a write that the
 * socket refuses with EAGAIN is backpressure — the frame is dropped and
 * writes stay gated until POLLOUT returns (the shell drives that via
 * arlo_sim_link_set_writable). Only a dead-peer error (EPIPE, ECONNRESET,
 * ENOTCONN) latches closed from the write path. The app sees "zero bytes
 * read", DROPPED writes, and DEAD writes per ports/link.h.
 * ========================================================================= */
#define _POSIX_C_SOURCE 200809L

#include "sim_ports.h"

#include <errno.h>
#include <fcntl.h>
#include <time.h>

#include "encoder.h"
#include "fault.h"
#include "link.h"
#include "link_tcp.h"
#include "motor.h"
#include "time.h"
#include "wdt.h"

#ifdef ARLO_FAULT_INJECTION
#include "faultinj.h"
#endif

static arlo_sim_plant_t g_plant;
static arlo_sim_plant_params_t g_plant_params;

/* Link port state: the single attached client (-1 = detached), the sticky
 * closed flag the shell takes with arlo_sim_link_take_closed(), and the
 * writability gate: cleared on the first EAGAIN, re-set by the shell when
 * poll reports POLLOUT. While gated, link_write_all drops frames instead
 * of pushing partial frames into a full socket buffer. */
static int g_client_fd = -1;
static unsigned g_link_closed = 0U;
static unsigned g_link_writable = 1U;

/* Plant-side tick ledger: the PWM offsets awaiting their pair partner
 * (bit0 left, bit1 right), and the since-boot uptime the fi hooks are
 * timed against (re-zeroed by encoder_clear, +20 after each hook pass). */
static int g_pwm_l;
static int g_pwm_r;
static unsigned g_pwm_pending;
static unsigned g_hooks_pending;
static uint32_t g_port_uptime_ms;

void arlo_sim_ports_init(const arlo_sim_plant_params_t *params) {
    g_plant_params = *params;
    arlo_sim_plant_init(&g_plant, &g_plant_params);
    g_pwm_pending = 0U;
    g_hooks_pending = 0U;
    g_port_uptime_ms = 0U;
}

void arlo_sim_link_attach(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    g_client_fd = fd;
    g_link_closed = 0U;
    g_link_writable = 1U;
}

void arlo_sim_link_detach(void) {
    if (g_client_fd >= 0) {
        link_tcp_close(g_client_fd);
        g_client_fd = -1;
    }
    g_link_closed = 0U;
    g_link_writable = 1U;
    g_pwm_pending = 0U;
    g_hooks_pending = 0U;
}

int arlo_sim_link_take_closed(void) {
    unsigned c = g_link_closed;
    g_link_closed = 0U;
    return c != 0U;
}

int arlo_sim_link_writable(void) {
    return g_link_writable != 0U;
}

void arlo_sim_link_set_writable(int writable) {
    if (writable != 0) {
        g_link_writable = 1U;
    }
}

/* --- ports/time.h + ports/fault.h ---------------------------------------- */

uint32_t time_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000));
}

void fault_wdt_feed(void) {
    wdt_feed();
}

/* ports/fault.h low-voltage latch (arlobot-thlj.3): the sim has no droop
 * detector, so the default answer is "never". The fi build answers from
 * the one-shot ARLO_SIM_LVD_AFTER_MS arm (faultinj.h), timed against
 * this module's boot-relative uptime — the same clock as the stall pins
 * — which lets the smoke rigs demonstrate the core's LVD consumers
 * (control tick + inter-row polls) end-to-end. The default binary keeps
 * the constant false (no faultinj symbol reaches it). */
bool fault_lvd_event(void) {
#ifdef ARLO_FAULT_INJECTION
    return arlo_faultinj_lvd_hook(g_port_uptime_ms) != 0;
#else
    return false;
#endif
}

/* --- ports/motor.h: the plant behind the actuator outputs ----------------- */

void motor_set_pwm(motor_t wheel, int16_t pwm_us) {
    /* The port contract carries the absolute servo pulse; the plant model
     * works in offsets from the 1500 µs center (plant.h). */
    const int offset = (int)pwm_us - MOTOR_PWM_CENTER_US;
    if (wheel == MOTOR_LEFT) {
        g_pwm_l = offset;
        g_pwm_pending |= 1U;
    } else {
        g_pwm_r = offset;
        g_pwm_pending |= 2U;
    }
    if (g_pwm_pending == 3U) {
        g_pwm_pending = 0U;
        arlo_sim_plant_step(&g_plant, g_pwm_l, g_pwm_r);
        g_hooks_pending = 1U;
    }
}

void motor_set_relay(bool enable) {
    /* The sim has no relay: the FSM's observable output is recorded in
     * modectl and reported through STATUS flags only. */
    (void)enable;
}

/* --- ports/encoder.h: the plant counters --------------------------------- */

/* The fi hooks occupy the slot between the plant step and the counter
 * read (old control-tick position): a stalled wheel or an injected spike
 * must land before the app sanitizes this tick's deltas. Uptime advances
 * only after the hooks run, so thresholds are evaluated against the
 * since-boot time at the start of the tick, exactly as before. */
static void run_pending_hooks(void) {
    if (g_hooks_pending == 0U) {
        return;
    }
    g_hooks_pending = 0U;
#ifdef ARLO_FAULT_INJECTION
    arlo_faultinj_plant_hook(&g_plant, g_port_uptime_ms);
    arlo_faultinj_enc_hook(&g_plant, g_port_uptime_ms);
    arlo_faultinj_loop_hook();
#endif
    g_port_uptime_ms += 20U;
}

int32_t encoder_get_counts(encoder_t which) {
    run_pending_hooks();
    return which == ENCODER_LEFT ? g_plant.left.enc : g_plant.right.enc;
}

void encoder_clear(encoder_t which) {
    /* A boot re-inits the whole machine model to standstill (the old
     * sim_boot_reset called arlo_sim_plant_init here); clearing one
     * encoder clears both, matching the app's boot-time pair. */
    (void)which;
    arlo_sim_plant_init(&g_plant, &g_plant_params);
    g_pwm_pending = 0U;
    g_hooks_pending = 0U;
    g_port_uptime_ms = 0U;
}

/* --- ports/link.h: the single-client socket ------------------------------- */

uint16_t link_read(uint8_t *buf, uint16_t cap) {
    ssize_t n;
    if (g_client_fd < 0) {
        return 0U;
    }
    n = link_tcp_read(g_client_fd, buf, cap);
    if (n > 0) {
        return (uint16_t)n;
    }
    if (n == 0) {
        g_link_closed = 1U; /* peer EOF */
    } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        g_link_closed = 1U; /* hard error */
    }
    return 0U;
}

/* Tri-state per ports/link.h (protocol §1 TX policy). The sim has no TX
 * buffer of its own — the kernel socket buffer is the queue — so there is
 * nothing to evict: under backpressure the new frame is dropped (the
 * class tag is unused), and the POLLOUT gate keeps the drop at a frame
 * boundary instead of pushing a partial frame into a full buffer. A
 * mid-frame EAGAIN after a writable report stays possible in principle;
 * the port contract tolerates that (host framer resyncs, §1.3). */
arlo_link_tx_t link_write_all(const uint8_t *data, uint16_t len, arlo_link_tx_class_t cls) {
    (void)cls;
    if (g_client_fd < 0) {
        return ARLO_LINK_TX_DEAD;
    }
    if (!g_link_writable) {
        return ARLO_LINK_TX_DROPPED;
    }
    if (link_tcp_write_all(g_client_fd, data, len) == 0) {
        return ARLO_LINK_TX_OK;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        g_link_writable = 0U; /* gate until the shell sees POLLOUT */
        return ARLO_LINK_TX_DROPPED;
    }
    g_link_closed = 1U; /* EPIPE / ECONNRESET / ENOTCONN / hard error */
    return ARLO_LINK_TX_DEAD;
}

void link_flush(void) {
    /* link_tcp_write_all writes straight to the socket: nothing buffered
     * here to flush. The app's C21 drain point is a no-op in the sim. */
}
