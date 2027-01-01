/* =========================================================================
 * sim_ports.h — the sim's implementations of the frozen port contracts
 * (firmware/ports/) that core/app.c drives (bead arlobot-8yy).
 *
 * This module owns the machine model behind the ports: the motor plant
 * (first-order lag + encoder quantization, cal-capture §10), the client
 * socket behind the link port, the monotonic clock behind time_ms, and
 * the WDT feed behind fault_wdt_feed. The plant steps when a full
 * motor_set_pwm pair has arrived (one pair per control tick), and the
 * fault-injection hooks (fi build only) run on the first encoder read
 * after each step — the same position they held inside the old
 * main.c control tick, timed against the loop's since-boot uptime.
 *
 * The link port is single-client: the shell attaches the accepted fd
 * (O_NONBLOCK is installed here) and detaches it on drop. A read EOF, a
 * hard read error, or a dead-peer write error latches the closed flag,
 * which the shell takes with arlo_sim_link_take_closed() to drop the
 * client; a write refused for backpressure only drops the frame (the
 * shell gates writes on POLLOUT). The app sees "no more bytes" and the
 * ports/link.h tri-state write result.
 * ========================================================================= */
#ifndef ARLO_SIM_PORTS_H
#define ARLO_SIM_PORTS_H

#include <stdint.h>

#include "plant.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Install the plant model behind the motor/encoder ports. Call once
 * before the app boots; arlo_app_boot's encoder_clear pair re-inits the
 * plant to standstill from here on. */
void arlo_sim_ports_init(const arlo_sim_plant_params_t *params);

/* Link port client lifecycle (shell: accept -> attach, drop -> detach).
 * attach installs O_NONBLOCK so the app's drain loop terminates. */
void arlo_sim_link_attach(int fd);
void arlo_sim_link_detach(void);

/* Takes-and-clears the closed flag (peer EOF, hard read error, or a
 * dead-peer write error). Returns 1 when the shell must drop the client;
 * backpressure never sets it. */
int arlo_sim_link_take_closed(void);

/* Writability gate behind the link write port: 0 once a write hit EAGAIN
 * (frames are then dropped until the shell reports the socket writable
 * again). The shell registers POLLOUT while this reads 0 and calls
 * arlo_sim_link_set_writable(1) when POLLOUT fires. */
int arlo_sim_link_writable(void);
void arlo_sim_link_set_writable(int writable);

#ifdef __cplusplus
}
#endif

#endif /* ARLO_SIM_PORTS_H */
