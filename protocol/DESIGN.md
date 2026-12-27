# ArloBot Core Protocol — Generated Reference

<!-- GENERATED FILE — DO NOT EDIT. -->

> Generated from [`protocol/spec.yaml`](spec.yaml) via
> `python -m arlobot_codegen` (repo-plan-v0 §4). Regenerated in full
> after every spec edit; hand edits are overwritten and fail the
> regen-diff gate (ADR-0010). The frozen authority for every value is
> [`docs/specs/arlobot-protocol-v0.md`](../docs/specs/arlobot-protocol-v0.md)
> and [`docs/specs/safety-v0.md`](../docs/specs/safety-v0.md);
> spec.yaml is their re-expression.

Source: `spec.yaml` · 31 messages · 19 config keys · 11 error codes · 10 STATUS flags

## 1. Frame & envelope (protocol §1)

| Property | Value |
|---|---|
| Framing delimiter | 0x00 |
| Encoding | COBS |
| Max payload (post-CRC, pre-COBS) | 160 |
| Byte order | little-endian |
| Float format | IEEE-754 float32 |
| Transports | USB CDC virtual COM (hardware), TCP socket (sim) |
| Nominal baud | 1000000 |
| Flow control | none |
| MCU TX policy | drop-oldest telemetry, never block control replies |

Envelope layout (pre-COBS payload, wire order, §1.2):

| # | Field | Type | Note |
|---|---|---|---|
| 0 | msg_id | u8 | see §4 |
| 1 | seq | u8 | host commands: free-running counter (wraps); telemetry: 0 (unused) |
| 2 | body | per-message | — |
| 3 | crc16 | u16 LE | — |

| Envelope property | Value |
|---|---|
| seq_width_bits | 8 |
| crc_position | last 2 bytes of the pre-COBS payload |
| crc_scope | msg_id \| seq \| body (CRC computed pre-COBS, §1.1) |

CRC-16 (§1.4, pinned by amendment v0.3):

| Parameter | Value |
|---|---|
| Name | CRC-16/CCITT-FALSE |
| Width | 16 |
| Poly | 0x1021 |
| Poly description | x¹⁶+x¹²+x⁵+1; MSB-first, no reflection |
| Init | 0xFFFF |
| RefIn | false |
| RefOut | false |
| XorOut | 0x0000 |
| Wire storage | little-endian (§1.2 crc16 field) |
| Known-answer test | input "123456789" → 0x29B1 |
| Explicitly not | CRC-16/XModem (init 0x0000); CRC-16/Kermit (reflected) |

## 2. Message map (protocol §4)

Legend — dir: `H` host→MCU, `M` MCU→host, `both` bidirectional.
`Acked` = requires ACK/NACK (§3.4). Payload cells are `name:type`
(`[n]` = array length, `=0x…` = fixed magic value).

### Class 0x0 — System

| ID | Name | Dir | Acked | Payload fields |
|---|---|---|---|---|
| 0x01 | HELLO | H | yes | `major:u8`, `minor:u8`, `host_id:char[16]` |
| 0x02 | HELLO_ACK | M | no | `major:u8`, `minor:u8`, `fw_maj:u8`, `fw_min:u8`, `fw_patch:u8`, `board_id:u32`, `caps:u16`, `max_sample_hz:u8`, `git_hash:char[8]`, `build_date:u32` |
| 0x03 | PING | both | no | `t_ms:u32` |
| 0x04 | PONG | both | no | `t_ms:u32` |
| 0x06 | ACK | M | no | `ref_id:u8`, `ref_seq:u8` |
| 0x07 | NACK | M | no | `ref_id:u8`, `ref_seq:u8`, `err_code:u8` |
| 0x08 | RESET | H | yes | `magic:u32=0xDEADBEEF` |
| 0x09 | NVM_ERASE | H | yes | `magic:u32=0xC0FFEE00` |

- `0x03 PING` — answered by PONG (§4)
- `0x04 PONG` — echo of PING t_ms (§4)
- `0x08 RESET` — ACK, then reboot (§4)
- `0x09 NVM_ERASE` — ACK, erase cal + config blobs, reboot (§4)

### Class 0x1 — Control

| ID | Name | Dir | Acked | Payload fields |
|---|---|---|---|---|
| 0x10 | CMD_VEL | H | yes | `v_m_s:f32`, `w_rad_s:f32` |
| 0x11 | SET_MODE | H | yes | `mode:u8` |
| 0x12 | ESTOP | H | yes | — |
| 0x13 | ESTOP_CLEAR | H | yes | `magic:u32=0x53544F50` |
| 0x14 | ODOM_CLEAR | H | yes | — |
| 0x15 | ENC_CLEAR | H | yes | — |

- `0x10 CMD_VEL` — PID mode only; refreshes cmd timeout (§4)

### Class 0x2 — Telemetry

| ID | Name | Dir | Acked | Payload fields |
|---|---|---|---|---|
| 0x20 | STATUS | M | no | `mode:u8`, `flags:u16`, `cmd_age_ms:u16`, `v_cmd:f32`, `w_cmd:f32`, `v_meas:f32`, `w_meas:f32`, `uptime_ms:u32`, `packet_number:u16`, `resync_count:u16` |
| 0x21 | ODOM | M | no | `x:f32`, `y:f32`, `theta:f32`, `v:f32`, `w:f32`, `enc_l:i32`, `enc_r:i32`, `t_ms:u32` |
| 0x22 | ENCODERS | M | no | `enc_l:i32`, `enc_r:i32`, `cps_l:i32`, `cps_r:i32`, `t_ms:u32` |
| 0x23 | SAMPLE | M | no | `t_ms:u32`, `pwm_l_us:i16`, `pwm_r_us:i16`, `cps_l:i16`, `cps_r:i16`, `tgt_cps_l:i16`, `tgt_cps_r:i16` |

- `0x20 STATUS` — body per §5.1, total 29 bytes

### Class 0x3 — Calibration

| ID | Name | Dir | Acked | Payload fields |
|---|---|---|---|---|
| 0x30 | CAL_GET_TABLE | H | yes | — |
| 0x31 | CAL_TABLE | M | no | `n_left:u8`, `n_right:u8`, `reserved:u8[2]`, `pwm_l_us:i16[16]`, `cps_l:i16[16]`, `pwm_r_us:i16[16]`, `cps_r:i16[16]`, `table_crc:u16` |
| 0x32 | CAL_WRITE_TABLE | H | yes | `n_left:u8`, `n_right:u8`, `reserved:u8[2]`, `pwm_l_us:i16[16]`, `cps_l:i16[16]`, `pwm_r_us:i16[16]`, `cps_r:i16[16]`, `table_crc:u16` |
| 0x33 | CAL_CLEAR | H | yes | `magic:u32=0x43414C30` |
| 0x34 | RAW_MOTOR | H | no | `pwm_l_us:i16`, `pwm_r_us:i16` |

- `0x30 CAL_GET_TABLE` — MCU replies 0x31 (§4)
- `0x31 CAL_TABLE` — §6 layout (134-byte body incl. header + CRC)
- `0x32 CAL_WRITE_TABLE` — §6 layout (same as 0x31, embedded CRC)
- `0x33 CAL_CLEAR` — identity fallback tables (§4)
- `0x34 RAW_MOTOR` — RAW mode only; also feeds the RAW watchdog (§4)

### Class 0x4 — Config

| ID | Name | Dir | Acked | Payload fields |
|---|---|---|---|---|
| 0x40 | CFG_GET | H | yes | `key:u16` |
| 0x41 | CFG_SNAPSHOT | M | no | `key:u16`, `value:f32` |
| 0x42 | CFG_SET | H | yes | `key:u16`, `value:f32` |
| 0x43 | CFG_SAVE | H | yes | `magic:u32=0x43464753` |
| 0x44 | CFG_LOAD | H | yes | `magic:u32=0x4346474C` |
| 0x45 | CFG_CLEAR | H | yes | `magic:u32=0x43464743` |

- `0x41 CFG_SNAPSHOT` — one frame per key; snapshot ends with a frame with key = 0xFFFF (§4)
- `0x42 CFG_SET` — applies live, does not persist (§4)

### Class 0x5 — Fault

| ID | Name | Dir | Acked | Payload fields |
|---|---|---|---|---|
| 0x50 | FAULT | M | no | `active_mask:u16`, `latched_mask:u16`, `event_count:u16`, `near_miss_count:u16`, `enc_spike_count:u16`, `cmd_reject_count:u16`, `t_ms:u32` |
| 0x51 | FAULT_GET | H | no | — |

- `0x50 FAULT` — Event-driven + on-query send policy (v0.2): pushed whenever the active or latched mask changes; counters accumulate since boot. Mask codes are the safety-v0.md §5 fault taxonomy.

## 3. NACK error codes (protocol §5.3)

| Code | Name | Note |
|---|---|---|
| 1 | UNKNOWN_MSG | — |
| 2 | BAD_PAYLOAD | — |
| 3 | WRONG_MODE | — |
| 4 | ESTOP_ACTIVE | — |
| 5 | NOT_CALIBRATED | — |
| 6 | NVM_ERROR | — |
| 7 | BUSY | — |
| 8 | RATE_LIMIT | — |
| 9 | VERSION_MISMATCH | HELLO major mismatch (§2) |
| 10 | NOT_READY | pre-HELLO |
| 11 | FW_FAULT | v0.2: latched firmware-health fault (safety-v0.md §5); blocks PID/RAW mode entry (§5.2) |

## 4. HELLO_ACK caps bits (protocol §4)

| Bit | Name | Note |
|---|---|---|
| 0 | SIM | — |
| 1 | CAL_TABLES_PRESENT | — |
| 2 | HIGH_RATE_SAMPLE | — |

## 5. STATUS flags (protocol §5.1, u16)

| Bit | Name | Note |
|---|---|---|
| 0 | estop_latched | — |
| 1 | cmd_timeout_active | — |
| 2 | cal_valid | — |
| 3 | nvm_error | — |
| 4 | motor_relay_on | — |
| 5 | pid_enabled | — |
| 6 | new_cmd_pending | — |
| 7 | sim_active | — |
| 8 | resynced | — |
| 9 | fw_fault | v0.2, safety-v0.md §5: latched firmware-health fault |

## 6. Mode values (protocol §5.2)

| Value | Name | Note |
|---|---|---|
| 0 | IDLE | relay off, PWM centered 1500 µs |
| 1 | PID | relay on, closed-loop rate tracking; CMD_VEL 2 s timeout → ramp to zero |
| 2 | RAW | relay on, PID bypassed; two-step arm; 200 ms watchdog → zero motors → IDLE |

## 7. Config keys (protocol §7, safety-v0 §7 bounds)

All values are `f32` over a 16-bit key space; snapshot sentinel `0xFFFF`. Out-of-range or unknown keys → NACK(BAD_PAYLOAD) unless noted.

| Key | Name | Default | Min | Max | On violation | Meaning |
|---|---|---|---|---|---|---|
| 0x0100 | pid.kp_l | 2.95 | 0 | 100 | BAD_PAYLOAD | left wheel PID Kp |
| 0x0101 | pid.ki_l | 2.8 | 0 | 100 | BAD_PAYLOAD | left wheel PID Ki |
| 0x0102 | pid.kd_l | 0.525 | 0 | 100 | BAD_PAYLOAD | left wheel PID Kd |
| 0x0103 | pid.kp_r | 2.9 | 0 | 100 | BAD_PAYLOAD | right wheel PID Kp |
| 0x0104 | pid.ki_r | 2.72 | 0 | 100 | BAD_PAYLOAD | right wheel PID Ki |
| 0x0105 | pid.kd_r | 0.53 | 0 | 100 | BAD_PAYLOAD | right wheel PID Kd |
| 0x0200 | kin.wheel_radius | 0.0775 | 0.01 | 0.5 | BAD_PAYLOAD | m |
| 0x0201 | kin.track_width | 0.3968 | 0.05 | 2.0 | BAD_PAYLOAD | m |
| 0x0202 | kin.cpr | 2000 | 100 | 10000 | BAD_PAYLOAD | encoder counts/rev (×4 quadrature) |
| 0x0300 | lim.v_max | 1.0 | 0 | 2.0 | BAD_PAYLOAD | m/s |
| 0x0301 | lim.w_max | 3.0 | 0 | 6.0 | BAD_PAYLOAD | rad/s |
| 0x0302 | lim.accel | 1.0 | 0.05 | 20 | BAD_PAYLOAD | m/s² per-sample accel limit |
| 0x0303 | lim.accel_w | 3.0 | 0.05 | 40 | BAD_PAYLOAD | rad/s² per-sample accel limit |
| 0x0400 | tmo.cmd_s | 2.0 | 0.2 | 10 | BAD_PAYLOAD | PID-mode command timeout, s |
| 0x0401 | tmo.raw_watchdog_ms | 200 | 50 | 500 | BAD_PAYLOAD | RAW watchdog, ms; ROM bounds [50, 500] per safety-v0 §7 (C5, 2026-12-20) |
| 0x0500 | telem.status_hz | 10 | 0 | 50 | RATE_LIMIT | 0 = off, cap 50; bridge forces ≥ 1 during an active session (B6, §3.2) |
| 0x0501 | telem.odom_hz | 50 | 0 | 100 | RATE_LIMIT | 0 = off, cap 100 |
| 0x0502 | telem.enc_hz | 0 | 0 | 100 | RATE_LIMIT | 0 = off, cap 100 |
| 0x0503 | telem.sample_hz | 0 | 0 | 100 | RATE_LIMIT | 0 = off, cap 100 |

## 8. Timing constants (protocol §9)

| Constant | Value |
|---|---|
| `ack_expected_ms` | 100 |
| `ack_expected_slow_ms` | 500 |
| `ack_slow_messages` | CFG_SAVE, CAL_WRITE_TABLE |
| `command_retries` | 3 |
| `raw_watchdog_ms` | 200 |
| `pid_cmd_timeout_s` | 2.0 |
| `decoder_byte_gap_flush_ms` | 50 |
| `host_link_loss_ms` | 500 |
| `reconnect_backoff_s` | 0.5, 1.0, 2.0 |
| `reconnect_backoff_cap_s` | 5.0 |
| `telemetry_t_ms` | u32 ms since boot, wrap-safe delta math |
