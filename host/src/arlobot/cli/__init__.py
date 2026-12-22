"""``arlo`` operator console CLI v1 (repo-plan §7 H1, design §4.2).

Seven v1 verbs — ``hello``, ``status``, ``mode``, ``cmd``, ``estop``,
``estop-clear``, ``ping`` — over the ``--tcp``/``--port`` TCP connection
(sim peer). Each invocation is one session: connect → ``HELLO`` → verb →
close (protocol §2). The verbs are a thin layer over
:mod:`arlobot.link.LinkClient` (design §3: no protocol logic here).

Exit-code classes follow cal-capture-v0 §9 across the CLI (design R4):
0 success, 3 link abort (link loss / retries exhausted / no expected
reply), 4 MCU rejection (NACK), 5 usage/precondition (bad args, connect
failure, port busy, version mismatch). Codes 1–2 are reserved for the
cal procedure (C2) and unused by these verbs.
"""

from .main import main

__all__ = ["main"]
