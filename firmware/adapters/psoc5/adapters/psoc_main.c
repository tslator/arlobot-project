/* psoc_main.c — PSoC 5LP boot translation unit (entry point).
 *
 * This is the composition root for the PSoC target, the twin of the sim's
 * adapters/sim/main.c: it owns only machine glue, while the whole
 * superloop policy lives in core/app.c (arlo_app_init / arlo_app_step /
 * arlo_app_boot). F2 turns the stub loop below into the real boot table:
 * bind the port adapters in this directory (motor PWM/relays, QuadDec
 * encoders, SysTick time_ms, USBUART link, EEPROM nvm ops, WDT) in the
 * safety §3 order, then drive the app contract (arlobot-4uj / arlobot-9r6).
 *
 * The file lives under adapters/ — a canonical source root — so every
 * user source the Creator project compiles resolves inside
 * firmware/core|ports|gen or this adapter directory; only Creator-
 * managed files (TopDesign.cysch, firmware.cydwr, cyapicallbacks.h,
 * Generated_Source/) stay in firmware.cydsn/. The linker requires one
 * `main` symbol, not a file named main.c: firmware.cydsn/main.c was
 * folded here and deleted (arlobot-4uj).
 */
#include "project.h"

#include "encoder_hw.h"
#include "fault_wdt.h"
#include "motor_hw.h"
#include "time_tick.h"

/* arlobot-a4r: startup timing sweep of arlo_sincos (DWT cycle counter).
 * Set to 0 to restore the bare stub; see sincos_bench.h. */
#define ARLO_SINCOS_BENCH 0

#if ARLO_SINCOS_BENCH
/* Plain include: ..\adapters is on the Creator include path. */
#include "sincos_bench.h"
#endif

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
     * (arlobot-6toi) initializes the fault/watchdog seam — a
     * hardware-free stub until arlobot-j8og, so no WDT can bite during
     * single-step verification. The clock/pin init
     * rows insert ABOVE this block and the remaining rows below as their
     * F2 slices land. */
    motor_hw_boot();
    encoder_hw_boot();
    time_boot();
    fault_wdt_boot();

#if ARLO_SINCOS_BENCH
    /* Readback: live-watch `arlo_bench` in the debugger; trust the fields
     * only once arlo_bench.ready == 0xA4B7C0DE. */
    arlo_sincos_bench();
#endif

    for (;;) {
        /* Place your application code here. */
    }
}

/* [] END OF FILE */
