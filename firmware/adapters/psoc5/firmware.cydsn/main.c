/* ========================================
 *
 * Copyright YOUR COMPANY, THE YEAR
 * All Rights Reserved
 * UNPUBLISHED, LICENSED SOFTWARE.
 *
 * CONFIDENTIAL AND PROPRIETARY INFORMATION
 * WHICH IS THE PROPERTY OF your company.
 *
 * ========================================
*/
#include "project.h"

/* arlobot-a4r: startup timing sweep of arlo_sincos (DWT cycle counter).
 * Set to 0 to restore the bare stub; see adapters/sincos_bench.h. */
#define ARLO_SINCOS_BENCH 1

#if ARLO_SINCOS_BENCH
/* Relative path: firmware.cydsn is not on the include path for
 * adapters/ headers (core/gen/ports only). */
#include "../adapters/sincos_bench.h"
#endif

int main(void)
{
    CyGlobalIntEnable; /* Enable global interrupts. */

    /* Place your initialization/startup code here (e.g. MyInst_Start()) */

#if ARLO_SINCOS_BENCH
    /* Readback: live-watch `arlo_bench` in the debugger; trust the fields
     * only once arlo_bench.ready == 0xA4B7C0DE. */
    arlo_sincos_bench();
#endif

    for(;;)
    {
        /* Place your application code here. */
    }
}

/* [] END OF FILE */
