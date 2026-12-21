/* main.c — arlobot_sim: the sim superloop twin (bead arlobot-v71.1.1,
 * S1-i; repo-plan-v0 §3.1 sim binary contract + §7 S1).
 *
 * CLI contract (§3.1):
 *   arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH
 * Both options are required; the --tcp value must be a dotted-quad IPv4
 * address plus a decimal port in [1, 65535]. Any violation prints a clear
 * message to stderr and exits nonzero. The nvm-file is opened through the
 * sim file-NVRAM adapter (nvm_file.h): missing file -> created 0x00-filled;
 * wrong size -> refuse start (nvram §9, bead arlobot-v71.1.2, S1-ii).
 *
 * Superloop (S1-i scope): bind a single-client TCP listener on --tcp, then
 * poll() {listener, client}: accept one client (a newcomer while a client
 * is connected is refused), pump client bytes through the core framing
 * reader (core/framing.h) into arlo_session dispatch (core/session.h), and
 * flush the session's framed replies back out the socket. The 20 ms
 * control tick arrives in S1-iii; until then this is the blocking-poll
 * skeleton. Unknown-to-the-session commands report UNHANDLED and are
 * dropped with a stderr note — the dispatcher lands later.
 *
 * Adapters may use libc/POSIX (repo-plan §3.1); arlobot_core's libm-free
 * discipline is untouched — this target links arlobot_core + pthread only.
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
#include "framing.h"
#include "link_tcp.h"
#include "nvm_file.h"
#include "session.h"

/* Fixed sim identity (§2 C1: board_id is the frozen sim constant; the
 * protocol major is 0 for the whole v0.x line, so a v0 host HELLOs
 * successfully). caps: SIM only (§4 arlo_cap_bit). */
#define SIM_BOARD_ID 0x51C70001u
#define SIM_FW_MAJOR 0U
#define SIM_FW_MINOR 0U
#define SIM_FW_PATCH 0U
#define SIM_CAPS ARLO_CAP_SIM
#define SIM_MAX_SAMPLE_HZ 100U

/* poll() tick: bounds the loop period so shutdown signals are noticed
 * promptly; not the 20 ms control tick (S1-iii). */
#define SIM_POLL_TIMEOUT_MS 100

/* RX read buffer and the pending-TX frame buffer. One encoded frame is at
 * most ARLO_FRAME_MAX_PAYLOAD_BYTES + 3 bytes (§1.1); 32 frames of TX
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

static void usage(FILE *out) {
    fprintf(out, "usage: arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH\n");
}

/* Monotonic millisecond clock for the framing reader's §1.3 byte-gap rule
 * (wrap-safe delta math lives in the reader). */
static uint32_t now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0U;
    }
    return (uint32_t)(((uint64_t)ts.tv_sec * 1000ULL) + (uint64_t)(ts.tv_nsec / 1000000L));
}

/* Strict dotted-quad IPv4 check: four decimal octets of 0–255, no leading
 * shorthand (no "1.2.3", no "0x" forms, no trailing junk). Hand-rolled
 * because inet_pton on some libc's accepts octets above 255. */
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
 * host, decimal port in [1, 65535], nothing else. On failure writes a
 * clear reason into `err` and returns 0. */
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

/* Framing sink: hand each validated frame to the session. UNHANDLED means
 * a known command the session leaves to the dispatcher (S1 later beads);
 * the skeleton drops it with a note so the link keeps flowing. */
static void framing_frame_sink(void *user, const arlo_frame_t *frame) {
    sim_state_t *s = user;
    arlo_session_result_t r =
        arlo_session_handle(&s->session, frame->msg_id, frame->seq, frame->body, frame->body_len);
    if (r == ARLO_SESSION_UNHANDLED) {
        fprintf(stderr, "arlobot_sim: no dispatcher yet; dropping msg 0x%02x seq %u\n",
                frame->msg_id, (unsigned)frame->seq);
    }
}

/* §2.2 repeated-HELLO handover hook: flush the framing reader's partial
 * frame (the integrator wrapper session.h expects). */
static void decoder_flush_hook(void *user) {
    arlo_framing_flush((arlo_framing_t *)user);
}

/* Drain the TX buffer to the client. Returns 0 on success, -1 if the
 * client must be dropped. */
static int tx_flush(sim_state_t *s) {
    if (s->tx_len == 0U) {
        return 0;
    }
    if (s->client_fd < 0 || link_tcp_write_all(s->client_fd, s->tx, s->tx_len) != 0) {
        fprintf(stderr, "arlobot_sim: tx write failed (%s); dropping %zu buffered byte(s)\n",
                strerror(errno), s->tx_len);
        s->tx_len = 0U;
        return -1;
    }
    s->tx_len = 0U;
    return 0;
}

/* Close the current client and reset per-client link state. */
static void drop_client(sim_state_t *s, const char *why) {
    if (s->client_fd >= 0) {
        fprintf(stderr, "arlobot_sim: client disconnected (%s)\n", why);
        link_tcp_close(s->client_fd);
        s->client_fd = -1;
    }
    arlo_framing_flush(&s->reader);
}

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

    arlo_session_init_t id;
    memset(&id, 0, sizeof id);
    id.board_id = SIM_BOARD_ID;
    id.fw_major = SIM_FW_MAJOR;
    id.fw_minor = SIM_FW_MINOR;
    id.fw_patch = SIM_FW_PATCH;
    id.caps = SIM_CAPS;
    id.max_sample_hz = SIM_MAX_SAMPLE_HZ;
    memcpy(id.git_hash, "sim", 4); /* build stamp placeholder; S1-iii+ */
    id.build_date = 0U;

    memset(&sim, 0, sizeof sim);
    sim.client_fd = -1;
    arlo_framing_init(&sim.reader, framing_frame_sink, &sim);
    arlo_session_init(&sim.session, &id, session_tx_sink, &sim);
    arlo_session_set_handover_hooks(&sim.session, decoder_flush_hook, &sim.reader, NULL, NULL);

    for (;;) {
        struct pollfd fds[2];
        nfds_t nfds = 1;
        int rc;

        fds[0].fd = listen_fd;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        if (sim.client_fd >= 0) {
            fds[1].fd = sim.client_fd;
            fds[1].events = POLLIN;
            fds[1].revents = 0;
            nfds = 2;
        }
        rc = poll(fds, nfds, SIM_POLL_TIMEOUT_MS);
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
                    /* Single-client link (S1-i): refuse the newcomer. */
                    link_tcp_close(incoming);
                } else {
                    sim.client_fd = incoming;
                    arlo_framing_flush(&sim.reader);
                    fprintf(stderr, "arlobot_sim: client connected\n");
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
    }

    drop_client(&sim, "shutdown");
    link_tcp_close(listen_fd);
    nvm_file_close(&g_nvm);
    return 0;
}
