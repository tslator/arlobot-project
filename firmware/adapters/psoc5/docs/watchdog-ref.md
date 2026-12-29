For your CY8C5888LTI-LP097, using PSoC Creator 4.4, the hardware watchdog is controlled through the Cypress system APIs. You do not need to add a watchdog component to TopDesign.cysch.

The two primary functions are:

CyWdtStart() to initialize and enable the watchdog.
CyWdtClear() to service it before the timeout expires.
1. Initialize the watchdog

In your main.c:

#include "project.h"

int main(void)
{
    CyGlobalIntEnable;

    // Start the hardware watchdog
    CyWdtStart(CYWDT_1024_TICKS,
               CYWDT_LPMODE_NOCHANGE);

    for (;;)
    {
        // Execute application logic
        Application_Run();

        // Service watchdog
        CyWdtClear();
    }
}


With CYWDT_1024_TICKS, Cypress documents a watchdog timeout of approximately 2.048 to 3.072 seconds.

If the application fails to call CyWdtClear() before the timeout, the watchdog resets the device.

2. Important hardware behavior

Once you call CyWdtStart():

The watchdog is enabled.
Its timeout configuration is locked.
Firmware cannot disable it or change its configuration until the device resets.

This is intentional. It prevents malfunctioning firmware from disabling the watchdog.

3. Service it only when the application is healthy

For a fault-tolerant design, I recommend avoiding unconditional watchdog servicing in a timer interrupt.

Instead, service the watchdog from your main application control loop, after verifying that critical processing has completed successfully.

For example:

for (;;)
{
    bool inputs_ok = ProcessInputs();
    bool control_ok = RunControlLogic();
    bool outputs_ok = UpdateOutputs();

    if (inputs_ok && control_ok && outputs_ok)
    {
        CyWdtClear();
    }
}


This ensures that the watchdog is serviced only when the application's critical functions are operating as expected.

4. Test the watchdog
Program the device with watchdog initialization enabled.
Temporarily remove or disable the CyWdtClear() call.
Run the firmware.
Verify that the device resets after the watchdog timeout.
Restore watchdog servicing.

For testing, use a GPIO or retained reset-cause information to distinguish watchdog resets from normal startup.

5. Cypress reference

Using the Watchdog Timer to Reset PSoC 3/5LP

This is the original Cypress knowledge-base article documenting the exact APIs and timeout example above.

One architectural recommendation: Since you're using a ports-and-adapters design, I would put CyWdtStart() and CyWdtClear() in your PSoC-specific adapter layer and expose platform-independent functions such as Watchdog_Init() and Watchdog_Service() to your application core.