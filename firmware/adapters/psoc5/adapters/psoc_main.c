/* psoc_main.c — placeholder PSoC 5LP entry point (bead arlobot-v1o.1).
 *
 * F1 scaffold only: this gives the Creator project at least one
 * translation unit flowing through the sync pipeline (it lands in
 * ../src/adapters/ via sync-manifest.json). F2 replaces it with the real
 * boot sequence: clock/Pin/peripheral init, then the core superloop,
 * following the safety-spec init order and the watchdog feed gating.
 */

int main(void);

int main(void) {
    for (;;) {
        /* F2: start peripherals, then run the core superloop here. */
    }
}
