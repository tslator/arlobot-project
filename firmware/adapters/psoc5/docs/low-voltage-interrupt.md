For your CY8C5888LTI-LP097 using PSoC Creator 4.4, Cypress has an application note with an actual low-voltage interrupt example project.

Best reference: Cypress AN54460

Download AN54460: PSoC 3 and PSoC 5LP Interrupts (PDF)

Go directly to Section 4.3, LVD Interrupt Project, page 15. This application note explicitly supports PSoC Creator 4.1 Update 1 and later, making it applicable to your 4.4 environment.

Configuration procedure
Open your PSoC Creator project.
Decide which supply you want to monitor:
DLVI: Digital supply, VDDD.
ALVI: Analog supply, VDDA.
Configure the appropriate low-voltage detector for interrupt operation, rather than reset operation.
Select a supported voltage trip threshold from the CY8C58LP datasheet.
Register an interrupt service routine for the voltage-monitor interrupt source.
Enable global interrupts and the voltage-monitor interrupt.
In the ISR, record the fault and perform only time-critical actions. Handle more substantial shutdown or recovery logic in the main application.

The PSoC 5LP voltage-monitor hardware supports programmable analog and digital low-voltage thresholds, and both monitors can be configured for interrupts or resets.

Recommended implementation pattern
#include "project.h"

static volatile uint8 lowVoltageDetected = 0u;

/* Called by the configured LVD interrupt */
CY_ISR(LowVoltage_ISR)
{
    lowVoltageDetected = 1u;

    /* Acknowledge the hardware interrupt here */
}


Then, in your application loop:

if (lowVoltageDetected != 0u)
{
    lowVoltageDetected = 0u;
    HandleLowVoltage();
}


This illustrates the ISR-to-application pattern, not a complete compilable LVD configuration. The detector setup, ISR registration, and interrupt acknowledgment must use the PSoC 5LP-specific APIs documented in the reference guide.

Important: Do not use the newer Cy_LVD_* Peripheral Driver Library APIs intended for other PSoC families as a substitute for the PSoC Creator 4.4 cy_boot APIs.

For the exact function signatures, use the PSoC 3/PSoC 5LP System Reference Guide.

One detail I need to give you a complete, compilable configuration: Are you monitoring VDDD or VDDA?