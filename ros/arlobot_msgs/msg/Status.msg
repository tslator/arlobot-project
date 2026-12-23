# Bridge status mirror — frozen by repo-plan §7.1 (amendment C14).
# flags: STATUS flag bits verbatim (protocol §5.1) — the bridge never
#        filters or reinterprets fault bits (estop_latched, nvm_error,
#        fw_fault, cmd_timeout_active).
# packet_number: STATUS packet_number, so a subscriber can spot gaps.
# t_ms: board uptime clock (STATUS uptime_ms).
# stale: bridge liveness flag — true while the bridge considers the link
#        stale (link loss, loop-deadline violation); status keeps
#        publishing at >= 1 Hz with stale=true.
uint16 flags
uint16 packet_number
uint32 t_ms
bool stale
