# Control-interface boundaries — security review

**Label:** derived-guide (static review of the current tree; cites specs and
code, changes with them)
**Date:** 2026-12-31 (bead arlobot-4jd6.30)
**Scope:** the interfaces that can command the robot or the MCU link — the
bridge relay TCP socket, the simulator TCP link listener, and the ROS 2
command topics — plus the serial link's physical boundary.
**Method:** static review of the code and deployment files at HEAD, plus the
machine-checked tests listed in §6. This is **not** a penetration test and
reports **no reproduced exploit**; it records reachable boundaries and the
deployment restrictions that keep untrusted clients out.

## 1. Headline finding

**None of the control interfaces authenticate their clients.** What limits
exposure is *reachability*: loopback-default binds, container network
isolation, and DDS domain scoping. Each of those is a deployment
configuration, not a protocol guarantee — an operator can rebind a socket or
join a network and immediately widen the reachable set to every host that can
route to it. Treat remote control as **high risk if reachable by untrusted
clients**, and treat any local process on the bridge host as *able to command
the robot today*.

The distinction matters for claims: a loopback bind is a network restriction,
not authentication; the MCU's `HELLO`/`BUSY` gates are session arbitration,
not authentication; DDS domain membership is a discovery scope, not
authorization. None of these should be described as "auth" anywhere.

## 2. Summary

| Interface | Default bind | Auth? | Reachable by (default config) | Keeping untrusted clients out |
|---|---|---|---|---|
| Bridge relay TCP (`arlo-bridge` / `arlo-bridge-node` `--relay`) | `127.0.0.1:7777` | none | any process on the bridge host | loopback bind (default; machine-checked, §6.1); never rebind to a routable address outside an isolated network |
| Sim link TCP (`arlobot_sim --tcp`) | whatever `host:port` is passed; usage contract names `127.0.0.1:PORT` | none | anyone who can route to the passed address | launch per the usage contract with `127.0.0.1` (usage text machine-checked, §6.2); in the dev compose the bind is `0.0.0.0` *inside the container network only* — no host port publish (§4) |
| ROS 2 topics `cmd_vel`, `/emergency_stop` (bridge subscriptions) | DDS default discovery (no bind flag; whole network / compose network) | none (SROS2 not enabled) | any node on the same `ROS_DOMAIN_ID` reachable over the network | trusted, isolated ROS network: the compose network, or ADR-0025 topology B's wired host network (§5) |
| Serial link (CDC, `flock`) | physical USB | physical access | anyone with the USB cable | physical control of the robot/host (§7) |

## 3. Bridge relay TCP

**Code:** `host/src/arlobot/bridge/relay.py` (constructor default
`host="127.0.0.1"`, relay.py:83–91), `host/src/arlobot/bridge/__main__.py`
(`DEFAULT_RELAY = "127.0.0.1:7777"`, `__main__.py:37`, `--relay` default at
`__main__.py:73–79`), same default in the ROS node parser
(`node.py:324–330`).

**Behavior:** the relay is deliberately a session-blind byte pump (protocol §2
[E110]): every byte from a connected console client is written verbatim to the
MCU link, and every MCU frame is mirrored to all clients. It performs no
parsing, no filtering, and no identity check of any kind.

**Reachable boundary (default):** every process on the bridge host, any user.
A loopback TCP socket has no per-process access control; an unprivileged local
process can connect and drive the link exactly as the operator console does.

**What the MCU gates do and do not give:** the firmware session layer requires
`HELLO` before commands (pre-`HELLO` commands are NACKed `NOT_READY`), keeps a
single controlling client (`BUSY` to newcomers), and arbitrates handover via
repeated `HELLO` (protocol §2.2, ADR-0018/ADR-0020). These are **session
gates, not authentication**: any local client can complete `HELLO` and become
the controlling client — including by taking it over from the operator. They
bound *how many* masters exist, not *who* may be one.

**Operator-rebind risk:** `--relay HOST:PORT` accepts any address, including
`0.0.0.0`, which exposes the raw link (and therefore full robot control) to
every host that can route to it, with no authentication whatsoever.

**Deployment restriction (normative):** run the bridge with the default
loopback relay bind. Do not pass a non-loopback `--relay` bind unless the
socket is additionally firewalled or tunneled to named trusted peers; no
in-tree deployment does this, so none exists to point at. The dev compose
binds `0.0.0.0:7777` *inside the bridge container* but publishes it to the
host only as `127.0.0.1:7777` (`docker/compose.dev.yaml` `ports:`), so the
"relay never leaves the host" rule ([E110]) holds on the host boundary; other
containers on the compose network can reach it directly and are inside the
trust boundary by construction.

## 4. Simulator link TCP

**Code:** `firmware/adapters/sim/link_tcp.c:17–52` binds exactly the
`host:port` passed to `link_tcp_listen`; `firmware/adapters/sim/main.c`
parses `--tcp IPv4:port` (`parse_tcp_arg`, main.c:245–279) and prints the
usage contract `usage: arlobot_sim --tcp 127.0.0.1:PORT --nvm-file PATH`
(main.c:205, and the missing-argument error at main.c:406).

**Behavior:** the sim is the MCU twin and speaks the same link protocol, so
the same `HELLO`/`BUSY` session gates apply — again session arbitration, not
authentication.

**Reachable boundary:** whatever address the operator passes. The parser
requires a dotted-quad IPv4 literal (hostnames are rejected, main.c:211–235),
but `0.0.0.0` is a valid dotted quad — the `127.0.0.1` in the usage string is
a **documented convention, not an enforced restriction**.

**Deployment restriction (normative):** always launch the sim with
`--tcp 127.0.0.1:PORT` per the usage contract. The dev compose is the one
in-tree exception and it is deliberate: `--tcp 0.0.0.0:7000`
(`docker/compose.dev.yaml` `sim.command`) makes the sim reachable to
*containers on the compose network* (the bridge must reach it by service name
`sim:7000`), but the compose file publishes **no host port** for the sim, so
the sim is not reachable from outside the host at all; the trust boundary is
"containers on this compose network," which exist only to run this stack.

**Machine-checked part (§6.2):** the usage contract text and the dotted-quad
rejection of hostnames. The loopback *convention* itself cannot be machine-
enforced from the host side without changing the sim's CLI, which is out of
scope for this review; the compose exception above is documented instead.

## 5. ROS 2 command topics

**Code:** `host/src/arlobot/bridge/node.py` subscribes `cmd_vel` (Twist) and
`/emergency_stop` (Bool) per the frozen §7.1 contract
(`contract.py:29–32`, subscriptions at `node.py:234–245`).

**Reachable boundary:** anyone who can join the DDS graph. ROS 2 Humble's
default FastDDS discovery is unauthenticated, and **SROS2 is not enabled
anywhere in this repo** — `ROS_SECURITY_ENABLE` appears in no Dockerfile,
compose file, entrypoint, or script (verified by `grep -rn
ROS_SECURITY_ENABLE docker/ ros/ scripts/` on 2026-12-31, no matches).
Any process or host that (a) shares the `ROS_DOMAIN_ID` (the compose stack
runs on Humble's default `0`; `docker/README.md` §DDS) and (b) can reach the
network the discovery rides, can publish `Twist` on `cmd_vel` — the bridge
forwards it to the MCU — or `Bool(true)` on `/emergency_stop`.

`ROS_DOMAIN_ID` separation is a **discovery scope, not authorization**: it
hides topics from other domains but authenticates nothing inside one.

**Deployment restriction (normative):** the ROS graph is a trusted network.
In the dev loop that is the isolated compose network (FastDDS multicast
between the stack's containers, `docker/compose.dev.yaml` header). For the
robot, ADR-0025 currently assumes topology B — off-board host, **wired** ROS
— so the reachable set is hosts on that wired segment; the onboard-SBC/WiFi
option (A) is explicitly deferred to F4 with the note that nothing may assume
WiFi (ADR-0025, design ros-bridge-deployment D1/D2). If untrusted hosts can
ever join the ROS network, enabling SROS2 (or firewalling DDS discovery and
traffic to named peers) becomes a prerequisite, not an option.

## 6. Machine-checked verification

Two focused test files assert the *default* bindings that the restrictions
above rely on. They check defaults and the usage contract only — they cannot
and do not check an operator's runtime rebind.

### 6.1 Relay default-bind tests

`host/tests/test_security_relay_default_bind.py` (layer: integration):

* `DEFAULT_RELAY == "127.0.0.1:7777"`;
* both entry-point parsers (`arlo-bridge`, `arlo-bridge-node`) default
  `--relay` to loopback:7777 with no arguments;
* a `RelayServer()` constructed with defaults actually binds `127.0.0.1`
  (checked via `getsockname`).

```
./tools/make.sh test-pytest host/tests/test_security_relay_default_bind.py -v
```

### 6.2 Sim usage-contract tests

`host/tests/test_security_sim_usage_contract.py` (layer: system, skips when
`build/arlobot_sim` is not built):

* `--help` prints the usage line naming `--tcp 127.0.0.1:PORT`;
* a missing `--tcp` is refused with the loopback-named usage;
* a hostname (`localhost:PORT`) is rejected — only dotted-quad literals are
  accepted, so the contract text is the exact accepted form;
* a sim launched per the contract reports `listening on 127.0.0.1:PORT`.

```
./tools/make.sh test-pytest host/tests/test_security_sim_usage_contract.py -v
```

### 6.3 ROS security posture check (manual)

```
grep -rn ROS_SECURITY_ENABLE docker/ ros/ scripts/
```

Expected: no matches — i.e. SROS2 is not enabled, which is why §5's
deployment restriction is network trust rather than ROS-level auth.

## 7. Serial link (for completeness)

The physical CDC link is guarded by physical access and `flock` (protocol §2,
ADR-0020): `flock` arbitrates between host *processes* on the bridge host and
is not an access-control mechanism against someone with the cable. Physical
control of the robot or the bridge host is equivalent to control of the robot.

## 8. Residual risks and follow-ups (not implemented here)

* No interface authenticates; all containment is configuration. A future
  hardening bead could add at least a shared-secret/token gate on the relay
  and document SROS2 enablement for any network beyond a single trusted
  segment.
* The sim's loopback convention is unenforced (§4); a CLI change to refuse
  non-loopback binds without an explicit override flag would make §6.2 fully
  machine-checkable.
* The compose dev loop intentionally places other containers inside the
  trust boundary (they can reach the relay and the sim directly); acceptable
  for a local dev stack, not for any shared or exposed host.
