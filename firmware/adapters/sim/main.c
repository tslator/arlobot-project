/* main.c — arlobot_sim: the sim shell — a Linux process that hosts the
 * core firmware loop (core/app.c) on the host, talking the link protocol
 * over TCP (bead arlobot-8yy: the superloop policy lives in the core;
 * this file is only the adapter shell around it).
 *
 * CLI contract:
 *   arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH
 * Both options are required; the --tcp value must be a dotted-quad IPv4
 * address plus a decimal port in [1, 65535]. Any violation prints a clear
 * message to stderr and exits nonzero. The nvm-file is opened through the
 * sim file-NVRAM adapter (nvm_file.h): missing file -> created 0x00-filled;
 * wrong size -> refuse start (nvram-blob-v0 §9).
 *
 * Shell responsibilities (everything policy-related is in core/app.c):
 *   - CLI/env parsing and the poll() shell: poll {listener, client} with
 *     the timeout the app asks for (arlo_app_timeout_ms), then run one
 *     arlo_app_step() pass (drain link + due control tick).
 *   - Clean shutdown: SIGTERM/SIGINT set a signal-safe flag; the next
 *     loop pass breaks into the teardown (wdt_stop, link close, nvm
 *     close) and exits 0 (bead arlobot-pry.3 — the TSan S5 runner
 *     asserts this exit status).
 *   - Link lifecycle: accept one client (a newcomer while a client is
 *     connected is refused), attach the socket to the link port
 *     (sim_ports.h), tell the app link_up/link_down.
 *   - Reboot mechanics: when arlo_app_step() reports a requested reboot
 *     (RESET / NVM_ERASE), run the boot while the link is still open (a
 *     fault boot's FAULT frame precedes the sever, safety-v0 §3), then
 *     drop the client and re-arm the WDT.
 *   - The WDT monitor thread (wdt.h): expiry is handled as a simulated
 *     reset to the boot table with cause ARLO_FAULT_WDT_RESET.
 *   - Test-only injection hooks: the S5 superloop hang
 *     (ARLO_SIM_STALL_AFTER_MS) and, in the fi build, the boot-fault
 *     marker (case S6) and the per-row NVM latency/failure wrappers
 *     around the nvm ops table.
 *
 * The machine model (plant behind motor/encoder, the client socket behind
 * the link port, the monotonic clock, the WDT feed) lives in sim_ports.c.
 *
 * References:
 *   - arlobot-protocol-v0.md — link protocol, message map, config keys
 *   - safety-v0.md — watchdog and safety model, sim cases S3–S10
 *   - nvram-blob-v0.md — NVRAM file policy (§9), blob boot (§5, §10)
 *   - cal-capture-v0.md — plant model and fault case (§10)
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"
#include "arlobot_codec.h"
#include "link_tcp.h"
#include "nvm_file.h"
#include "plant.h"
#include "sim_ports.h"
#include "time.h"
#include "wdt.h"

#ifdef ARLO_FAULT_INJECTION
/* Fault injection (test/smoke builds only): the default
 * arlobot_sim target compiles neither this header's module nor the guarded
 * call sites below — see adapters/sim/faultinj.h. */
#include "faultinj.h"

/* Boot-fault marker (safety-v0 §2 case S6): 1 while the boot-latched fault
 * still owes its FAULT frame; pushed once when the first client connects
 * (the boot latch itself ran at startup, before any link existed). */
static int g_boot_fault_push_pending;
#endif

/* Fixed sim identity (§2 C1: board_id is the frozen sim constant; the
 * protocol major is 0 for the whole v0.x line, so a v0 host HELLOs
 * successfully). caps: SIM plus boot-derived CAL_TABLES_PRESENT (nvram
 * §10, derived by the app at the process boot; §10 defines bit1 as "cal
 * blob is VALID at boot", so a mid-session commit does not flip it). */
#define SIM_BOARD_ID 0x51C70001u
#define SIM_FW_MAJOR 0U
#define SIM_FW_MINOR 0U
#define SIM_FW_PATCH 0U
#define SIM_CAPS ARLO_CAP_SIM
/* HELLO_ACK.max_sample_hz: the protocol fixes the telemetry rate cap at
 * 100 Hz (§4 telemetry table: ODOM/ENCODERS/SAMPLE cap 100 Hz; §7
 * telem.sample_hz "cap 100"). */
#define SIM_MAX_SAMPLE_HZ 100U

/* poll() tick cap: bounds the loop period so shutdown is noticed promptly;
 * the poll timeout is otherwise the deadline to the next control tick
 * (the app clamps it to the same ceiling). */
#define SIM_POLL_TIMEOUT_MS 100

/* The sim WDT window (safety-v0 §3: models the frozen 200 ms PSoC WDT
 * window per ADR-0031 — 10 missed ticks; the window is deliberately tight
 * so an unfed blocking NVM operation trips it, which is what makes S18's
 * feed proof meaningful). The S5 stall hangs for 3x this window. */
#define SIM_WDT_TIMEOUT_MS 200U
#define SIM_WDT_STALL_MULT 3U

/* Nominal sim kinematics + control defaults (these mirror safety-v0 §7
 * ROM defaults; the live config store in the app overrides them at runtime).
 * The wheel PID gains are retuned for the plant closed loop in the
 * wheel-cps domain (kp/ki are cps-per-cps-error). The final cps -> PWM
 * stage is the calibration table, whose captured slope on this plant is
 * ~1 us per 9 cps, so the legacy m/s-domain 150/1500 become 150*9/k and
 * 1500*9/k with k = cpr/(2*pi*r) = 4547.9 — i.e. 0.3/3.0 — to keep the
 * calibrated closed-loop dynamics unchanged (under the identity
 * fallback the same gains see a 9x hotter loop, still stable: the
 * per-tick loop gain stays below 1). The placeholder gains predate the
 * plant and could not reach the ~150 us steady-state PWM for 0.3 m/s in
 * any practical time; the ROM config-store defaults for pid.* are
 * unchanged. */
static const arlo_pid_params_t sim_pid_params = {
    0.3f, 3.0f, 0.0f, 0.3f, 3.0f, 0.0f, 0.16f, 0.035f, 1000.0f,
};
static const arlo_pid_limits_t sim_pid_limits = {0.5f, 2.0f, 1.0f, 4.0f};
static const arlo_odom_params_t sim_odom_params = {0.035f, 0.16f, 1000.0f};

/* Sim plant defaults (cal-capture §10): first-order lag tau =
 * 60 ms (3 ticks) and a linear ground-truth curve of 9 cps per us of PWM
 * offset — full-scale +-500 us at ~4500 cps (~0.99 m/s at the sim
 * kinematics), mirroring the reference scale of cal-capture §4. The
 * 30-cps absolute floor is the §10/§4 quantization floor. */
static const arlo_sim_plant_params_t sim_plant_params = {
    9.0f, 60.0f, 20.0f, 1000.0f, 0.035f, 30.0f,
};

/* The app (the whole control state) and the shell's client socket. */
static arlo_app_t app;
static int g_client_fd = -1;

/* Clean-shutdown request (bead arlobot-pry.3): SIGTERM/SIGINT set this
 * flag (the only thing the handler may do — async-signal-safe); the
 * superloop checks it each pass and breaks into the normal teardown, so
 * the process exits 0 instead of dying on default disposition (-15).
 * No SA_RESTART, so a pending signal also wakes poll() early with
 * EINTR (the loop already continues on EINTR). */
static volatile sig_atomic_t g_shutdown_requested;

static void on_shutdown_signal(int sig) {
    (void)sig;
    g_shutdown_requested = 1;
}

/* NVRAM file adapter (nvram-blob-v0 §9 policy) + the ops table the app
 * boots its blob core over (ADR-0031): wraps the activated ports/nvm.h
 * globals and binds the core's per-row feed hook to the sim WDT, so a
 * blocking commit or full NVM_ERASE keeps the watchdog fed between rows
 * (safety-v0 §2: the two sanctioned inter-row feed sites; S17/S18). The
 * fi build adds the test-only per-row latency and failure injection
 * around the same globals (faultinj.h); the feed hook gains the unfed
 * control gate so a test can prove the hook is what holds the WDT. */
static nvm_file_t g_nvm = {-1};

static bool sim_nvm_read(void *user, uint16_t off, uint8_t *buf, uint16_t len) {
    (void)user;
    return nvm_read(off, buf, len);
}

static bool sim_nvm_write_rows(void *user, uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    (void)user;
#ifdef ARLO_FAULT_INJECTION
    arlo_faultinj_nvm_hook(); /* S17 per-row commit latency (no-op unless armed) */
#endif
    return nvm_write_rows(off, buf, n_rows);
}

static bool sim_nvm_erase_rows(void *user, uint16_t off, uint16_t n_rows) {
    (void)user;
#ifdef ARLO_FAULT_INJECTION
    if (arlo_faultinj_nvm_erase_hook(off, n_rows)) {
        return false; /* one-shot injected erase failure (T18 model) */
    }
#endif
    return nvm_erase_rows(off, n_rows);
}

static void sim_nvm_feed(void *user) {
    (void)user;
#ifdef ARLO_FAULT_INJECTION
    if (arlo_faultinj_nvm_no_feed()) {
        return; /* unfed control (S18 negative case): proves the feed hook */
    }
#endif
    wdt_feed();
}

/* lvd_poll/lvd_event/lvd_user NULL: the app composition (core/app.c
 * boot_core) binds the LVD hooks on top of this table (arlobot-thlj.3). */
static const arlo_nvm_ops_t g_sim_nvm_ops = {
    sim_nvm_read, sim_nvm_write_rows, sim_nvm_erase_rows, sim_nvm_feed, NULL, NULL, NULL, NULL};

/* S5 injection state (see SIM_WDT_STALL_MULT): 0 disables the hook; the
 * injection fires once per process, timed from the client connect. */
static uint32_t g_stall_after_ms;
static uint32_t g_stall_client_ms;
static int g_stall_done;

/* Print the one-line CLI usage contract (see the file block). */
static void usage(FILE *out) {
    fprintf(out, "usage: arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH\n");
}

/* Strict dotted-quad IPv4 check: four decimal octets of 0–255, no leading
 * shorthand (no "1.2.3", no "0x" forms, no trailing junk). Hand-rolled to
 * enforce this contract independently of libc parser leniency. */
static int is_dotted_quad(const char *s) {
    int octets = 0;
    while (*s != '\0') {
        unsigned value = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            value = value * 10U + (unsigned)(*s - '0');
            if (value > 255U) {
                return 0;
            }
            digits++;
            s++;
        }
        if (digits == 0) {
            return 0;
        }
        octets++;
        if (*s == '.') {
            s++;
        } else if (*s != '\0') {
            return 0;
        }
    }
    return octets == 4;
}

/* Parse the --tcp value "IPv4:port" in strict contract form: dotted-quad
 * host, decimal port in [1, 65535], nothing else. All five arguments are
 * non-NULL; `arg` and `err` are inputs, `host` and `port` are out-params.
 * The host part (NUL-terminated, needs host_cap bytes including the
 * terminator) is written whenever a ':' split succeeds, even if it then
 * fails the dotted-quad check; `port` is written only on success. On
 * failure writes a clear reason into `err` (a static string) and returns
 * 0; returns 1 on success. */
static int parse_tcp_arg(const char *arg, char *host, size_t host_cap, uint16_t *port,
                         const char **err) {
    const char *colon = strrchr(arg, ':');
    size_t host_len;
    unsigned long value;
    char *end;

    if (colon == NULL || colon == arg) {
        *err = "must be IPv4:port (missing ':')";
        return 0;
    }
    host_len = (size_t)(colon - arg);
    if (host_len + 1U > host_cap) {
        *err = "host part too long";
        return 0;
    }
    memcpy(host, arg, host_len);
    host[host_len] = '\0';
    if (!is_dotted_quad(host)) {
        *err = "host must be a dotted-quad IPv4 address (octets 0-255)";
        return 0;
    }
    if (colon[1] == '\0') {
        *err = "missing port after ':'";
        return 0;
    }
    errno = 0;
    value = strtoul(colon + 1, &end, 10);
    if (*end != '\0' || errno == ERANGE || value == 0UL || value > 65535UL) {
        *err = "port must be a decimal number in [1, 65535]";
        return 0;
    }
    *port = (uint16_t)value;
    return 1;
}

/* Test-only superloop hang (S5 injection, safety-v0 §9): blocks the loop
 * without feeding the watchdog — the full-hang model. The WDT monitor
 * thread keeps running, so it expires during the hang. */
static void sim_hang(uint32_t ms) {
    struct timespec ts = {(time_t)(ms / 1000U), (long)(ms % 1000U) * 1000000L};
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

/* Sever the client link (a reset or a link error): close the socket and
 * return the session to UNSYNC so the app stops generating telemetry for
 * a ghost client; a newcomer must HELLO again (§2). Odometer, plant, and
 * fault state deliberately persist — a link drop is not a reboot. */
static void drop_client(const char *why) {
    if (g_client_fd >= 0) {
        fprintf(stderr, "arlobot_sim: client disconnected (%s)\n", why);
        arlo_sim_link_detach(); /* closes the socket (sim_ports.h) */
        g_client_fd = -1;
    }
    arlo_app_link_down(&app);
}

/* Simulated reset to the boot-state table (safety-v0 §3): run the app's
 * boot sequence while the link is still open — a fault boot (nonzero
 * boot_code: ARLO_FAULT_WDT_RESET, ARLO_FAULT_NVM_ERASE_FAILED) pushes
 * its FAULT frame on the wire before the sever (§3); a clean command boot
 * (RESET / NVM_ERASE, code 0) runs the §5 RESET-only recovery and
 * reports nothing — then drop the client (a reset severs the link; the
 * host must reconnect and HELLO) and re-arm the WDT monitor (the expiry
 * thread exits after firing, wdt.h). Returns 0, or -1 when the WDT could
 * not be re-armed (fatal: the loop would run unwatched). */
static int sim_reboot(uint16_t boot_code, const char *why) {
    fprintf(stderr, "arlobot_sim: simulated reset to boot state (boot cause %u)\n",
            (unsigned)boot_code);
    arlo_app_boot(&app, boot_code);
    drop_client(why);
    if (wdt_start(SIM_WDT_TIMEOUT_MS, NULL, NULL) != 0) {
        fprintf(stderr, "arlobot_sim: cannot re-arm WDT after reset (%s); exiting\n",
                strerror(errno));
        return -1;
    }
    return 0;
}

/* Entry point. Exit codes:
 *   0  --help, or the superloop ended (clean shutdown; a poll error or a
 *      failed WDT re-arm also breaks the loop and exits 0)
 *   2  CLI or env-var validation failure (bad/duplicate/missing options,
 *      invalid injection env vars)
 *   1  startup failure after validation (nvm-file open, TCP listen, or
 *      WDT start) */
int main(int argc, char **argv) {
    char host[64];
    char nvm_path[4096];
    uint16_t port = 0;
    int have_tcp = 0;
    int have_nvm = 0;
    int listen_fd;

    /* Link writes go out with plain write() (link_tcp.c): a dead peer
     * must surface as EPIPE, not kill the process mid-frame. */
    signal(SIGPIPE, SIG_IGN);

    /* Clean shutdown on SIGTERM/SIGINT (see g_shutdown_requested):
     * deliberately no SA_RESTART so poll() returns EINTR and the loop
     * notices the flag on the very next pass. */
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_shutdown_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);
    }

    host[0] = '\0';
    nvm_path[0] = '\0';
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            usage(stdout);
            return 0;
        } else if (strcmp(argv[i], "--tcp") == 0) {
            const char *err;
            if (have_tcp) {
                fprintf(stderr, "arlobot_sim: error: --tcp given more than once\n");
                usage(stderr);
                return 2;
            }
            if (i + 1 >= argc) {
                fprintf(stderr, "arlobot_sim: error: --tcp requires a value\n");
                usage(stderr);
                return 2;
            }
            if (!parse_tcp_arg(argv[++i], host, sizeof host, &port, &err)) {
                fprintf(stderr, "arlobot_sim: error: --tcp '%s' %s\n", argv[i], err);
                usage(stderr);
                return 2;
            }
            have_tcp = 1;
        } else if (strcmp(argv[i], "--nvm-file") == 0) {
            if (have_nvm) {
                fprintf(stderr, "arlobot_sim: error: --nvm-file given more than once\n");
                usage(stderr);
                return 2;
            }
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                fprintf(stderr, "arlobot_sim: error: --nvm-file requires a non-empty path\n");
                usage(stderr);
                return 2;
            }
            if (strlen(argv[++i]) >= sizeof nvm_path) {
                fprintf(stderr, "arlobot_sim: error: --nvm-file path too long\n");
                usage(stderr);
                return 2;
            }
            snprintf(nvm_path, sizeof nvm_path, "%s", argv[i]);
            have_nvm = 1;
        } else {
            fprintf(stderr, "arlobot_sim: error: unknown argument '%s'\n", argv[i]);
            usage(stderr);
            return 2;
        }
    }
    if (!have_tcp) {
        fprintf(stderr, "arlobot_sim: error: missing required --tcp 127.0.0.1:PORT\n");
        usage(stderr);
        return 2;
    }
    if (!have_nvm) {
        fprintf(stderr, "arlobot_sim: error: missing required --nvm-file PATH\n");
        usage(stderr);
        return 2;
    }

    /* S5 injection hook (safety-v0 §9): test-only, off unless set. */
    {
        const char *stall_env = getenv("ARLO_SIM_STALL_AFTER_MS");
        if (stall_env != NULL && stall_env[0] != '\0') {
            char *end = NULL;
            unsigned long v = strtoul(stall_env, &end, 10);
            if (*end != '\0' || v == 0UL || v > 60000UL) {
                fprintf(stderr, "arlobot_sim: error: invalid ARLO_SIM_STALL_AFTER_MS '%s'\n",
                        stall_env);
                return 2;
            }
            g_stall_after_ms = (uint32_t)v;
        }
    }

#ifdef ARLO_FAULT_INJECTION
    /* Plant-stall-only env pins: validate at startup so
     * a bad value refuses boot like ARLO_SIM_STALL_AFTER_MS above. The fi
     * build applies them inside faultinj's env arming (faultinj.h); they
     * pin the plant stall window only and never arm the S5 hang above. */
    if (arlo_faultinj_stall_pin_check() != 0) {
        fprintf(stderr, "arlobot_sim: error: invalid plant-stall pin env var "
                        "(start 0..10000 ms, duration 0..5000 ms, trigger 1..8000 cps; "
                        "start and trigger are exclusive)\n");
        return 2;
    }
#endif

    /* NVRAM policy (nvram §9) before anything else: a wrong-size backing
     * file must refuse startup, never be truncated or recreated. */
    {
        const char *nvm_err = NULL;
        if (nvm_file_open(&g_nvm, nvm_path, &nvm_err) != NVM_FILE_OK) {
            fprintf(stderr, "arlobot_sim: error: --nvm-file '%s': %s\n", nvm_path,
                    nvm_err != NULL ? nvm_err : strerror(errno));
            return 1;
        }
        nvm_file_activate(&g_nvm);
    }

    listen_fd = link_tcp_listen(host, port);
    if (listen_fd < 0) {
        fprintf(stderr, "arlobot_sim: error: cannot listen on %s:%u (%s)\n", host, (unsigned)port,
                strerror(errno));
        nvm_file_close(&g_nvm);
        return 1;
    }
    fprintf(stderr, "arlobot_sim: listening on %s:%u (nvm-file %s)\n", host, (unsigned)port,
            nvm_path);

    /* Machine model behind the ports, then the app: the boot sequence
     * (nvm boot over the ops table, config load, PID/FSM/session init,
     * plant standstill through the encoder-clear pair) runs inside
     * arlo_app_init exactly like a cold boot (safety-v0 §3). */
    arlo_sim_ports_init(&sim_plant_params);
    {
        arlo_app_cfg_t cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.board_id = SIM_BOARD_ID;
        cfg.fw_major = SIM_FW_MAJOR;
        cfg.fw_minor = SIM_FW_MINOR;
        cfg.fw_patch = SIM_FW_PATCH;
        cfg.git_hash = "sim"; /* fixed sim stamp (no firmware build metadata) */
        cfg.build_date = 0U;
        cfg.caps = SIM_CAPS;
        cfg.max_sample_hz = SIM_MAX_SAMPLE_HZ;
        cfg.nvm_ops = &g_sim_nvm_ops;
        cfg.pid_params = &sim_pid_params;
        cfg.pid_limits = &sim_pid_limits;
        cfg.odom_params = &sim_odom_params;
        arlo_app_init(&app, &cfg);
    }
#ifdef ARLO_FAULT_INJECTION
    /* Boot-fault marker (case S6): the fi build models
     * the .noinit hard-fault marker — latch the boot fault after the clean
     * process boot (mirroring the WDT boot path), mirrored into modectl so
     * the sim boots IDLE-blocked; the mask-changed flag is consumed so the
     * tick loop stays quiet, and the FAULT frame is pushed once when a
     * client connects (there is no link at boot to report on). */
    {
        unsigned boot_code = arlo_faultinj_boot_fault_code();
        if (boot_code != 0U) {
            arlo_safety_boot_latch(&app.safety, boot_code);
            arlo_modectl_set_fw_fault(&app.modectl, 1U);
            (void)arlo_safety_take_mask_changed(&app.safety); /* reported on connect */
            g_boot_fault_push_pending = 1;
        }
    }
#endif
    if (wdt_start(SIM_WDT_TIMEOUT_MS, NULL, NULL) != 0) {
        fprintf(stderr, "arlobot_sim: error: cannot start WDT monitor (%s)\n", strerror(errno));
        link_tcp_close(listen_fd);
        nvm_file_close(&g_nvm);
        return 1;
    }

    for (;;) {
        struct pollfd fds[2];
        nfds_t nfds = 1;
        int timeout;
        int rc;

        if (g_shutdown_requested != 0) {
            /* SIGTERM/SIGINT: break into the teardown below (wdt_stop,
             * link close, nvm close) and exit 0. Checked before the WDT
             * poll so a shutdown is never preempted by a simulated
             * reboot. */
            fprintf(stderr, "arlobot_sim: shutdown signal received\n");
            break;
        }

        if (wdt_expired()) {
            /* Simulated WDT reset (safety-v0 §3): the expiry latch lives
             * inside the WDT monitor (wdt.h), so the superloop just polls
             * it here — the sim cannot report from a hung loop any more
             * than hardware can, and the report belongs to the post-reset
             * boot (§3). Re-init to the boot table, report wdt_reset, drop
             * the link — then keep running as the "rebooted" firmware.
             * sim_reboot re-arms the monitor, which clears the latch. */
            if (sim_reboot(ARLO_FAULT_WDT_RESET, "wdt reset") != 0) {
                break;
            }
            continue;
        }

        if (g_stall_after_ms != 0U && !g_stall_done && g_client_fd >= 0 &&
            (int32_t)(time_ms() - g_stall_client_ms) >= (int32_t)g_stall_after_ms) {
            g_stall_done = 1;
            fprintf(stderr, "arlobot_sim: S5 injection — hanging the superloop for %u ms\n",
                    (unsigned)(SIM_WDT_TIMEOUT_MS * SIM_WDT_STALL_MULT));
            sim_hang(SIM_WDT_TIMEOUT_MS * SIM_WDT_STALL_MULT);
            arlo_app_reprime_tick(&app); /* no burst catch-up after the hang */
            continue;
        }

        /* Poll only until the next control tick is due (50 Hz cadence). */
        timeout = (int)arlo_app_timeout_ms(&app);
        if (timeout > SIM_POLL_TIMEOUT_MS) {
            timeout = SIM_POLL_TIMEOUT_MS;
        }

        fds[0].fd = listen_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        if (g_client_fd >= 0) {
            fds[1].fd = g_client_fd;
            /* POLLOUT only while the link port is write-gated (a write hit
             * EAGAIN): the port drops frames until the socket drains, and
             * registering POLLOUT permanently would spin the poll loop. */
            fds[1].events = POLLIN;
            if (!arlo_sim_link_writable()) {
                fds[1].events |= POLLOUT;
            }
            fds[1].revents = 0;
            nfds = 2;
        }
        rc = poll(fds, nfds, timeout);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "arlobot_sim: poll failed (%s); exiting\n", strerror(errno));
            break;
        }
        if (fds[0].revents & POLLIN) {
            int incoming = link_tcp_accept(listen_fd);
            if (incoming >= 0) {
                if (g_client_fd >= 0) {
                    /* Single-client link: refuse the newcomer. */
                    link_tcp_close(incoming);
                } else {
                    g_client_fd = incoming;
                    arlo_sim_link_attach(incoming);
                    g_stall_client_ms = time_ms();
                    arlo_app_link_up(&app);
                    fprintf(stderr, "arlobot_sim: client connected\n");
#ifdef ARLO_FAULT_INJECTION
                    /* Boot-fault marker (case S6): report the boot-latched fault on the
                     * wire now that a link exists (the sim_reboot precedent: push the
                     * report before anything else touches the link). */
                    if (g_boot_fault_push_pending) {
                        g_boot_fault_push_pending = 0;
                        arlo_app_push_fault(&app);
                        if (arlo_app_take_tx_error(&app)) {
                            drop_client("boot-fault tx error");
                        }
                    }
#endif
                }
            }
        }
        if (nfds == 2 && (fds[1].revents & POLLOUT)) {
            arlo_sim_link_set_writable(1); /* backpressure cleared */
        }
        if (nfds == 2 && (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL))) {
            drop_client("socket event");
        }

        /* One superloop pass: drain the link through the app's framing
         * reader + dispatcher, run the control tick if due. A requested
         * reboot (RESET / NVM_ERASE) is acted on here: boot with the link
         * still open, then sever and re-arm (C21: the ACK's bytes are
         * already fully written when step returns). */
        if (arlo_app_step(&app)) {
            uint16_t code = 0U;
            (void)arlo_app_take_reboot(&app, &code);
            if (wdt_expired()) {
                /* A WDT expiry that fired during a blocking erase outranks
                 * the command cause (the watchdog really did fire); the
                 * latch is cleared by sim_reboot's wdt_start re-arm, so
                 * the loop does not reboot twice. */
                code = ARLO_FAULT_WDT_RESET;
            }
            if (sim_reboot(code, code != 0U ? "wdt reset" : "command reboot") != 0) {
                exit(1);
            }
            continue;
        }
        /* Link health: the port latches "closed" on peer EOF, a hard read
         * error, or a DEAD write (EPIPE/ECONNRESET/ENOTCONN); a DROPPED
         * write (backpressure) never reaches here — the app counted it
         * and the session stays up (protocol §1 drop policy). */
        if (arlo_sim_link_take_closed()) {
            drop_client("peer closed");
        } else if (arlo_app_take_tx_error(&app)) {
            drop_client("tx error");
        }
    }

    wdt_stop();
    drop_client("shutdown");
    link_tcp_close(listen_fd);
    nvm_file_close(&g_nvm);
    return 0;
}
