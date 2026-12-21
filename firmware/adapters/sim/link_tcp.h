/* link_tcp.h — sim link adapter: one TCP listener + single client over a
 * byte stream (bead arlobot-v71.1.1, S1-i; repo-plan-v0 §3.1 sim tree).
 *
 * Thin POSIX socket wrapper for the arlobot_sim superloop: bind/listen on
 * an IPv4 address, accept one client, read bytes, write bytes. No framing
 * lives here — the socket is a raw byte stream that main.c pumps through
 * the core framing reader (core/framing.h).
 *
 * Adapters may use libc/POSIX (repo-plan §3.1); the libm/no-libc rule
 * applies to arlobot_core only.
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
 * `host` on `port` (SO_REUSEADDR, backlog 4). Returns the fd, or -1 with
 * errno set (caller reports it). */
int link_tcp_listen(const char *host, uint16_t port);

/* Accept one pending connection on listen_fd (call only when poll() says
 * it is readable). Returns the client fd, or -1 with errno set. */
int link_tcp_accept(int listen_fd);

/* Read up to cap bytes from fd. Returns the byte count (>0), 0 on peer
 * close, or -1 with errno set. */
ssize_t link_tcp_read(int fd, uint8_t *buf, size_t cap);

/* Write all len bytes to fd, looping over short writes. Returns 0 on
 * success, -1 with errno set on failure or peer close. */
int link_tcp_write_all(int fd, const uint8_t *data, size_t len);

/* Close a socket fd (idempotent for -1). */
void link_tcp_close(int fd);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_SIM_LINK_TCP_H */
