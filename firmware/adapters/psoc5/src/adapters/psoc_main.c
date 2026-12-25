/* psoc_main.c — placeholder PSoC 5LP entry point.
 *
 * This placeholder gives the PSoC Creator project at least one
 * translation unit flowing through the sync pipeline: the sources under
 * adapters/ are copied into src/adapters/ via sync-manifest.json, and
 * the Creator project builds the synced copy. The real boot sequence
 * will replace it: clock, pin, and peripheral init, then the core
 * superloop, following the init order and the watchdog feed gating in
 * docs/specs/safety-v0.md.
 */

/* Placeholder entry point: spins forever so the synced tree links.
 *
 * Returns: never. Side effects: none. Precondition: called by the
 * PSoC 5LP C startup code after reset.
 */
int main(void) {
    for (;;) {
        /* Placeholder: peripheral startup and the core superloop will run here. */
    }
}
