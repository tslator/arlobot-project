/* psoc_main.c — PSoC 5LP boot translation unit (entry point).
 *
 * This is the composition root for the PSoC target, the twin of the sim's
 * adapters/sim/main.c: it owns only machine glue, while the whole
 * superloop policy lives in core/app.c (arlo_app_init / arlo_app_step;
 * a reboot request is acted on as a physical reset via
 * fault_wdt_reboot). The boot table below binds the port adapters in this
 * directory (motor PWM/relays, QuadDec encoders, SysTick time_ms, WDT
 * stub, EEPROM nvm, USBUART link) in the safety §3 order, then the loop
 * drives the app contract (arlobot-4uj / arlobot-9r6 / arlobot-6s6k);
 * every core module the app links against is now compiled from
 * firmware/core (the temporary core_stubs.c was removed when the last
 * module landed).
 *
 * The file lives under adapters/ — a canonical source root — so every
 * user source the Creator project compiles resolves inside
 * firmware/core|ports|gen or this adapter directory; only Creator-
 * managed files (TopDesign.cysch, firmware.cydwr, cyapicallbacks.h,
 * Generated_Source/) stay in firmware.cydsn/. The linker requires one
 * `main` symbol, not a file named main.c: firmware.cydsn/main.c was
 * folded here and deleted (arlobot-4uj).
 */
#include <string.h>

#include "project.h"

#include "app.h"
#include "encoder_hw.h"
#include "fault_wdt.h"
#include "link_usbuart.h"
#include "motor_hw.h"
#include "nvm_eeprom.h"
#include "time.h" /* ports/time.h: time_ms() for the LED heartbeat deadline */
#include "time_tick.h"

/* ports/fault.h: declares fault_reset_cause and fault_marker_take used by
 * the boot-cause classification below (arlobot-kalu.1: the NVRAM adapter
 * takes no feed hook — nvm_wdt_feed forwards to fault_wdt_feed directly). */
#include "fault.h"

/* arlobot-a4r: startup timing sweep of arlo_sincos (DWT cycle counter).
 * Set to 0 to restore the bare stub; see sincos_bench.h. */
#define ARLO_SINCOS_BENCH 0

#if ARLO_SINCOS_BENCH
/* Plain include: ..\adapters is on the Creator include path. */
#include "sincos_bench.h"
#endif

/* --- App identity and boot seeds (bead arlobot-6s6k) --------------------
 * The sim's twin values live in adapters/sim/main.c; the PSoC seeds come
 * from the frozen ROM defaults in gen/arlobot_codec.c (protocol §7): the
 * pid and lim initial values and the kin geometry the odometer and the
 * cps conversions divide by (kin.cpr must never be zero — app.c has a
 * live division by it). The live config store overrides the pid and lim
 * keys at runtime once config.c and nvmcore.c are integrated (cycles
 * 5/7). */
#define PSOC_FW_MAJOR 0U
#define PSOC_FW_MINOR 0U
#define PSOC_FW_PATCH 0U
/* HELLO_ACK.max_sample_hz: the protocol telemetry cap is 100 Hz (§4). */
#define PSOC_MAX_SAMPLE_HZ 100U
/* board_id is the CRC32 of the PSoC 96-bit unique ID (protocol §2, E129),
 * derived at every boot from CyGetUniqueId(). The spec does not pin the
 * CRC32 variant and the host treats board_id as an opaque identity (tune
 * run-dir names), so this uses the standard reflected CRC-32/ISO-HDLC
 * (poly 0xEDB88320, init/final XOR 0xFFFFFFFF — the zlib crc32) over the
 * 12 unique-ID bytes in word order, LSB of each word first. That is all
 * §2 requires: stable per board, distinct across boards. */
static uint32_t psoc_board_id(void) {
    uint32 uid[3];
    uint32_t crc = 0xFFFFFFFFU;
    size_t w;
    size_t b;
    unsigned bit;

    CyGetUniqueId(&uid[0]);
    for (w = 0U; w < 3U; w++) {
        for (b = 0U; b < 4U; b++) {
            crc ^= (uid[w] >> (8U * b)) & 0xFFU;
            for (bit = 0U; bit < 8U; bit++) {
                crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320UL) : (crc >> 1);
            }
        }
    }
    return ~crc;
}

/* Legacy reference-firmware gains (already wheel-cps domain: the
 * reference ran its wheel PID in cps) + the board kinematics the
 * m/s -> cps setpoint conversion needs (same values as psoc_odom_params). */
static const arlo_pid_params_t psoc_pid_params = {
    2.95f, 2.8f, 0.525f, 2.9f, 2.72f, 0.53f, 0.3968f, 0.0775f, 2000.0f,
};
static const arlo_pid_limits_t psoc_pid_limits = {1.0f, 3.0f, 1.0f, 3.0f};
static const arlo_odom_params_t psoc_odom_params = {0.0775f, 0.3968f, 2000.0f};

static arlo_app_t s_app;

/* Activity LED heartbeat (CY8CKIT-059 blue user LED, Pin component LED on
 * P2.1): 1 Hz blink = 500 ms on / 500 ms off, driven by the ms clock in
 * the superloop (never CyDelay — see the loop comment). */
#define LED_BLINK_MS 500U
static uint32_t s_led_next_ms;
static unsigned s_led_on;

int main(void) {
    CyGlobalIntEnable; /* Enable global interrupts. */

    /* Place your initialization/startup code here (e.g. MyInst_Start()) */

    /* F2 boot table (safety §3 order, mapping doc Q6): clocks → pins
     * (verify relay low) → motor_hw_boot() → encoders → 1 kHz tick → WDT
     * enable → NVRAM load → link up. The motor and encoder rows land
     * today (beads arlobot-v1o.2.1, arlobot-v1o.2.2): motor_hw_boot()
     * starts both HB-25 PWMs and writes the 1500 µs center compare
     * before anything else can move, then encoder_hw_boot() starts the
     * 1 MHz QuadDec sample clock and both decode counters (mapping §10).
     * time_boot() (arlobot-9ate) then starts the 1 kHz SysTick ms clock
     * that all later timing policy rows depend on, and fault_wdt_boot()
     * (arlobot-j8og) brings up the fault/watchdog seam: RESC reset-cause
     * decode, the DLVI latch, and the WDT itself — skipped while a
     * debugger is attached (DHCSR check), so single-step verification
     * stays reset-free but standalone runs are guarded. The clock/pin init
     * rows insert ABOVE this block and the remaining rows below as their
     * F2 slices land.
     *
     * nvm_eeprom_init() (arlobot-6tgc) powers the emulated-EEPROM block
     * after the fault seam is up (safety §3: NVRAM rows sit after WDT
     * enable). The NVRAM adapter takes no feed hook (arlobot-kalu.1): the
     * core owns the row loops and feeds through nvm_wdt_feed (ports/nvm.h),
     * which forwards straight to fault_wdt_feed (mapping §9.5).
     * link_usbuart_boot() is LAST, after NVRAM
     * init, per mapping §11.3 — it only starts enumeration and never
     * blocks on the host. */
    motor_hw_boot();
    encoder_hw_boot();
    time_boot();
    fault_wdt_boot();
    nvm_eeprom_init();
    link_usbuart_boot();

    /* The app proper (bead arlobot-6s6k): arlo_app_init runs the whole
     * boot sequence (modectl/pid/config/nvm/session/framing/safety) over
     * the bound adapters — nvm_ops NULL binds the ports/nvm.h globals
     * that nvm_eeprom.c implements, so the core reads the same emulated
     * EEPROM the boot table initialized. */
    {
        arlo_app_cfg_t cfg;
        memset(&cfg, 0, sizeof cfg);
        cfg.board_id = psoc_board_id();
        cfg.fw_major = PSOC_FW_MAJOR;
        cfg.fw_minor = PSOC_FW_MINOR;
        cfg.fw_patch = PSOC_FW_PATCH;
        cfg.git_hash = "psoc5"; /* build stamp lands with the release tooling */
        cfg.build_date = 0U;
        cfg.caps = 0U; /* not the sim; CAL_TABLES_PRESENT is derived at boot */
        cfg.max_sample_hz = PSOC_MAX_SAMPLE_HZ;
        cfg.nvm_ops = NULL;
        cfg.pid_params = &psoc_pid_params;
        cfg.pid_limits = &psoc_pid_limits;
        cfg.odom_params = &psoc_odom_params;
        arlo_app_init(&s_app, &cfg);
    }

    /* Boot-cause classification (safety §2/§5): the fault seam booted
     * before the app, so translate what it learned into the one boot
     * code the core latches (arlo_safety_boot_latch + modectl mirror so
     * the rebooted app stays IDLE-blocked). Priority is marker-first
     * via fault_wdt_boot_code(): the §2 hard-fault pattern always
     * produces a WDT reset AND the hard-fault marker together, so the
     * marker owns the code (3) and only a bare WDT boot reports 2.
     * Markers are taken unconditionally so each reports on exactly one
     * boot. A brownout cause has no v0 fault code (§5 taxonomy stops at
     * 4/6) and boots clean. */
    {
        const bool marker_hard = fault_marker_take(FAULT_MARKER_HARD_FAULT);
        const bool marker_nvm = fault_marker_take(FAULT_MARKER_NVM_ERASE_FAILED);
        const uint16_t cause_code =
            fault_wdt_boot_code(fault_reset_cause(), marker_hard, marker_nvm);
        if (cause_code != 0U) {
            arlo_safety_boot_latch(&s_app.safety, cause_code);
            arlo_modectl_set_fw_fault(&s_app.modectl, 1U);
        }
    }

#if ARLO_SINCOS_BENCH
    /* Readback: live-watch `arlo_bench` in the debugger; trust the fields
     * only once arlo_bench.ready == 0xA4B7C0DE. */
    arlo_sincos_bench();
#endif

    /* The superloop (app.h contract, mapping §11.3): service the USB CDC
     * link first (config edges → link_up/link_down, then the ring pumps),
     * then arlo_app_step(): it drains link_read into the framing reader
     * and runs the 20 ms control tick when due. The loop spins freely —
     * the tick is deadline-based inside step(), and the WDT debug-skip
     * (fault_wdt_boot) keeps single-stepping safe.
     *  - step() returning 1 means RESET/NVM_ERASE committed: the ACK is
     *    already on the wire (the core drains it before reporting, C21),
     *    so the loop takes the boot code and performs a PHYSICAL reset
     *    (fault_wdt_reboot → CySoftwareReset, never returns): every
     *    peripheral resets and the USB link severs with it, so the boot
     *    table above runs as the natural boot sequence. The software
     *    reset cause classifies to boot code 0 — the §5 RESET-only latch
     *    clear — and an erase-failure code 6 rides the .noinit marker
     *    across the reset (marker-first classification). The severed
     *    link forces a newcomer to HELLO again.
     *  - a sticky tx_error means a link_write_all returned DEAD (no link /
     *    peer gone): the contract is to drop the client, same sever path.
     *    Backpressure (DROPPED) never sets it — the session survives and
     *    telemetry resumes when the host drains (protocol §1). */
    for (;;) {
        link_usbuart_event_t ev = link_usbuart_service();
        if (ev == LINK_USBUART_UP) {
            arlo_app_link_up(&s_app);
        } else if (ev == LINK_USBUART_DOWN) {
            arlo_app_link_down(&s_app);
        }

        if (arlo_app_step(&s_app) == 1) {
            uint16_t boot_code = 0U;
            (void)arlo_app_take_reboot(&s_app, &boot_code);
            fault_wdt_reboot(boot_code); /* never returns */
        }
        if (arlo_app_take_tx_error(&s_app)) {
            arlo_app_link_down(&s_app);
        }

        /* Activity LED heartbeat (CY8CKIT-059 blue user LED, P2.1):
         * 1 Hz blink (500 ms on / 500 ms off) driven by the ms clock,
         * never CyDelay — a blocking blink would starve the 20 ms
         * control tick and the link drain, and would bite once the
         * real WDT (200 ms window) lands. Deadline pattern matches
         * arlo_app_step(): re-prime from now, so a paused debugger
         * never produces a blink burst. */
        {
            uint32_t now = time_ms();
            if ((int32_t)(now - s_led_next_ms) >= 0) {
                s_led_on = s_led_on ? 0U : 1U;
                LED_Write(s_led_on ? 1U : 0U);
                s_led_next_ms = now + LED_BLINK_MS;
            }
        }
    }
}

/* [] END OF FILE */
