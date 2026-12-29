For your CY8C5888LTI-LP097, the important distinction is that the PSoC 5LP has both automatic power-supply reset circuitry and configurable low-voltage monitors.

The device's specified operating range is 1.71 V to 5.5 V, but 1.71 V is not necessarily the voltage at which a reset occurs.

1. Types of voltage protection
Circuit	Function	Threshold
IPOR (Initial Power-On Reset)	Holds the device in reset during initial power-up	Hardware-defined
PRES (Precision Reset)	Monitors supply voltage to protect operation	Hardware-defined
ALVI (Analog Low-Voltage Interrupt)	Detects low VDDA	Programmable
DLVI (Digital Low-Voltage Interrupt)	Detects low VDDD	Programmable
AHVI (Analog High-Voltage Interrupt)	Detects excessive VDDA	Fixed trip level

Importantly, ALVI and DLVI can be configured to generate a device reset instead of an interrupt.

2. How the thresholds work

Illustrative voltage behavior, not actual trip-point specifications

The programmable warning/reset level should be chosen above the voltage where the application can no longer operate reliably.

For example, in a nominal 3.3 V system, you might want an early low-voltage indication before the supply falls below the minimum required by your peripherals.

However, the available ALVI/DLVI thresholds are discrete hardware settings, not arbitrary voltage values. Their exact selections and tolerances must come from the CY8C58LP datasheet.

3. Cypress documentation
CY8C58LP Family Datasheet: See section 6.3.1 and Table 6-5 for the low-voltage monitoring options.
PSoC 5LP Architecture TRM: Detailed reset and voltage-monitor configuration.
4. One question for your design

Is your CY8C5888LTI-LP097 powered from 3.3 V or 5 V?

That matters because we should choose an appropriate programmable reset threshold for your actual supply, rather than simply relying on the chip's absolute minimum operating voltage.