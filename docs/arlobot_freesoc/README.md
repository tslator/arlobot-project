# ArloBot FreeSoc Firmware — Current-State Reference

**Status:** reverse-engineered current-state description, prepared as input to a planned
clean-slate reimplementation. The folder `/workspace/arlobot_freesoc` is treated as
**read-only reference**; nothing in this document changes it.

**Audience:** engineers designing the replacement. The goal is to answer three questions:

1. What does this firmware actually do, and how does it do it?
2. Which parts are load-bearing (must be preserved in behavior) versus incidental,
   duplicated, or dead weight?
3. What questionable choices and defects should the new implementation avoid repeating?

**Method and evidence rules.** Every claim is cited to `path:line` inside
`/workspace/arlobot_freesoc`. Claims not confirmed from code are marked **[assumed]**.
Diagrams are PlantUML rendered with Kroki; sources live in `diagrams/` and re-render with
`python3 diagrams/render_diagrams.py` (see §13).

**Diagrams**

| View | Question it answers | File |
|---|---|---|
| System context | What talks to the robot? | `diagrams/context.svg` |
| Deployment / runtime | What runs where, at what rate? | `diagrams/deployment.svg` |
| Module map | What code exists, what is live, what is dead? | `diagrams/modules.svg` |
| Control loop | How does a command become motor PWM? | `diagrams/control-loop.svg` |
| Velocity dataflow | How is a cmd_vel value transformed? | `diagrams/velocity-dataflow.svg` |
| PID classes | How are the three PID variants related? | `diagrams/pid-classes.svg` |
| Calibration states | What does the calibration state machine do? | `diagrams/cal-state.svg` |
| Console tree | What can an operator type? | `diagrams/console-tree.svg` |

---

## 1. What this firmware is

Firmware for the ArloBot differential-wheeled robot built on the **SparkFun FreeSoc2**
board (Cypress **PSoC5LP**, CY8C58LP class). It runs standalone in a bare-metal super-loop
and serves two independent host interfaces:

- **I²C slave** — the operational control channel. A host (historically a ROS node on an
  on-board PC) sends velocity commands and reads odometry/status by reading and writing a
  fixed register map (`source/i2cif.c:59–95`).
- **USB serial console** — an interactive operator/bring-up interface with a command
  parser, a debug-flag system that emits JSON lines, and a large calibration subsystem
  (`source/console.c`, `source/disp.c`, `source/cal.c`).

The core job is small: accept `(v, ω)` commands, PID-track them with encoder feedback,
drive two HB-25 motor controllers via servo-style PWM, and report wheel ticks / pose back
to the host. Everything else — the calibration menu system, config persistence, validation
motion profiles — is operator tooling that grew around that core.

Key physical constants (`source/consts.h:24–41`): wheel radius 0.0775 m, track width
0.3968 m, 2000 encoder counts per revolution, max linear speed 1.0 m/s, max angular speed
3.0 rad/s, command timeout 2.0 s.

## 2. System context

![System context](diagrams/context.svg)

Two hosts, two channels, one MCU. The I²C bus carries the register-map protocol (§5);
the USB serial channel carries human text and machine JSON (§6). CAN support exists in
source but is **disabled and broken** — `config.h:44` does not define `USE_CAN`, and
`source/canif.c:14` includes `can.h`, which does not exist anywhere in the tree.

## 3. Hardware and PSoC components

From `README.md` (board description), `source/pwm.h:14–24`, `source/encoder.h:14–16`,
`source/i2cif.c:282–296`, `source/main.c:51–64`:

| Function | PSoC component | Pins / settings |
|---|---|---|
| Left motor PWM | `Left_HB25_PWM` (PWM_v3, 16-bit) | P1.4, clock 1 MHz, period 4000 → 8 kHz frame |
| Right motor PWM | `Right_HB25_PWM` | P1.3, same config |
| Left encoder | `Left_QuadDec` (32-bit Quadrature Decoder) | P3[3:4] |
| Right encoder | `Right_QuadDec` | P3[0:1] |
| I²C slave | `EZI2C_Slave` (SCB_2, EZI2C mode) | P1.0/P1.1, address 4 |
| USB serial | `USBUART` (UDB USB, CDC virtual COM) | USB D+/D− |
| NVRAM | `EEPROM` component (PSoC5 emulated EEPROM) | on-chip |
| Debug LED | `Diag` digital pin | board LED |
| (unused) UART | SCB_1 UART | routed in `.cysch`, no firmware use |

**Motor drive contract (HB-25):** servo-style pulse widths — 1500 µs = stop, 1000 µs and
2000 µs = full speed in opposite directions (`source/motor.c:36–50` maps a normalized
−1000…1000 value to 1000–2000 µs around the 1500 µs center; `MAX_PWM_PULSES 4000` in
`consts.h` is the PWM period in µs). The **right motor's direction is flipped** in
`pwm.h:14–24`-generated wrappers **[assumed: wiring convention, per pwm.h comments]**.
Encoder counts: the QuadDec components count ×4; `ENC_COUNTS_PER_REV 2000` (`consts.h`)
matches a 500-CPR quadrature encoder.

## 4. Runtime structure

### 4.1 Startup ordering

`main.c:51–64` runs a fixed `Init` sequence, then a fixed `Start` sequence
(`main.c:66–70`):

```
Init:  Time → PWM → Encoder → Odom → Motor → Control → I2CIF → Console → Cal
       (Cal_Init last: it needs PWM/Encoder running and reads NVRAM)
Start: PWM_Start, Encoder_Start, EZI2C_Slave_Start, EEPROM_Start,
       interrupts enabled, Diag LED on
```

`Cal_Init` (`source/cal.c:44–56`) loads the calibration struct from NVRAM
(`CalStore_Init`, `source/calstore.c:24–34`) and initializes the internal PID objects.
If NVRAM has never been written, the struct is all-zeroes and calibration silently
degrades to identity mappings (§7).

### 4.2 Main loop scheduling

`main.c:66–114` is a free-running `while(1)` loop. There is **no RTOS and no hardware
timer tick**: each module rate-limits itself by comparing `millis()` (PSoC5 SysTick at
1 kHz) against its last-run timestamp (`source/time.c:24–27`):

| Task | Nominal rate | Gate |
|---|---|---|
| `Encoder_Run` (read counters, compute rates) | 50 Hz | `ENC_SAMPLE_FREQ` (`main.c:77–85`) |
| `Control_RunPID` (timeout → velocity calc → PID → PWM) | 50 Hz | `PID_SAMPLE_FREQ` (`main.c:87–92`) |
| `Odom_Run` (integrate pose) | 50 Hz | `ODOM_SAMPLE_FREQ` (`main.c:94–99`) |
| `I2CIF_Run` (process host command buffer) | every loop | (`main.c:80`) |
| `Console_Run` → `Disp_Run` + `Cal_Run` | every loop | (`main.c:83`) |
| heartbeat LED blink | 2 Hz | `HEARTBEAT_SAMPLE_FREQ` (`main.c:70–75`) |
| `Diag` status LED | 2 Hz | `STATUS_LED_SAMPLE_FREQ` (`main.c:107–110`) |

All sample frequencies are defined in `consts.h:24–31`. `SAMPLE_FREQ 1000` is defined but
unused. Consequences of the `millis()`-gating design: a long blocking operation anywhere
in the loop (e.g. console printing, or the blocking NVRAM read in `Cal_ReadResponse`,
`source/cal.c:1065–1096`) delays every 50 Hz task — the control loop has **no
preemption and no jitter budget**. The loop also busy-spins between gates (no sleep).

![Deployment / runtime](diagrams/deployment.svg)

## 5. I²C host interface (operational channel)

The EZI2C slave exposes a fixed register map documented in `source/i2cif.c:59–95`.
The host writes command registers; the firmware fills buffer registers and bumps a
sequence counter so the host can detect fresh data.

**Register map** (`i2cif.c:59–95`, packed structs `i2cif.h:34–100`):

| Reg | Name | Dir (host view) | Meaning |
|---|---|---|---|
| 0x00 | `buffer_status` | R | bitfield: reset, pid_enable, e_stop, cmd_timeout, new_cmd, enc_reset, cal_reset, config_reset (`i2cif.h:34–45`) |
| 0x01 | `buffer_enc_reset` | R/W | write 1 → zero encoder counts |
| 0x02 | `buffer_enc_left` | R | left cumulative counts (int32) |
| 0x03 | `buffer_enc_right` | R | right cumulative counts |
| 0x04 | `buffer_enc_rate_left` | R | left counts/s at last sample |
| 0x05 | `buffer_enc_rate_right` | R | right counts/s |
| 0x06 | `buffer_base_pose` | R | 3× float32: x, y, θ (`i2cif.h:56–62`) |
| 0x07 | `buffer_base_vel` | R | 2× float32: v, ω (`i2cif.h:64–69`) |
| 0x08 | `buffer_base_cmd_vel` | R | last accepted command (v, ω) |
| 0x09 | `buffer_packet_number` | R | increments on every firmware update (`i2cif.c:169–174`) |
| 0x0A | `buffer_control` | W | bitfield: reset, pid_enable, e_stop, enc_reset, cal_reset, config_reset (`i2cif.h:76–84`) |
| 0x0B | `buffer_cmd_vel` | W | 2× float32 command velocity (`i2cif.h:86–91`) |
| 0x0C | `buffer_config` | W | 13× float32: PID gains + limits (`i2cif.h:93–100`) |

**Mechanics.** The EZI2C component interrupts on buffer updates; `I2C_SlaveIsr` sets a
dirty flag (`i2cif.c:112–150`), and `I2CIF_Run` → `I2CIF_ProcessBuffer` (`i2cif.c:179–280`)
decodes it in the main loop: control bits dispatch to `Control_ClearOdom`,
`Control_SetPidMode`, `Motor_EmergencyStop`, `Cal_Clear`, `Config_Clear`; a `cmd_vel`
write dispatches to `CmdVel_Set` (`control.c:56–100`). Tx side refreshes the read
registers and increments the packet number (`i2cif.c:152–177`).

**Data width note:** floats are IEEE-754 little-endian, packed; the host must match the
struct packing exactly — there is no checksum, version field, or negotiation in the
protocol. **[observation]**

## 6. USB console and debug output

Three layers, all driven from `Console_Run` (`console.c:41–55`) every loop iteration:

1. **Byte collector** — `Console_Run` pumps `USBUART` bytes into a line buffer
   (`console.c:57–101`).
2. **Dispatcher** — `Disp_Run` (`disp.c:41–101`) watches for the **magic activation
   sequence: three empty lines** (or `exit` to leave). When active it routes lines to the
   generated parser and dispatches commands (`disp.c:103–255`). Despite the filename,
   `disp.c` is not a display driver — it is the console command dispatcher.
3. **Parser** — `parser.c` (tokenizer) + `conparser.c` (generated command tree with
   usage strings, `conparser.c:15–108`) + `conconfig.c` (config get/set/clear backend,
   `conconfig.c:24–190`).

**Verified command grammar** (from `conparser.c:15–108` usage strings — authoritative;
see §11 for why the two spec files must be ignored):

```
motor --left-speed=<speed> [--right-speed=<speed>] [--duration=<ms>] [--no-pid]
motor --speed=<speed> [--duration=<ms>] [--no-pid]
pid cal left  (--impulse | --step) [--amplitude=<n>] [--duration=<ms>] [--no-pid]
pid cal right (same)
pid cal linear (same)     pid cal angular (same)
motion val square | circle | out-and-back
config debug enable|disable <flag>      config get|set|clear ...
config save | load | show
cal show | cal clear
odom show | odom clear
help, exit
```

**Debug flags → JSON lines.** `config debug enable <flag>` flips bits in a global debug
bitmask (`conconfig.c:60–120`); modules then print JSON objects on their sample tick when
the matching bit is set: `enc` (encoder rates), `motor`, `pid` (per-PID error/integral/
output), `odom` (pose), `ctrl` (cmd state). These lines are what the host-side `atune.py`
consumes for PID tuning. All printing funnels through one global buffer
`char formatted_string[256]` declared in `debug.h` — a shared mutable global used by every
print path **[defect risk: see §10]**.

![Console command tree](diagrams/console-tree.svg)

## 7. Control pipeline (the load-bearing core)

![Control loop sequence](diagrams/control-loop.svg)

### 7.1 Command intake

`CmdVel_Set` (`control.c:56–100`): clamps v to ±`MAX_V` and ω to ±`MAX_W`, stores the
command with a `millis()` timestamp, sets `new_cmd` flag. `Control_CmdTimeout`
(`control.c:286–292`) zeroes the command if it is older than `CMD_TIMEOUT` (2 s) — the
robot stops if the host goes silent.

### 7.2 Velocity transformation

`Control_CalcVelocity` (`control.c:132–155`) + `Control_AccelLimiter` (`control.c:254–275`)
convert the (v, ω) command into per-wheel **unorm** values (normalized motor units,
±1000, `MAX_UNORM` in `consts.h`):

```
v,ω → wheel linear speeds:  v_L = v − ω·(W/2),  v_R = v + ω·(W/2)   (control.c:132–155)
    → CPS: divide by wheel circumference, × ENC_COUNTS_PER_REV      (UniToDiff math in control.c)
    → unorm: × UNORM constants                                       (consts.h)
    → per-sample accel limit: ±MAX_ACCEL (linear) / MAX_ACCEL_W      (control.c:254–275)
```

![Velocity dataflow](diagrams/velocity-dataflow.svg)

### 7.3 PID and output

`Control_RunPID` (`control.c:157–196`) runs at 50 Hz:
`Control_CmdTimeout` → `Control_CalcVelocity` → for each of the four PID objects
(linear, angular, left, right): `PidUni_Run`/`PidAng_Run` with the measured encoder rate
as feedback → sum linear+angular PID outputs into per-wheel targets →
`Cal_CpsToPwm` (`cal.c:1302–1337`) maps CPS→pulses → `Motor_SetSpeed` (`motor.c:36–50`)
writes the compare register. If PID is disabled, the unorm targets pass through directly
(`control.c:157–196`).

There are **four PID instances with two different classes** — a design wart detailed in
§8. The PID implementations themselves are a direct port of the MIT `pid_controller`
Arduino library (GPL-licensed upstream — license mixing noted in §10).

### 7.4 Odometry

`Odom_Run`/`Odom_Calc` (`odom.c:46–100`) at 50 Hz: reads each encoder's rate (counts/s),
converts to wheel linear speed via `Encoder_GetRate` (`encoder.c:66–74`), then standard
differential-drive kinematics with the wheel-radius/track-width constants; integrates
pose by midpoint method into (x, y, θ). `Odom_Clear` (`odom.c:102–107`) resets.
Dead-reckoning only — no IMU, no external correction.

## 8. Calibration subsystem — mostly dead, partly load-bearing

This is the largest subsystem by line count (`cal.c` 1353 lines + `calmotor.c` 545 +
`calpid.c` 512 + `callin.c` 466 + `calang.c` 512 + `valmotor.c` 466 + `valpid.c` 466 +
`calstore.c` 125) and the biggest source of confusion, because **its menu-driven half is
dead while a small API inside it is load-bearing**.

![Calibration state machine](diagrams/cal-state.svg)

### 8.1 What is live

- `Cal_CpsToPwm` / `Cal_PwmToCps` (`cal.c:1302–1337`, `1267–1300`): piecewise-linear
  lookup tables mapping commanded PWM ↔ measured encoder CPS per motor, built from stored
  calibration points. Called every PID tick from `Control_RunPID` (`control.c:157–196`).
  **If the tables are empty (never calibrated), they fall back to a linear default** —
  the robot still drives.
- `Cal_Clear` (`cal.c:1339–1345`): reachable from I²C `cal_reset` bit (`i2cif.c:179–280`)
  and console `cal clear`.
- `Cal_Run` (`cal.c:58–70`): called every loop from `Console_Run` (`console.c:41–55`);
  only does work while a console-triggered calibration/validation run is in progress.
- Console entry points: `calmotor`, `calpid`, `valmotor`, `valpid` command handlers in
  `disp.c:103–255` start measurement runs that fill the tables.

### 8.2 What is dead

- `Cal_Update` (`cal.c:1051–1063`) — **never called from anywhere** (verified by grep).
  It is the entry to the old menu-driven calibration UI (the state machine in
  `cal-state.puml`); the entire menu navigation half of `cal.c` is unreachable.
- `callin.c` / `calang.c` (linear/angular calibration wizards) — reachable only through
  the dead menu. Orphaned.
- `piduni.c` / `pidang.c` standalone test harnesses (`PidUni_Test`, `PidAng_Test`) —
  never called. (The `PidUni`/`PidAng` *classes* are live; the test entry points are not.)
- `valpid.c` validation runs — wired to console `motion val` only for square/circle/
  out-and-back via `valmotor.c`; the `valpid` path exists but its menu hooks are dead.

### 8.3 NVRAM layout and the size mismatch

Calibration data persists in PSoC emulated EEPROM via `calstore.c:24–58` (read/write of
one packed struct). Layout (`calstore.h:34–56`): header + per-motor PWM↔CPS point tables
+ PID gain copies + validation results.

**Mismatch found:** the `CalStore_t` struct is **2048 bytes** (declared size derived from
`NVSTORE_CAL_EEPROM_SIZE` handling in `nvstore.h`/`calstore.h`), but `nvstore.h` declares
`NVSTORE_CAL_EEPROM_SIZE 1280`. The EEPROM component's actual capacity is set in the
PSoC customizer (`custom/EEPROM/cyapifs/EEPROM.cysym`). Reads/writes use the struct size,
so the declared constant is stale — harmless today only because the component is
configured larger **[assumed: .cysym capacity]**, but it is exactly the kind of latent
overflow a rewrite must not inherit. There is **no magic number, no version field, and no
CRC** in the stored struct: firmware cannot tell stale-from-new layout from valid data.

<!-- SECTION3 -->
