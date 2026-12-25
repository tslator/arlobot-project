/* link_tcp.h — sim link adapter: one TCP listener + single client over a
 * byte stream.
 *
 * Thin POSIX socket wrapper for the arlobot_sim superloop: bind/listen on
 * an IPv4 address, accept one client, read bytes, write bytes. No framing
 * lives here — the socket is a raw byte stream that main.c pumps through
 * the core framing reader (core/framing.h).
 *
 * Adapters may use libc/POSIX; the libm/no-libc rule applies to
 * arlobot_core only. All calls are synchronous on blocking sockets; the
 * superloop drives readiness with poll().
 */
#ifndef ARLOBOT_SIM_LINK_TCP_H
#define ARLOBOT_SIM_LINK_TCP_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Create a listening TCP socket bound to the dotted-quad IPv4 address
 * `host` on `port` (SO_REUSEADDR, backlog 4). `host` must be non-NULL
 * (it goes straight to inet_pton). Returns the fd, or -1 with errno set
 * (EINVAL when `host` is not a dotted-quad IPv4 string; otherwise the
 * socket/bind/listen error; caller reports it). */
int link_tcp_listen(const char *host, uint16_t port);

/* Accept one pending connection on listen_fd (call only when poll() says
 * it is readable). The accepted socket gets TCP_NODELAY (protocol §1.3:
 * Nagle + delayed-ACK would add ~40 ms to small replies). Returns the
 * client fd, or -1 with errno set. */
int link_tcp_accept(int listen_fd);

/* Read up to cap bytes from fd into buf (both non-NULL). Call only when
 * poll() reports readability; EINTR is retried internally. Returns the
 * byte count (>0), 0 on peer close, or -1 with errno set. */
ssize_t link_tcp_read(int fd, uint8_t *buf, size_t cap);

/* Write all len bytes to fd, looping over short writes (EINTR retried).
 * May block indefinitely if the peer stalls and its receive window fills:
 * no SO_SNDTIMEO is set, so this is caller-critical for the superloop TX
 * path. Returns 0 on success, -1 with errno set on failure or peer close
 * (a zero-length write is reported as EPIPE). */
int link_tcp_write_all(int fd, const uint8_t *data, size_t len);

/* Close a socket fd (idempotent for -1). */
void link_tcp_close(int fd);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_SIM_LINK_TCP_H */
