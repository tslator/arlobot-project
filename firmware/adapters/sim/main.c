/* main.c — arlobot_sim: the sim superloop twin — a Linux process running
 * the same core firmware modules as the target, talking the link protocol
 * over TCP.
 *
 * CLI contract:
 *   arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH
 * Both options are required; the --tcp value must be a dotted-quad IPv4
 * address plus a decimal port in [1, 65535]. Any violation prints a clear
 * message to stderr and exits nonzero. The nvm-file is opened through the
 * sim file-NVRAM adapter (nvm_file.h): missing file -> created 0x00-filled;
 * wrong size -> refuse start (nvram-blob-v0 §9).
 *
 * Superloop:
 *   - Link handling: bind a single-client TCP listener on --tcp, then
 *     poll() {listener, client}: accept one client (a newcomer while a
 *     client is connected is refused), pump client bytes through the core
 *     framing reader (core/framing.h) into arlo_session dispatch
 *     (core/session.h), and flush the session's framed replies back out
 *     the socket.
 *   - Control tick (20 ms): modectl watchdogs, the PID + accel limiter
 *     (ramp seam bound via arlo_modectl_set_ramp_to_zero), the safety
 *     monitor tick + event-driven FAULT push (safety-v0 §4–§7:
 *     core/safety.h wired into the loop, the encoder path sanitized
 *     through it, and the §7 CMD_VEL NaN/inf guard), the sim plant
 *     (first-order motor lag + encoder quantization, cal-capture §10 —
 *     its outputs feed the PID feedback and the odometer), the session
 *     odometer update, and the sim WDT feed.
 *   - Telemetry: a STATUS frame at 5 Hz while READY plus the
 *     telem-key-gated ODOM / ENCODERS / SAMPLE streams (protocol §4).
 *   - WDT expiry model (safety-v0 §3, case S5): re-inits the core to the
 *     boot-state table (§3), reports the latched wdt_reset fault on the
 *     wire, drops the link, and keeps running as the "rebooted" sim.
 *   - Test-only S5 injection hook: ARLO_SIM_STALL_AFTER_MS=<ms> hangs the
 *     superloop once, that many ms after a client connects (safety-v0 §9).
 *   - Unknown-to-the-session commands route through arlo_modectl_command
 *     (mode gate + ACK/NACK); anything still unclaimed is dropped with a
 *     stderr note.
 *
 * Adapters may use libc/POSIX; arlobot_core's libm-free discipline is
 * untouched — this target links arlobot_core + pthread only.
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
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "arlobot_codec.h"
#include "config.h"
#include "framing.h"
#include "link_tcp.h"
#include "modectl.h"
#include "nvm_file.h"
#include "nvmcore.h"
#include "pid.h"
#include "plant.h"
#include "safety.h"
#include "session.h"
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
 * §10, set in main after the blob boot; §10 defines bit1 as "cal blob is
 * VALID at boot", so a mid-session commit does not flip it). */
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
 * the poll timeout is otherwise the deadline to the next control tick. */
#define SIM_POLL_TIMEOUT_MS 100

/* Control tick (repo-plan §7 S1: 20 ms = 50 Hz), STATUS telemetry divider
 * (every 10 ticks = 5 Hz), and the sim WDT window (safety-v0 §3: models
 * the frozen 200 ms PSoC WDT window per ADR-0031 — 10 missed ticks; the
 * window is deliberately tight so an unfed blocking NVM operation trips
 * it, which is what makes S18's feed proof meaningful). */
#define SIM_TICK_MS 20U
#define SIM_STATUS_TICK_DIV 10U
#define SIM_WDT_TIMEOUT_MS 200U

/* Wheel-revolution constant for the plant-cps -> m/s conversion (the plant
 * uses the same 2*pi/cpr mapping; encoder path). */
#define SIM_TWO_PI 6.283185307179586f

/* S5 fault injection (safety-v0 §9): with ARLO_SIM_STALL_AFTER_MS=<ms> set,
 * the superloop hangs once, that many ms after a client connects, for 3x
 * the WDT window — long enough for the WDT monitor to expire while the
 * loop is hung. Test-only hook; the smoke test drives S5 through it. */
#define SIM_WDT_STALL_MULT 3U

/* Nominal sim kinematics + control defaults (these mirror safety-v0 §7
 * ROM defaults; the live config store in g_cfg overrides them at runtime).
 * The wheel PID gains are retuned for the plant closed loop
 * (kp/ki in us-per-(m/s) against the plant's ~9 cps/us ground truth:
 * the placeholder gains predate the plant and could not reach the
 * ~150 us steady-state PWM for 0.3 m/s in any practical time); the
 * ROM config-store defaults for pid.* are unchanged. */
static const arlo_pid_params_t sim_pid_params = {
    150.0f, 1500.0f, 0.0f, 150.0f, 1500.0f, 0.0f, 0.16f,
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

/* RX read buffer and the pending-TX frame buffer. One encoded frame is at
 * most ARLO_FRAME_MAX_PAYLOAD_BYTES + 3 bytes (§1.1); 8 frames of TX
 * slack means the buffer only needs a mid-feed flush in pathological
 * bursts. */
#define SIM_RX_MAX 4096U
#define SIM_TX_MAX (8U * (ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U))

typedef struct sim_state {
    arlo_session_t session;
    arlo_framing_t reader;
    int client_fd;
    uint8_t tx[SIM_TX_MAX];
    size_t tx_len;
} sim_state_t;

static sim_state_t sim;
static nvm_file_t g_nvm = {-1};

/* NVRAM blob core (nvram-blob-v0 §5, §10): booted
 * over the activated file adapter (ports bound through the linked
 * adapter's globals). g_cal_body is the sim's RAM cal image — the body
 * CAL_GET_TABLE answers with: the blob core's image after boot/commit,
 * or the zeroed identity fallback after CAL_CLEAR (RAM-only, §10). */
static arlo_nvm_t g_nvm_core;
static uint8_t g_cal_body[ARLO_NVM_CAL_PAYLOAD];

/* The adapter's NVRAM ops table (ADR-0031): wraps the activated
 * ports/nvm.h globals and binds the core's per-row feed hook to the sim
 * WDT, so a blocking commit or full NVM_ERASE keeps the watchdog fed
 * between rows (safety-v0 §2: the two sanctioned inter-row feed sites;
 * S17/S18). The fi build adds the test-only per-row latency and failure
 * injection around the same globals (faultinj.h); the feed hook gains the
 * unfed control gate so a test can prove the hook is what holds the WDT. */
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

static const arlo_nvm_ops_t g_sim_nvm_ops = {sim_nvm_read, sim_nvm_write_rows, sim_nvm_erase_rows,
                                             sim_nvm_feed, NULL};

/* Boot the blob core over the activated adapter and refresh the RAM cal
 * image (§5). Callers pair this with arlo_nvm_cfg_load (live config) and
 * the caps bit1 / modectl nvm_error mirrors (§10). */
static void nvm_boot_sync(void) {
    arlo_nvm_init(&g_nvm_core, &g_sim_nvm_ops);
    arlo_nvm_boot(&g_nvm_core);
    memcpy(g_cal_body, arlo_nvm_cal_image(&g_nvm_core), sizeof g_cal_body);
}

/* Forward declarations (defined below the control-tick block). */
static int tx_flush(sim_state_t *s);
static void drop_client(sim_state_t *s, const char *why);
static void sim_command_reboot(unsigned boot_code);

/* Control state: mode FSM + watchdogs, PID + accel limiter, and
 * the plant-facing measurements. The plant closes the loop:
 * applied PWM -> first-order lag -> meas_* (PID feedback, m/s at the
 * wheel) and enc_* (quadrature counts for the odometer). */
static arlo_modectl_t modectl;
static arlo_pid_t pid;
static arlo_sim_plant_t plant;
/* Safety monitor (safety-v0 §4–§7): the fault latch + loop-overrun
 * + encoder-sanity + command-guard state. Wired into the control tick
 * below; its masks/counters feed the FAULT (0x50) frames and STATUS bit9. */
static arlo_safety_t safety;
/* Live config store (protocol §7): ROM defaults at boot; CFG_SET
 * applies through arlo_config_set (atomic reject, safety-v0 §7 bounds),
 * CFG_CLEAR resets to defaults. The pid and lim key groups are pushed
 * into the running PID instance below; the kin, tmo and telem groups
 * persist in the store for their consumers (cal-capture). */
static arlo_config_t g_cfg;
static float meas_l;
static float meas_r;
static int32_t enc_l;
static int32_t enc_r;
/* Encoder-path state: previous plant counts (for the wrap-safe
 * per-tick deltas fed to arlo_safety_enc_sample) and the odometer's
 * virtual counts driven by the monitor-sanitized cps (identical to the
 * plant counts while every sample is plausible; substituted rate on an
 * implausible stream). */
static int32_t prev_enc_l;
static int32_t prev_enc_r;
static int32_t virt_enc_l;
static int32_t virt_enc_r;
static float odom_acc_l;
static float odom_acc_r;
static uint32_t uptime_ms;
static uint32_t tick_div;      /* STATUS divider counter */
static float telem_odom_acc;   /* ODOM rate accumulator (telem.odom_hz) */
static float telem_enc_acc;    /* ENCODERS rate accumulator (telem.enc_hz) */
static float telem_sample_acc; /* SAMPLE rate accumulator (telem.sample_hz) */
static uint16_t status_pkt;    /* STATUS.packet_number */
static volatile int g_wdt_expired;
static arlo_session_init_t g_session_id;

/* S5 injection state (see SIM_WDT_STALL_MULT): 0 disables the hook; the
 * injection fires once per process, timed from the client connect. */
static uint32_t g_stall_after_ms;
static uint32_t g_stall_client_ms;
static int g_stall_done;

/* Print the one-line CLI usage contract (see the file block). */
static void usage(FILE *out) {
    fprintf(out, "usage: arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH\n");
}

/* Monotonic millisecond clock for the framing reader's §1.3 byte-gap rule
 * (wrap-safe delta math lives in the reader). Returns 0 if clock_gettime
 * fails; CLOCK_MONOTONIC does not fail on the sim's supported platforms. */
static uint32_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return (uint32_t)(((uint64_t)ts.tv_sec * 1000ULL) + (uint64_t)(ts.tv_nsec / 1000000L));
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

/* Session output sink: append the fully encoded frame to the TX buffer,
 * flushing to the socket first if it would overflow. A frame that still
 * cannot fit is dropped with a warning (build-bug territory, not link
 * data). */
static void session_tx_sink(void *user, const uint8_t *frame, size_t frame_len) {
    sim_state_t *s = user;
    if (frame_len > SIM_TX_MAX - s->tx_len) {
        if (s->client_fd >= 0 && s->tx_len > 0U) {
            if (link_tcp_write_all(s->client_fd, s->tx, s->tx_len) != 0) {
                fprintf(stderr,
                        "arlobot_sim: tx flush failed (%s); dropping %zu buffered byte(s)\n",
                        strerror(errno), s->tx_len);
            }
            s->tx_len = 0U;
        }
        if (frame_len > SIM_TX_MAX) {
            fprintf(stderr, "arlobot_sim: reply frame too large (%zu bytes); dropped\n", frame_len);
            return;
        }
    }
    memcpy(s->tx + s->tx_len, frame, frame_len);
    s->tx_len += frame_len;
}

/* Emit one MCU->host frame (envelope seq 0, §1.2) through the shared tx
 * sink — the ACK/NACK/snapshot replies of the Config dispatcher. A frame
 * that fails to encode (body larger than the fixed buffer allows) is
 * dropped silently: every caller passes a schema-sized body, so encode
 * failure is a build bug, not link data. */
static void emit_reply(uint8_t msg_id, const uint8_t *body, size_t body_len) {
    uint8_t frame[ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U];
    size_t flen = 0;
    if (arlo_frame_encode(frame, sizeof frame, &flen, msg_id, 0U, body, body_len) == ARLO_OK) {
        session_tx_sink(&sim, frame, flen);
    }
}

/* ACK (ref_id, ref_seq) — §3.4: exactly one response per ACKed-class
 * command, emitted in arrival order (the session already occupied the
 * single pending slot for the command being answered). */
static void emit_ack(uint8_t ref_id, uint8_t ref_seq) {
    arlo_ack_fields_t f;
    uint8_t body[ARLO_ACK_BODY_BYTES];
    size_t n = 0;
    f.ref_id = ref_id;
    f.ref_seq = ref_seq;
    if (arlo_ack_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit_reply(ARLO_MSG_ACK, body, n);
    }
}

/* NACK (ref_id, ref_seq, err) — §4/§5.3. */
static void emit_nack(uint8_t ref_id, uint8_t ref_seq, uint8_t err_code) {
    arlo_nack_fields_t f;
    uint8_t body[ARLO_NACK_BODY_BYTES];
    size_t n = 0;
    f.ref_id = ref_id;
    f.ref_seq = ref_seq;
    f.err_code = err_code;
    if (arlo_nack_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit_reply(ARLO_MSG_NACK, body, n);
    }
}

/* Mirror the blob-fault OR (STATUS.nvm_error, nvram §10) into the mode
 * FSM so PID/RAW entry is gated while any blob fault is latched (§5.2,
 * err 6). Called at boot/reset and after every cal commit — a good save
 * clears the fault and opens the gate without a reboot (nvram §12 T11). */
static void nvm_mirror_modectl_fault(void) {
    arlo_modectl_set_nvm_error(&modectl, arlo_nvm_nvm_error(&g_nvm_core) ? 1U : 0U);
}

/* CAL_* dispatcher (protocol §6, nvram-blob §10).
 * Reached only for frames the session already accepted (post-HELLO,
 * well-framed); CAL_WRITE_TABLE payloads that fail the §6 validator were
 * NACK'd in session.c before this point.
 *  - CAL_GET_TABLE: answer with the current RAM image as a CAL_TABLE
 *    frame (a response, not a command, §3.4), then the ACK.
 *  - CAL_WRITE_TABLE: single-shot validate-apply-persist (§6). The blob
 *    core validates the 134 B body before touching NVRAM (REJECT leaves
 *    the old table active → NACK(BAD_PAYLOAD)), runs the A/B ping-pong
 *    commit with read-back verify (verify/write failure → NACK(NVM_ERROR),
 *    fault latched), and answers NACK(BUSY) while a commit is in flight
 *    (§10). On success the RAM image is the committed body, the cal-blob
 *    fault clears without a reboot (T11), and the modectl mirror is
 *    refreshed so the PID/RAW gate opens immediately.
 *  - CAL_CLEAR: RAM-only identity fallback (§10) — magic-gated (§4);
 *    nothing is persisted and caps/blob faults do not change. */
static void handle_cal_frame(const arlo_frame_t *frame) {
    if (frame->msg_id == ARLO_MSG_CAL_GET_TABLE) {
        emit_reply(ARLO_MSG_CAL_TABLE, g_cal_body, sizeof g_cal_body);
        emit_ack(frame->msg_id, frame->seq);
        return;
    }
    if (frame->msg_id == ARLO_MSG_CAL_WRITE_TABLE) {
        /* Sanctioned blocker window (safety-v0 §4): the commit is synchronous
         * and can outlast the overrun budget (worst case 64 rows × 20 ms), so
         * suspend the loop-overrun detector around it. Resume immediately
         * after the call — before any rc branch — so no result path (OK,
         * BUSY, NVM_ERROR, BAD_PAYLOAD) can leak the suspended state and
         * permanently disarm the detector. */
        arlo_safety_set_suspend(&safety, 1U);
        arlo_nvm_commit_result_t rc =
            arlo_nvm_commit_cal(&g_nvm_core, frame->body, frame->body_len);
        arlo_safety_set_suspend(&safety, 0U);
        if (rc == ARLO_NVM_COMMIT_OK) {
            memcpy(g_cal_body, arlo_nvm_cal_image(&g_nvm_core), sizeof g_cal_body);
            nvm_mirror_modectl_fault();
            emit_ack(frame->msg_id, frame->seq);
        } else if (rc == ARLO_NVM_COMMIT_BUSY) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BUSY);
        } else if (rc == ARLO_NVM_COMMIT_NVM_ERROR) {
            nvm_mirror_modectl_fault();
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_NVM_ERROR);
        } else {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
        }
        return;
    }
    /* CAL_CLEAR (0x33): magic 0x43414C30 ("CAL0"), else NACK(BAD_PAYLOAD). */
    {
        arlo_cal_clear_fields_t cc;
        if (arlo_cal_clear_decode(frame->body, frame->body_len, &cc) != ARLO_OK ||
            cc.magic != ARLO_CAL_CLEAR_MAGIC) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        memset(g_cal_body, 0, sizeof g_cal_body);
        emit_ack(frame->msg_id, frame->seq);
    }
}

/* One CFG_SNAPSHOT frame (key, value) — §4 0x41, not acked. */
static void emit_cfg_snapshot(uint16_t key, float value) {
    arlo_cfg_snapshot_fields_t f;
    uint8_t body[ARLO_CFG_SNAPSHOT_BODY_BYTES];
    size_t n = 0;
    f.key = key;
    f.value = value;
    if (arlo_cfg_snapshot_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit_reply(ARLO_MSG_CFG_SNAPSHOT, body, n);
    }
}

/* FAULT (0x50) push (protocol §5.1 v0.2): encode the monitor's
 * current state — active/latched masks, the four since-boot counters and
 * t_ms — and emit exactly one frame through the shared tx sink. Event
 * driven + on-query only; never ACKed (the session classifies the whole
 * 0x5 class as never-ACKed, §3.4). */
static void push_fault_frame(void) {
    arlo_fault_fields_t f;
    uint8_t body[ARLO_FAULT_BODY_BYTES];
    size_t n = 0;
    f.active_mask = safety.active_mask;
    f.latched_mask = safety.latched_mask;
    f.event_count = safety.event_count;
    f.near_miss_count = safety.near_miss_count;
    f.enc_spike_count = safety.enc_spike_count;
    f.cmd_reject_count = safety.cmd_reject_count;
    f.t_ms = now_ms();
    if (arlo_fault_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit_reply(ARLO_MSG_FAULT, body, n);
    }
}

/* Live-apply hook (protocol §7 "CFG_SET applies live"): push the store's
 * pid.* gains and lim.* limits into the running PID instance through the
 * PID setters (gains without integrator reset; set_limits re-clamps
 * the stored target). track_width keeps the sim's compiled kinematic —
 * the kin.* group persists in the store for its consumers. */
static void apply_config_to_pid(void) {
    arlo_pid_params_t p = pid.params;
    arlo_pid_limits_t lm = pid.limits;
    float v;
    if (arlo_config_get(&g_cfg, ARLO_CFG_PID_KP_L, &v) == ARLO_CFG_OK) {
        p.kp_l = v;
    }
    if (arlo_config_get(&g_cfg, ARLO_CFG_PID_KI_L, &v) == ARLO_CFG_OK) {
        p.ki_l = v;
    }
    if (arlo_config_get(&g_cfg, ARLO_CFG_PID_KD_L, &v) == ARLO_CFG_OK) {
        p.kd_l = v;
    }
    if (arlo_config_get(&g_cfg, ARLO_CFG_PID_KP_R, &v) == ARLO_CFG_OK) {
        p.kp_r = v;
    }
    if (arlo_config_get(&g_cfg, ARLO_CFG_PID_KI_R, &v) == ARLO_CFG_OK) {
        p.ki_r = v;
    }
    if (arlo_config_get(&g_cfg, ARLO_CFG_PID_KD_R, &v) == ARLO_CFG_OK) {
        p.kd_r = v;
    }
    arlo_pid_set_params(&pid, &p);
    if (arlo_config_get(&g_cfg, ARLO_CFG_LIM_V_MAX, &v) == ARLO_CFG_OK) {
        lm.v_max = v;
    }
    if (arlo_config_get(&g_cfg, ARLO_CFG_LIM_W_MAX, &v) == ARLO_CFG_OK) {
        lm.w_max = v;
    }
    if (arlo_config_get(&g_cfg, ARLO_CFG_LIM_ACCEL, &v) == ARLO_CFG_OK) {
        lm.accel = v;
    }
    if (arlo_config_get(&g_cfg, ARLO_CFG_LIM_ACCEL_W, &v) == ARLO_CFG_OK) {
        lm.accel_w = v;
    }
    arlo_pid_set_limits(&pid, &lm);
}

/* True for the key families with a live consumer in the sim (pid 0x01xx,
 * lim 0x03xx); other families persist in the store only. */
static int is_live_applied_key(uint16_t key) {
    uint16_t family = key & 0xFF00U;
    return family == 0x0100U || family == 0x0300U;
}

/* Map an arlo_cfg_result rejection onto the §5.3 NACK code. */
static uint8_t cfg_nack_code(arlo_cfg_result r) {
    return r == ARLO_CFG_RATE_LIMIT ? ARLO_NACK_RATE_LIMIT : ARLO_NACK_BAD_PAYLOAD;
}

/* Config-class (0x4x) dispatch (protocol §4/§7). The session has already
 * gated HELLO, occupied the single pending slot, and returned UNHANDLED,
 * so this dispatcher owes exactly one ACK/NACK in arrival order.
 *  - CFG_SAVE: magic-gated (§4), then the config-blob commit through the
 *    blob core (nvram §4): validate → A/B ping-pong → read-back verify.
 *    OK → ACK (durably persisted, host budget 500 ms, §3.2 v0.1); REJECT
 *    → NACK(BAD_PAYLOAD) with NVRAM untouched; NVM_ERROR → NACK(NVM_ERROR)
 *    with the fault latched and the old copy authoritative; a re-entrant
 *    retry mid-save (T10, §10) → NACK(BUSY). The modectl nvm_error mirror
 *    is refreshed on every commit outcome, so a good save re-opens the
 *    PID/RAW gate without a reboot (T11 symmetry with the CAL path).
 *  - CFG_LOAD: magic-gated, then arlo_nvm_cfg_load over the live store
 *    (nvram §10): VALID reloads the persisted image (ACK), FACTORY loads
 *    the ROM defaults (ACK), INVALID NACKs(NVM_ERROR) with the running
 *    config untouched. The pid/lim groups apply live after a load. */
static void handle_config_frame(const arlo_frame_t *frame) {
    switch (frame->msg_id) {
    case ARLO_MSG_CFG_SET: {
        arlo_cfg_set_fields_t f;
        arlo_cfg_result r;
        if (arlo_cfg_set_decode(frame->body, frame->body_len, &f) != ARLO_OK) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        r = arlo_config_set(&g_cfg, f.key, f.value);
        if (r != ARLO_CFG_OK) {
            /* Atomic reject: the live value is untouched (config.h). */
            emit_nack(frame->msg_id, frame->seq, cfg_nack_code(r));
            return;
        }
        if (is_live_applied_key(f.key)) {
            apply_config_to_pid();
        }
        emit_ack(frame->msg_id, frame->seq);
        return;
    }
    case ARLO_MSG_CFG_GET: {
        arlo_cfg_get_fields_t f;
        if (arlo_cfg_get_decode(frame->body, frame->body_len, &f) != ARLO_OK) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        if (f.key == ARLO_CFG_SNAPSHOT_KEY) {
            /* Full snapshot (§4): one CFG_SNAPSHOT per key, terminated
             * by a frame with key = 0xFFFF, then the ACK. */
            size_t i;
            for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
                emit_cfg_snapshot(arlo_config_keys[i].key, g_cfg.values[i]);
            }
            emit_cfg_snapshot(ARLO_CFG_SNAPSHOT_KEY, 0.0f);
            emit_ack(frame->msg_id, frame->seq);
            return;
        }
        {
            float value;
            if (arlo_config_get(&g_cfg, f.key, &value) != ARLO_CFG_OK) {
                emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
                return;
            }
            emit_cfg_snapshot(f.key, value);
            emit_ack(frame->msg_id, frame->seq);
        }
        return;
    }
    case ARLO_MSG_CFG_CLEAR: {
        arlo_cfg_clear_fields_t f;
        if (arlo_cfg_clear_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_CFG_CLEAR_MAGIC) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        arlo_config_reset(&g_cfg);
        apply_config_to_pid();
        emit_ack(frame->msg_id, frame->seq);
        return;
    }
    case ARLO_MSG_CFG_SAVE: {
        arlo_cfg_save_fields_t f;
        if (arlo_cfg_save_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_CFG_SAVE_MAGIC) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        /* Sanctioned blocker window (safety-v0 §4): suspend the loop-overrun
         * detector around the synchronous commit (same reasoning as the
         * CAL_WRITE_TABLE site); resume immediately after the call so no
         * result path can leak the suspended state. */
        arlo_safety_set_suspend(&safety, 1U);
        arlo_nvm_commit_result_t rc = arlo_nvm_commit_config(&g_nvm_core, &g_cfg);
        arlo_safety_set_suspend(&safety, 0U);
        if (rc == ARLO_NVM_COMMIT_OK) {
            nvm_mirror_modectl_fault(); /* a good save clears the config fault */
            emit_ack(frame->msg_id, frame->seq);
        } else if (rc == ARLO_NVM_COMMIT_BUSY) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BUSY);
        } else if (rc == ARLO_NVM_COMMIT_NVM_ERROR) {
            nvm_mirror_modectl_fault(); /* §5.2 gate closes on the new fault */
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_NVM_ERROR);
        } else {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
        }
        return;
    }
    case ARLO_MSG_CFG_LOAD: {
        arlo_cfg_load_fields_t f;
        if (arlo_cfg_load_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_CFG_LOAD_MAGIC) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        if (arlo_nvm_cfg_load(&g_nvm_core, &g_cfg) == ARLO_NVM_LOAD_NVM_ERROR) {
            /* INVALID blob: running config untouched (nvram §10, T12). */
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_NVM_ERROR);
            return;
        }
        apply_config_to_pid(); /* VALID reload or FACTORY defaults apply live */
        emit_ack(frame->msg_id, frame->seq);
        return;
    }
    default:
        /* No 0x4-class message is left unclaimed. */
        fprintf(stderr, "arlobot_sim: no dispatcher yet; dropping msg 0x%02x seq %u\n",
                frame->msg_id, (unsigned)frame->seq);
        return;
    }
}

/* System-class dispatcher (protocol §4, ADR-0033): RESET (0x08) and
 * NVM_ERASE (0x09). The session has already applied the pre-HELLO
 * (NOT_READY) and controlling-client (BUSY) gates and classifies both as
 * ACKED (§3.4), so a frame that reaches here gets exactly one response:
 * NACK(BAD_PAYLOAD) on a magic mismatch (no effect), or ACK then the
 * act. Deferral is structural (ADR-0034): a frame arriving mid-commit is
 * dispatched only when the blocking commit returns, in arrival order —
 * these handlers carry no deferral logic, and NACK(BUSY) is never
 * emitted here. The ACK must be fully drained before the act (C21): the
 * sim's TX is buffered, so tx_flush is the UART-drain analogue — a
 * reboot that skipped it would discard the just-ACKed reply. */
static void handle_system_frame(const arlo_frame_t *frame) {
    if (frame->msg_id == ARLO_MSG_RESET) {
        arlo_reset_fields_t f;
        if (arlo_reset_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_RESET_MAGIC) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        emit_ack(frame->msg_id, frame->seq);
        (void)tx_flush(&sim);
        sim_command_reboot(0U); /* clean boot: §5 RESET-only latch clear */
        return;
    }
    /* NVM_ERASE (0x09): ACK → force IDLE → erase both regions → reboot
     * either way (ADR-0033). An erase failure is never NACK(NVM_ERROR) —
     * the ACK is already on the wire — it latches taxonomy code 6 at the
     * boot after the reboot (nvram §4, T18). */
    {
        arlo_nvm_erase_fields_t f;
        if (arlo_nvm_erase_decode(frame->body, frame->body_len, &f) != ARLO_OK ||
            f.magic != ARLO_NVM_ERASE_MAGIC) {
            emit_nack(frame->msg_id, frame->seq, ARLO_NACK_BAD_PAYLOAD);
            return;
        }
        emit_ack(frame->msg_id, frame->seq);
        (void)tx_flush(&sim);
        arlo_modectl_force_idle(&modectl); /* motors safe before the blocker */
        /* Sanctioned blocker window (safety-v0 §4): same suspend
         * discipline as the commit sites — resume before any result
         * path. The erase feeds the WDT per row (ADR-0031); an unfed
         * erase still reboots, with the WDT cause outranking the command
         * cause (sim_command_reboot). */
        arlo_safety_set_suspend(&safety, 1U);
        bool ok = arlo_nvm_erase_all(&g_nvm_core);
        arlo_safety_set_suspend(&safety, 0U);
        sim_command_reboot(ok ? 0U : ARLO_FAULT_NVM_ERASE_FAILED);
    }
}

/* Framing sink: hand each validated frame to the session. UNHANDLED means
 * a known command the session leaves to this dispatcher; unclaimed frames
 * are dropped with a note so the link keeps flowing. RAW_MOTOR and PING
 * are the exceptions: the session consumes both (liveness accounting /
 * PONG, returns HANDLED) but modectl still owns the RAW watchdog
 * (§3.2: a valid PING feeds it alongside RAW_MOTOR; modectl re-validates
 * the PING body itself), so the sink routes both whenever the session
 * accepted the frame (READY; single-client, so the controlling-client
 * check is implicit). Pre-HELLO RAW_MOTOR is NACK'd by the session and
 * must not feed the watchdog.
 * Routing order for frames the session leaves UNHANDLED: FAULT_GET → the
 * FAULT push; config-class (0x4x) → handle_config_frame (protocol §4/§7
 * — that dispatcher owns the per-command CFG_* contract); calibration-
 * class (0x3x) → handle_cal_frame (protocol §6); system-class RESET /
 * NVM_ERASE → handle_system_frame (protocol §4); everything else → the
 * modectl command routing below.
 */
static void framing_frame_sink(void *user, const arlo_frame_t *frame) {
    sim_state_t *s = user;
    int raw_for_modectl = s->session.state == ARLO_SESSION_READY &&
                          (frame->msg_id == ARLO_MSG_RAW_MOTOR || frame->msg_id == ARLO_MSG_PING);
    arlo_session_result_t r =
        arlo_session_handle(&s->session, frame->msg_id, frame->seq, frame->body, frame->body_len);
    if (r == ARLO_SESSION_UNHANDLED || raw_for_modectl) {
        /* FAULT_GET (0x51): answered by the FAULT frame itself
         * (protocol §5.1 v0.2) — never ACKed, so the reply is the whole
         * response. */
        if (frame->msg_id == ARLO_MSG_FAULT_GET) {
            push_fault_frame();
            return;
        }
        /* Config-class (0x4x) commands are answered by the config
         * dispatcher before the modectl routing. */
        if ((frame->msg_id & 0xF0U) == 0x40U) {
            handle_config_frame(frame);
            return;
        }
        /* Calibration-class (0x3) commands are answered by the CAL
         * dispatcher before the modectl routing (protocol §6):
         * CAL_GET_TABLE / CAL_WRITE_TABLE / CAL_CLEAR. */
        if (frame->msg_id == ARLO_MSG_CAL_GET_TABLE || frame->msg_id == ARLO_MSG_CAL_WRITE_TABLE ||
            frame->msg_id == ARLO_MSG_CAL_CLEAR) {
            handle_cal_frame(frame);
            return;
        }
        /* System-class RESET / NVM_ERASE (0x08/0x09) are answered by the
         * system dispatcher before the modectl routing (protocol §4,
         * ADR-0033/0034). */
        if (frame->msg_id == ARLO_MSG_RESET || frame->msg_id == ARLO_MSG_NVM_ERASE) {
            handle_system_frame(frame);
            return;
        }
        /* Control-class (0x1) commands go through the mode gate; modectl
         * emits the single ACK/NACK through the shared tx sink. The §7
         * CMD_VEL non-finite guard lives in modectl: a NaN/inf payload is
         * NACK(BAD_PAYLOAD) there before the mode gate, the stored
         * command is untouched, cmd_age_ms is NOT refreshed (a
         * NaN-flooding host still times out at 2 s), and the dispatcher
         * counts only those rejects here (safety-v0 §7 C22: a
         * malformed-body BAD_PAYLOAD never bumps cmd_reject_count). */
        arlo_modectl_result_t mr =
            arlo_modectl_command(&modectl, frame->msg_id, frame->seq, frame->body, frame->body_len);
        if (mr == ARLO_MODECTL_REJECTED &&
            arlo_modectl_reject_reason(&modectl) == ARLO_MODECTL_REJECT_NONFINITE) {
            arlo_safety_cmd_reject(&safety);
        } else if (mr == ARLO_MODECTL_ACCEPTED && frame->msg_id == ARLO_MSG_CMD_VEL) {
            arlo_cmd_vel_fields_t cv;
            if (arlo_cmd_vel_decode(frame->body, frame->body_len, &cv) == ARLO_OK) {
                arlo_pid_set_target(&pid, cv.v_m_s, cv.w_rad_s);
            }
        } else if (mr == ARLO_MODECTL_NOT_CONTROL && frame->msg_id != ARLO_MSG_RAW_MOTOR &&
                   frame->msg_id != ARLO_MSG_PING) {
            /* PING is answered by the session (PONG) and modectl only
             * refreshes its RAW liveness stamp on it, so neither frame is
             * an unclaimed drop here (modectl.h). */
            fprintf(stderr, "arlobot_sim: no dispatcher yet; dropping msg 0x%02x seq %u\n",
                    frame->msg_id, (unsigned)frame->seq);
        }
    }
}

/* §2.2 repeated-HELLO handover hook: flush the framing reader's partial
 * frame (the integrator wrapper session.h expects). */
static void decoder_flush_hook(void *user) {
    arlo_framing_flush((arlo_framing_t *)user);
}

/* §2.2 repeated-HELLO handover hook: force IDLE (zero PWM, relay off)
 * through the mode controller — the same forced-IDLE path as the RAW
 * watchdog (§3.2, safety-v0 §4). */
static void handover_force_idle_hook(void *user) {
    arlo_modectl_force_idle((arlo_modectl_t *)user);
}

/* Emit one STATUS telemetry frame (protocol §5.1) through the shared tx
 * sink. The sim streams STATUS at a fixed 5 Hz while READY; the ODOM /
 * ENCODERS / SAMPLE streams are separately rate-gated by the telem.*
 * config keys (protocol §7, telem_due below). */
static void emit_status(uint32_t now) {
    arlo_status_fields_t st;
    uint8_t body[ARLO_STATUS_BODY_BYTES];
    uint8_t frame[ARLO_FRAME_MAX_PAYLOAD_BYTES + 3U];
    size_t blen = 0;
    size_t flen = 0;
    uint16_t flags = 0U;

    memset(&st, 0, sizeof st);
    if (modectl.estop_latched) {
        flags |= ARLO_STATUS_ESTOP_LATCHED;
    }
    if (modectl.cmd_timeout_active) {
        flags |= ARLO_STATUS_CMD_TIMEOUT_ACTIVE;
    }
    if (modectl.relay_on) {
        flags |= ARLO_STATUS_MOTOR_RELAY_ON;
    }
    if (modectl.mode == ARLO_MODE_PID) {
        flags |= ARLO_STATUS_PID_ENABLED;
    }
    if (safety.latched_mask != 0U) {
        flags |= ARLO_STATUS_FW_FAULT; /* bit9 (v0.2): any latched fault */
    }
    if (arlo_nvm_nvm_error(&g_nvm_core)) {
        flags |= ARLO_STATUS_NVM_ERROR; /* bit3 (nvram §10): blob-fault OR */
    }
    st.mode = modectl.mode;
    st.flags = flags;
    st.cmd_age_ms = modectl.pid_cmd_active ? (uint16_t)(now - modectl.pid_last_cmd_ms) : 0xFFFFU;
    st.v_cmd = pid.v_cmd;
    st.w_cmd = pid.w_cmd;
    st.v_meas = 0.5f * (meas_l + meas_r);
    st.w_meas = (meas_r - meas_l) / sim_pid_params.track_width;
    st.uptime_ms = uptime_ms;
    st.packet_number = ++status_pkt;
    st.resync_count = 0U;

    if (arlo_status_encode(&st, body, sizeof body, &blen) != ARLO_OK) {
        return;
    }
    if (arlo_frame_encode(frame, sizeof frame, &flen, ARLO_MSG_STATUS, 0U, body, blen) == ARLO_OK) {
        session_tx_sink(&sim, frame, flen);
    }
}

/* Telemetry rate gate (protocol §4): a telem.* rate of hz frames/s fed by
 * the 50 Hz tick emits when the rate accumulator crosses one tick's
 * budget (hz <= 0 = off; hz above the tick rate emits every tick). */
static int telem_due(float *acc, float hz) {
    if (hz <= 0.0f) {
        return 0;
    }
    *acc += hz;
    if (*acc >= (float)(1000U / SIM_TICK_MS)) {
        *acc = 0.0f;
        return 1;
    }
    return 0;
}

/* Round-half-away float -> i32 (the ENCODERS cps fields are integers). */
static int32_t cps_round(float cps) {
    return (int32_t)(cps >= 0.0f ? cps + 0.5f : cps - 0.5f);
}

/* Emit one ENCODERS telemetry frame (protocol §4 0x22): the plant's
 * running quadrature counts + post-floor measured cps. */
static void emit_encoders(void) {
    arlo_encoders_fields_t f;
    uint8_t body[ARLO_ENCODERS_BODY_BYTES];
    size_t n = 0;
    f.enc_l = enc_l;
    f.enc_r = enc_r;
    f.cps_l = cps_round(plant.left.cps_meas);
    f.cps_r = cps_round(plant.right.cps_meas);
    f.t_ms = uptime_ms;
    if (arlo_encoders_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit_reply(ARLO_MSG_ENCODERS, body, n);
    }
}

/* Clamp an integer to the i16 SAMPLE field domain (defensive: the fields
 * are physically bounded — ±500 µs PWM, a few thousand cps — but config
 * is f32 and the encoder must not silently truncate). */
static int16_t i16_clamp(int32_t v) {
    if (v > 32767) {
        return 32767;
    }
    if (v < -32768) {
        return -32768;
    }
    return (int16_t)v;
}

/* Emit one SAMPLE telemetry frame (protocol §4 0x23): the PWM actually
 * applied this tick, the post-floor measured cps, and the PID wheel
 * setpoints converted to cps (zero outside closed-loop PID). This is the
 * high-rate stream the tuning capture consumes; the 20 ms tick caps
 * the effective rate at 50 Hz even when telem.sample_hz asks for more
 * (telem_due emits every tick above the tick rate). */
static void emit_sample(int pwm_l_us, int pwm_r_us) {
    arlo_sample_fields_t f;
    uint8_t body[ARLO_SAMPLE_BODY_BYTES];
    size_t n = 0;
    /* m/s -> cps through the same 2*pi/cpr wheel mapping as the plant. */
    float const mps_to_cps = sim_plant_params.cpr / (SIM_TWO_PI * sim_plant_params.wheel_radius_m);
    f.t_ms = uptime_ms;
    f.pwm_l_us = i16_clamp(pwm_l_us);
    f.pwm_r_us = i16_clamp(pwm_r_us);
    f.cps_l = i16_clamp(cps_round(plant.left.cps_meas));
    f.cps_r = i16_clamp(cps_round(plant.right.cps_meas));
    if (modectl.relay_on && modectl.mode == ARLO_MODE_PID) {
        f.tgt_cps_l = i16_clamp(cps_round(pid.left.setpoint * mps_to_cps));
        f.tgt_cps_r = i16_clamp(cps_round(pid.right.setpoint * mps_to_cps));
    } else {
        f.tgt_cps_l = 0;
        f.tgt_cps_r = 0;
    }
    if (arlo_sample_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit_reply(ARLO_MSG_SAMPLE, body, n);
    }
}

/* Emit one ODOM telemetry frame (protocol §4 0x21): the session
 * integrator's pose + instantaneous v/w + the plant's counts. */
static void emit_odom(void) {
    arlo_odom_fields_t f;
    uint8_t body[ARLO_ODOM_BODY_BYTES];
    size_t n = 0;
    f.x = sim.session.odom.x;
    f.y = sim.session.odom.y;
    f.theta = sim.session.odom.theta;
    f.v = sim.session.odom.v;
    f.w = sim.session.odom.w;
    f.enc_l = enc_l;
    f.enc_r = enc_r;
    f.t_ms = uptime_ms;
    if (arlo_odom_encode(&f, body, sizeof body, &n) == ARLO_OK) {
        emit_reply(ARLO_MSG_ODOM, body, n);
    }
}

/* PID mode-exit hook (pid.h: the integrator resets the pipeline on exit;
 * covers timeout auto-exit, ESTOP, and manual SET_MODE). */
static void mode_exit_hook(void *user, uint8_t mode) {
    (void)user;
    if (mode == ARLO_MODE_PID) {
        arlo_pid_reset(&pid);
    }
}

/* The 20 ms control tick (repo-plan §7): modectl watchdogs (RAW 200 ms,
 * CMD_VEL 2 s + ramp seam), the PID/limiter update, the plant step
 * (applied PWM -> lag -> meas_* + enc_*), the session odometer,
 * the WDT feed, 5 Hz STATUS telemetry, and the telem-key-gated ODOM /
 * ENCODERS / SAMPLE streams (protocol §4: telem.odom_hz / telem.enc_hz /
 * telem.sample_hz, 0 = off).
 * The plant's PWM source follows the mode: PID wheel outputs in PID, the
 * RAW outputs in RAW, zero otherwise; the relay and the settle hold gate
 * both (safety-v0 §3). */
static void control_tick(void) {
    uint32_t now = now_ms();
    int pwm_l = 0;
    int pwm_r = 0;
    float telem_hz;

    arlo_modectl_tick(&modectl, now);
    arlo_safety_tick(&safety, now); /* §4 loop-health feed (wall clock) */
    arlo_pid_update(&pid, meas_l, meas_r);
    if (modectl.relay_on && !modectl.settle_hold) {
        if (modectl.mode == ARLO_MODE_PID) {
            pwm_l = (int)pid.left.out_us;
            pwm_r = (int)pid.right.out_us;
        } else if (modectl.mode == ARLO_MODE_RAW) {
            pwm_l = (int)modectl.pwm_l_us;
            pwm_r = (int)modectl.pwm_r_us;
        }
    }
    arlo_sim_plant_step(&plant, pwm_l, pwm_r);
#ifdef ARLO_FAULT_INJECTION
    /* Seeded plant stall (cal-capture §10 fault case): forces the
     * stalled wheel to a dead stop before its enc/meas are read below.
     * No-op unless ARLO_SIM_STALL_SEED armed it; compiled out by default. */
    arlo_faultinj_plant_hook(&plant, uptime_ms);
    /* Encoder-spike injection (safety-v0 §6): env-armed one-shot
     * +1000-count jump on the left plant encoder (substituted-spike /
     * encoder_implausible smoke models, S9/S10). The monitor sanitizes the
     * inflated delta below. No-op unless ARLO_SIM_ENC_SPIKE_AFTER_MS armed
     * it; compiled out by default. */
    arlo_faultinj_enc_hook(&plant, uptime_ms);
    /* Loop-timing injection (safety-v0 §4): env-armed one-shot
     * superloop block (near-miss / loop_overrun smoke models, S3/S4). The
     * block inflates the next tick's arlo_safety_tick gap. No-op unless
     * ARLO_SIM_LOOP_BLOCK_AFTER_MS armed it; compiled out by default. */
    arlo_faultinj_loop_hook();
#endif
    enc_l = plant.left.enc;
    enc_r = plant.right.enc;
    /* Encoder path (safety-v0 §6): the plant's per-tick count deltas
     * (wrap-safe two's-complement rule) go through the monitor's sanity
     * check, and the returned cps — the substituted previous rate on an
     * implausible sample — feeds the PID feedback and the odometer. With
     * plausible samples the cps is exactly delta*1000/tick, so the
     * odometer's virtual counts track the plant counts bit-exactly. */
    {
        int32_t dl = (int32_t)((uint32_t)enc_l - (uint32_t)prev_enc_l);
        int32_t dr = (int32_t)((uint32_t)enc_r - (uint32_t)prev_enc_r);
        int32_t cps_l;
        int32_t cps_r;
        int32_t nl;
        int32_t nr;
        prev_enc_l = enc_l;
        prev_enc_r = enc_r;
        cps_l = arlo_safety_enc_sample(&safety, ARLO_SAFETY_WHEEL_LEFT, dl, SIM_TICK_MS);
        cps_r = arlo_safety_enc_sample(&safety, ARLO_SAFETY_WHEEL_RIGHT, dr, SIM_TICK_MS);
        meas_l = (float)cps_l * SIM_TWO_PI / sim_plant_params.cpr * sim_plant_params.wheel_radius_m;
        meas_r = (float)cps_r * SIM_TWO_PI / sim_plant_params.cpr * sim_plant_params.wheel_radius_m;
        odom_acc_l += (float)cps_l * (float)SIM_TICK_MS / 1000.0f;
        odom_acc_r += (float)cps_r * (float)SIM_TICK_MS / 1000.0f;
        nl = (int32_t)odom_acc_l; /* trunc toward zero, as the plant does */
        nr = (int32_t)odom_acc_r;
        odom_acc_l -= (float)nl;
        odom_acc_r -= (float)nr;
        virt_enc_l += nl;
        virt_enc_r += nr;
    }
    arlo_odom_update(&sim.session.odom, virt_enc_l, virt_enc_r);
    /* Event-driven FAULT push (protocol §5.1 v0.2): exactly one frame per
     * mask change (set or clear), never ACKed, no periodic stream. A newly
     * latched fault also mirrors into modectl (force IDLE + block PID/RAW
     * entry with NACK(FW_FAULT), safety-v0 §5). */
    if (arlo_safety_take_mask_changed(&safety)) {
        push_fault_frame();
    }
    if (safety.latched_mask != 0U && !modectl.fw_fault) {
        arlo_modectl_set_fw_fault(&modectl, 1U);
        arlo_modectl_force_idle(&modectl);
    }
    wdt_feed();
    uptime_ms += SIM_TICK_MS;
    if (++tick_div >= SIM_STATUS_TICK_DIV) {
        tick_div = 0;
        if (sim.session.state == ARLO_SESSION_READY) {
            emit_status(now);
        }
    }
    if (sim.session.state == ARLO_SESSION_READY) {
        if (arlo_config_get(&g_cfg, ARLO_CFG_TELEM_ODOM_HZ, &telem_hz) == ARLO_CFG_OK &&
            telem_due(&telem_odom_acc, telem_hz)) {
            emit_odom();
        }
        if (arlo_config_get(&g_cfg, ARLO_CFG_TELEM_ENC_HZ, &telem_hz) == ARLO_CFG_OK &&
            telem_due(&telem_enc_acc, telem_hz)) {
            emit_encoders();
        }
        if (arlo_config_get(&g_cfg, ARLO_CFG_TELEM_SAMPLE_HZ, &telem_hz) == ARLO_CFG_OK &&
            telem_due(&telem_sample_acc, telem_hz)) {
            emit_sample(pwm_l, pwm_r);
        }
    }
}

/* WDT expiry (safety-v0 §3, S5): latched here; the boot-table re-init and
 * the wdt_reset report run on the main thread at the next loop check —
 * the sim cannot report from a hung loop any more than hardware can, and
 * the report belongs to the post-reset boot (§3). */
static void wdt_expiry_hook(void *user) {
    (void)user;
    g_wdt_expired = 1;
}

/* Test-only superloop hang (S5 injection, safety-v0 §9): blocks the loop
 * without feeding the watchdog — the full-hang model. The WDT monitor
 * thread keeps running, so it expires during the hang. */
static void sim_hang(uint32_t ms) {
    struct timespec ts = {(time_t)(ms / 1000U), (long)(ms % 1000U) * 1000000L};
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

/* Re-init the core to the boot-state table (safety-v0 §3): IDLE mode,
 * motors off, PID cleared, session back to UNSYNC — then drop the client
 * (a reset severs the link; the host must reconnect and HELLO).
 * boot_code selects the boot cause: 0 = clean command boot (RESET /
 * NVM_ERASE, protocol §4) — the §5 RESET-only recovery runs, so every
 * latch clears and nothing is reported on the wire; any other taxonomy
 * code (ARLO_FAULT_WDT_RESET, ARLO_FAULT_NVM_ERASE_FAILED) latches
 * active+latched at boot, sets STATUS bit9, and blocks mode entry via
 * modectl's fw_fault mirror, with one FAULT frame pushed before the
 * link is severed (§3). */
static void sim_boot_reset(unsigned boot_code) {
    fprintf(stderr, "arlobot_sim: simulated reset to boot state (boot cause %u)\n", boot_code);
    arlo_modectl_init(&modectl, session_tx_sink, &sim);
    arlo_modectl_set_mode_hooks(&modectl, NULL, NULL, mode_exit_hook, NULL);
    arlo_modectl_set_ramp_to_zero(&modectl, arlo_pid_modectl_ramp_fn, &pid);
    arlo_modectl_tick(&modectl, now_ms()); /* re-prime the clock origin */
    arlo_pid_init(&pid, &sim_pid_params, &sim_pid_limits);
    arlo_config_init(&g_cfg); /* boot table: ROM defaults (§7) */
    /* A reset re-reads the medium exactly like a cold boot (§5): RAM cal
     * image, persisted config, and the nvm_error gate all re-derive from
     * the blobs (caps bit1 stays the process-boot value — §10 defines it
     * per boot, and the session identity is fixed at init). */
    nvm_boot_sync();
    (void)arlo_nvm_cfg_load(&g_nvm_core, &g_cfg);
    arlo_session_init(&sim.session, &g_session_id, session_tx_sink, &sim);
    arlo_session_set_handover_hooks(&sim.session, decoder_flush_hook, &sim.reader,
                                    handover_force_idle_hook, &modectl);
    /* Plant + telemetry state back to the boot standstill (§3). */
    arlo_sim_plant_init(&plant, &sim_plant_params);
    meas_l = 0.0f;
    meas_r = 0.0f;
    enc_l = 0;
    enc_r = 0;
    prev_enc_l = 0;
    prev_enc_r = 0;
    virt_enc_l = 0;
    virt_enc_r = 0;
    odom_acc_l = 0.0f;
    odom_acc_r = 0.0f;
    telem_odom_acc = 0.0f;
    telem_enc_acc = 0.0f;
    telem_sample_acc = 0.0f;
    uptime_ms = 0U;

    /* Fresh boot: clean latches + counters, then the boot-cause handling
     * (§2/§5) mirrored into modectl so a fault-booted sim stays
     * IDLE-blocked. A clean command boot instead runs the §5 recovery
     * primitive — the RESET-only latch clear (safety.h): init models the
     * .bss wipe of a real reset, arlo_safety_reset is the contract the
     * RESET command itself carries. */
    arlo_safety_init(&safety);
    if (boot_code != 0U) {
        arlo_safety_boot_latch(&safety, boot_code);
        arlo_modectl_set_fw_fault(&modectl, 1U);
    } else {
        arlo_safety_reset(&safety);
    }
    nvm_mirror_modectl_fault(); /* re-derived blob gate after the reset */
    if (sim.client_fd >= 0 && boot_code != 0U) {
        push_fault_frame(); /* report on the wire before severing (§3) */
        (void)tx_flush(&sim);
    }
    (void)arlo_safety_take_mask_changed(&safety); /* reported above */
    drop_client(&sim, boot_code != 0U ? "wdt reset" : "command reboot");
}

/* Command reboot (protocol §4 RESET / NVM_ERASE, ADR-0033): the ACK is
 * already fully flushed (C21 TX-drain) when this runs; re-init to boot
 * state now. The sim passes the boot cause directly where the PSoC build
 * would carry it in a .noinit marker across the physical reset. A WDT
 * expiry that fired during a blocking erase outranks the command cause
 * (the watchdog really did fire): its flag is consumed here so the
 * superloop does not reboot twice, and wdt_start re-arms the monitor
 * (the expiry thread exits after firing, wdt.h). */
static void sim_command_reboot(unsigned boot_code) {
    if (g_wdt_expired) {
        g_wdt_expired = 0;
        boot_code = ARLO_FAULT_WDT_RESET;
    }
    sim_boot_reset(boot_code);
    if (wdt_start(SIM_WDT_TIMEOUT_MS, wdt_expiry_hook, NULL) != 0) {
        fprintf(stderr, "arlobot_sim: cannot re-arm WDT after command reboot (%s); exiting\n",
                strerror(errno));
        exit(1);
    }
}

/* Drain the TX buffer to the client. Returns 0 on success, -1 if the
 * client must be dropped. */
static int tx_flush(sim_state_t *s) {
    if (s->tx_len == 0U) {
        return 0;
    }
    if (s->client_fd < 0) {
        /* No client to write to: drop the buffer silently. Frames can
         * still land here from the tick that ran between a disconnect
         * and the session returning to UNSYNC — that is expected
         * housekeeping, not a link error. */
        s->tx_len = 0U;
        return 0;
    }
    if (link_tcp_write_all(s->client_fd, s->tx, s->tx_len) != 0) {
        int saved = errno; /* capture before fprintf: stdio may clobber errno */
        fprintf(stderr, "arlobot_sim: tx write failed (%s); dropping %zu buffered byte(s)\n",
                strerror(saved), s->tx_len);
        s->tx_len = 0U;
        return -1;
    }
    s->tx_len = 0U;
    return 0;
}

/* Close the current client and reset per-client link state. The session
 * returns to UNSYNC: the link is gone, so the tick must
 * stop generating STATUS/telemetry frames for a ghost client, and a
 * newcomer must HELLO again (§2). Odometer and plant state deliberately
 * persist across a reconnect — a link drop is not a reboot. */
static void drop_client(sim_state_t *s, const char *why) {
    if (s->client_fd >= 0) {
        fprintf(stderr, "arlobot_sim: client disconnected (%s)\n", why);
        link_tcp_close(s->client_fd);
        s->client_fd = -1;
    }
    s->session.state = ARLO_SESSION_UNSYNC;
    s->session.pending_valid = 0U;
    s->tx_len = 0U;
    arlo_framing_flush(&s->reader);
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
    uint8_t rx[SIM_RX_MAX];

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
                        "(ARLO_SIM_STALL_START_MS wants 0..10000, "
                        "ARLO_SIM_STALL_DURATION_MS wants 0..5000)\n");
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
        /* Boot the blob core over the activated adapter (§5): the RAM
         * images, caps bit1, STATUS bit3 and the modectl gate all derive
         * from this boot (§10). */
        nvm_boot_sync();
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

    memset(&g_session_id, 0, sizeof g_session_id);
    g_session_id.board_id = SIM_BOARD_ID;
    g_session_id.fw_major = SIM_FW_MAJOR;
    g_session_id.fw_minor = SIM_FW_MINOR;
    g_session_id.fw_patch = SIM_FW_PATCH;
    g_session_id.caps =
        SIM_CAPS |
        (arlo_nvm_cal_tables_present(&g_nvm_core) ? (uint16_t)ARLO_CAP_CAL_TABLES_PRESENT : 0U);
    g_session_id.max_sample_hz = SIM_MAX_SAMPLE_HZ;
    memcpy(g_session_id.git_hash, "sim", 4); /* fixed sim stamp (no firmware build metadata) */
    g_session_id.build_date = 0U;

    memset(&sim, 0, sizeof sim);
    sim.client_fd = -1;
    arlo_framing_init(&sim.reader, framing_frame_sink, &sim);
    arlo_session_init(&sim.session, &g_session_id, session_tx_sink, &sim);
    arlo_session_set_handover_hooks(&sim.session, decoder_flush_hook, &sim.reader,
                                    handover_force_idle_hook, &modectl);

    /* Control pipeline: mode FSM + watchdogs, PID + accel limiter
     * with the modectl ramp seam bound to the real limiter, nominal
     * kinematics, and the WDT monitor. */
    arlo_modectl_init(&modectl, session_tx_sink, &sim);
    arlo_modectl_set_mode_hooks(&modectl, NULL, NULL, mode_exit_hook, NULL);
    arlo_modectl_set_ramp_to_zero(&modectl, arlo_pid_modectl_ramp_fn, &pid);
    /* Prime the modectl tick clock: the sim's monotonic clock is not 0 at
     * boot, and a command handled before the first tick would otherwise
     * stamp its watchdogs against last_tick_ms == 0 and expire instantly. */
    arlo_modectl_tick(&modectl, now_ms());
    arlo_pid_init(&pid, &sim_pid_params, &sim_pid_limits);
    arlo_config_init(&g_cfg); /* boot table: ROM defaults (§7) */
    /* Persisted config wins over the ROM defaults when a VALID blob was
     * found at boot (§10 CFG_LOAD semantics, applied at boot); FACTORY/
     * INVALID leave the defaults in place. */
    (void)arlo_nvm_cfg_load(&g_nvm_core, &g_cfg);
    nvm_mirror_modectl_fault(); /* §5.2 gate: blob fault blocks PID/RAW entry */
    arlo_odom_init(&sim.session.odom, &sim_odom_params);
    arlo_sim_plant_init(&plant, &sim_plant_params); /* boot standstill */
    arlo_safety_init(&safety);                      /* clean monitor at process boot */
#ifdef ARLO_FAULT_INJECTION
    /* Boot-fault marker (safety-v0 §2 case S6): the fi build models
     * the .noinit hard-fault marker — latch the boot fault before the loop
     * starts (mirroring the WDT boot path), mirror it into modectl so the
     * sim boots IDLE-blocked, and consume the mask-changed flag so the tick
     * loop stays quiet; the FAULT frame is pushed once when a client
     * connects (there is no link at boot to report on). */
    {
        unsigned boot_code = arlo_faultinj_boot_fault_code();
        if (boot_code != 0U) {
            arlo_safety_boot_latch(&safety, boot_code);
            arlo_modectl_set_fw_fault(&modectl, 1U);
            (void)arlo_safety_take_mask_changed(&safety); /* reported on connect */
            g_boot_fault_push_pending = 1;
        }
    }
#endif
    if (wdt_start(SIM_WDT_TIMEOUT_MS, wdt_expiry_hook, NULL) != 0) {
        fprintf(stderr, "arlobot_sim: error: cannot start WDT monitor (%s)\n", strerror(errno));
        link_tcp_close(listen_fd);
        nvm_file_close(&g_nvm);
        return 1;
    }

    uint32_t next_tick_ms = now_ms() + SIM_TICK_MS;

    for (;;) {
        struct pollfd fds[2];
        nfds_t nfds = 1;
        int rc;
        int32_t until;

        if (g_wdt_expired) {
            /* Simulated WDT reset (safety-v0 §3): re-init to the boot
             * table, report wdt_reset, drop the link — then keep running
             * as the "rebooted" firmware. wdt_start re-arms the monitor
             * and clears its latch (wdt.h). */
            sim_boot_reset(ARLO_FAULT_WDT_RESET);
            g_wdt_expired = 0;
            if (wdt_start(SIM_WDT_TIMEOUT_MS, wdt_expiry_hook, NULL) != 0) {
                fprintf(stderr, "arlobot_sim: cannot re-arm WDT after reset (%s); exiting\n",
                        strerror(errno));
                break;
            }
            next_tick_ms = now_ms() + SIM_TICK_MS;
            continue;
        }

        if (g_stall_after_ms != 0U && !g_stall_done && sim.client_fd >= 0 &&
            (int32_t)(now_ms() - g_stall_client_ms) >= (int32_t)g_stall_after_ms) {
            g_stall_done = 1;
            fprintf(stderr, "arlobot_sim: S5 injection — hanging the superloop for %u ms\n",
                    (unsigned)(SIM_WDT_TIMEOUT_MS * SIM_WDT_STALL_MULT));
            sim_hang(SIM_WDT_TIMEOUT_MS * SIM_WDT_STALL_MULT);
            next_tick_ms = now_ms() + SIM_TICK_MS; /* no burst catch-up after the hang */
            continue;
        }

        /* Poll only until the next control tick is due (50 Hz cadence). */
        until = (int32_t)(next_tick_ms - now_ms());
        if (until < 1) {
            until = 1;
        }
        if (until > SIM_POLL_TIMEOUT_MS) {
            until = SIM_POLL_TIMEOUT_MS;
        }

        fds[0].fd = listen_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        if (sim.client_fd >= 0) {
            fds[1].fd = sim.client_fd;
            fds[1].events = POLLIN;
            fds[1].revents = 0;
            nfds = 2;
        }
        rc = poll(fds, nfds, until);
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
                if (sim.client_fd >= 0) {
                    /* Single-client link: refuse the newcomer. */
                    link_tcp_close(incoming);
                } else {
                    sim.client_fd = incoming;
                    g_stall_client_ms = now_ms();
                    arlo_framing_flush(&sim.reader);
                    fprintf(stderr, "arlobot_sim: client connected\n");
#ifdef ARLO_FAULT_INJECTION
                    /* Boot-fault marker (case S6): report the boot-latched fault on the
                     * wire now that a link exists (the sim_boot_reset
                     * precedent: push + flush the report). */
                    if (g_boot_fault_push_pending) {
                        g_boot_fault_push_pending = 0;
                        push_fault_frame();
                        if (tx_flush(&sim) != 0) {
                            drop_client(&sim, "boot-fault tx error");
                        }
                    }
#endif
                }
            }
        }
        if (nfds == 2 && (fds[1].revents & POLLIN)) {
            ssize_t n = link_tcp_read(sim.client_fd, rx, sizeof rx);
            if (n > 0) {
                arlo_framing_feed(&sim.reader, rx, (size_t)n, now_ms());
                if (tx_flush(&sim) != 0) {
                    drop_client(&sim, "tx error");
                }
            } else if (n == 0) {
                drop_client(&sim, "peer closed");
            } else {
                drop_client(&sim, strerror(errno));
            }
        } else if (nfds == 2 && (fds[1].revents & (POLLERR | POLLHUP | POLLNVAL))) {
            drop_client(&sim, "socket event");
        }

        /* Control tick + tick-generated telemetry flush. */
        if ((int32_t)(now_ms() - next_tick_ms) >= 0) {
            control_tick();
            next_tick_ms += SIM_TICK_MS;
            if ((int32_t)(now_ms() - next_tick_ms) >= 0) {
                next_tick_ms = now_ms() + SIM_TICK_MS; /* fell behind: skip missed ticks */
            }
            if (tx_flush(&sim) != 0) {
                drop_client(&sim, "tick tx error");
            }
        }
    }

    wdt_stop();
    drop_client(&sim, "shutdown");
    link_tcp_close(listen_fd);
    nvm_file_close(&g_nvm);
    return 0;
}
