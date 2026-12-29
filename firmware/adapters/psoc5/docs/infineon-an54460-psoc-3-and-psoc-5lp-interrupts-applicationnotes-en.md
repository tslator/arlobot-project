**AN54460** 

# **PSoC 3 and PSoC 5LP Interrupts** 

**Author: Vivek Shankar Kannan Associated Project: Yes Associated Part Family: All PSoC 3 and PSoC 5LP families Software Version: PSoC Creator™ 4.1 Update 1 and higher [Related Application Notes: AN90799, AN90833, AN60630, AN89610](http://www.cypress.com/?rID=95069)** 

**To get the latest version of this application note, or the associated project file, please [visit http://www.cypress.com/AN54460.](http://www.cypress.com/?rID=38267&source=an54460)** 

AN54460 explains the interrupt architecture in PSoC<sup>®</sup> 3 and PSoC 5LP, and its configuration in PSoC Creator™ IDE with the help of example projects. Advanced interrupt topics such as handling re-entrant functions, interrupt code optimization, interrupt latency, and debug techniques are also explained. 

# **Contents** 

- 1 Introduction .................................................................. 1 

- 2 PSoC Interrupt Architecture ......................................... 2 2.1 PSoC Interrupt Features ..................................... 2 

- 3 Interrupt Support in PSoC Creator ............................... 4 3.1 Interrupt Component Configuration ..................... 5 3.2 Interrupt Priority Configuration ............................ 7 

- 4 Interrupt Projects ......................................................... 7 4.1 Simple Interrupt Project ...................................... 7 4.2 PICU Interrupt Project ....................................... 11 4.3 LVD Interrupt Project ........................................ 15 4.4 SysTick Interrupt Project ................................... 18 

- 5 Advanced Interrupt Topics ......................................... 19 5.1 Optimizing Interrupt Code ................................. 19 5.2 Interrupt Component APIs................................. 20 

|5.3 Interrupts and Other Components .................... 21|
|---|
|5.4 Interrupt Latency ............................................... 21|
|5.5 Debugging ........................................................ 21|
|5.6 Unsupported Fixed Function Interrupts ............. 22|
|5.7 Forcing Interrupt Vector Number ...................... 23|
|6 Summary ................................................................... 25|
|6.1 Project Summary .............................................. 25|
|A Interrupt Sources in PSoC ......................................... 26|
|B Re-Entrant Functions in PSoC 3 ............................... 28|
|B.1 Re-Entrancy in Keil C51 Compiler .................... 28|
|B.2 Re-entrancy Support in PSoC Creator .............. 28|
|B.3 Determining Re-entrant Functions .................... 30|
|7 Document History ...................................................... 32|
|Worldwide Sales and Design Support ............................. 33|

# **1 Introduction** 

Interrupts are an important part of any embedded application. They free the CPU from having to continuously poll for the occurrence of a specific event and, instead, notify the CPU only when that event occurs. In system-on-chip (SoC) architectures such as PSoC, interrupts are frequently used to communicate the status of on-chip peripherals to the CPU. 

AN54460 introduces you to the PSoC3 and PSoC 5LP interrupt architectures. It also shows how interrupts are supported in the PSoC Creator IDE, the development tool for these PSoC devices. Advanced interrupt concepts are explained in detail. Several example projects are attached to this application note to demonstrate various interrupt use cases. 

This application note assumes that you know at least the basics of how to use the PSoC Creator IDE. If you are new [to PSoC Creator, see the PSoC Creator home page. You can also refer to the application notes – AN54181 - Getting](http://www.cypress.com/?id=2494&source=an86526) [Started with PSoC 3 and](http://www.cypress.com/?rID=39157) [AN77759 - Getting Started with PSoC 5LP](http://www.cypress.com/?rID=60890) - which introduce the PSoC 3 and PSoC 5LP devices respectively, and the IDE tool using simple projects. 

Application notes explaining the interrupt architectures of other PSoC product families are also available. Refer to application notes - [AN90799 – PSoC 4 Interrupts and](http://www.cypress.com/?rID=95069) [AN90833 – PSoC 1 Interrupts – which are respectively the](http://www.cypress.com/?rID=91487) PSoC 4 and PSoC 1 counterparts of this application note. 

Document No. 001-54460 Rev. *K 

1 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

# **2 PSoC Interrupt Architecture** 

This section gives an overview of the interrupt architectures in PSoC 3 and PSoC 5LP. Figure 1 shows a simplified block diagram: 

Figure 1. PSoC 3, PSoC 5LP Interrupt Architecture 

*[figure omitted]*

There are 32 interrupt lines – int[0] to int[31] – in PSoC 3, PSoC 5LP. Each interrupt line can be assigned one of eight priority levels (0 to 7), where 0 is the highest priority. Each interrupt line is assigned an interrupt vector address, which refers to the starting address of the interrupt code. The CPU branches to this address after receiving an interrupt request. The interrupt code is referred to as the Interrupt Service Routine (ISR). 

The interrupt controller acts as the interface between the interrupt lines and the CPU. It sends the interrupt vector address of an interrupt line to the CPU along with the interrupt request signal. The interrupt controller also receives acknowledgement signals from the CPU on interrupt entry and exit conditions. The interrupt controller resolves interrupt priority in the case of requests from multiple interrupt lines. 

[For more detailed information on the operation of interrupts, refer to the PSoC 3, or PSoC 5LP Technical Reference](http://www.cypress.com/documentation/technical-reference-manuals/psoc-3-architecture-trm) [Manual (TRM).](http://www.cypress.com/documentation/technical-reference-manuals/psoc-5lp-architecture-trm) 

## **2.1 PSoC Interrupt Features** 

PSoC 3, and PSoC 5LP provide the following enhanced interrupt features that are not supported by other traditional microcontrollers: 

- <sup>**Configurable Interrupt Vector Address:**With PSoC you can dynamically configure the interrupt vector</sup> address. The CPU execution can be directly branched to any ISR code when the interrupt occurs. This reduces interrupt execution latency in PSoC compared to traditional microcontrollers. 

   - In traditional microcontrollers, the interrupt vector address is fixed for each interrupt line. Typically, a “JUMP” instruction is placed in that fixed address to branch the CPU execution to the actual ISR code. 

- <sup>**Flexible Interrupt Sources:**In traditional microcontrollers, the interrupt source is hard-wired to each interrupt</sup> line. PSoC gives you the flexibility to choose the interrupt source for each interrupt line. This flexible architecture enables any digital signal to be configured as an interrupt source. 

PSoC devices support both level-triggered and edge-triggered interrupts. The classification of an interrupt as level or edge triggered is based on the interrupt signal generated by the interrupt source. Figure 2 and Figure 3 show how level triggered and edge triggered interrupts operate. 

Figure 2. Level Triggered Interrupts 

*[figure omitted]*

Document No. 001-54460 Rev. *K 

2 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

Figure 3. Edge Triggered Interrupts 

*[figure omitted]*

Assuming that the interrupt line is initially inactive (logic low), the following sequence of events explains how leveltriggered and edge-triggered interrupts are handled: 

- <sup>On a rising edge event on the interrupt line, the interrupt controller registers the interrupt request. The interrupt</sup> line is now in the pending state, which refers to interrupts whose requests have not yet been serviced by the CPU. 

- <sup>The interrupt controller then sends the interrupt vector address along with the interrupt request signal to the CPU.</sup> When the CPU starts executing the ISR of the interrupt line, the pending state of the interrupt line is cleared. 

- <sup>For level-triggered interrupts: If after completing the ISR the interrupt line is still high, the interrupt line becomes</sup> pended and the ISR is executed again, as Figure 2 shows. The ISR is continually executed as long as the interrupt line is high. 

- <sup>For edge-triggered interrupts: If while the ISR is being executed one or more rising edges on that interrupt line</sup> occur, they are logged as a single pending request. The pending interrupt is serviced again after the current ISR execution is complete, as Figure 3 shows. 

Edge-triggered interrupts are pulse signals and so are often called pulse interrupts. The minimum pulse width for an edge triggered interrupt is one bus clock cycle. PSoC has rising edge detect logic to ensure that the interrupt is triggered once on a rising edge. This feature is explained in the next section. 

Each of the interrupt lines can be driven by one of three interrupt sources, as Figure 4 shows. Multiplexer logic selects the source for each interrupt line. 

Figure 4. Interrupt Sources in PSoC 3 and PSoC 5LP 

*[figure omitted]*

The interrupt sources are described in detail as follows: 

### **2.1.1 Fixed Function Interrupt Sources** 

These are the predefined set of interrupt sources from the on-chip peripherals. Examples of these include the interrupt signals from the fixed function timers, counters, Port Interrupt Control Unit (PICU), and so on. See Appendix A for the list of interrupt sources in PSoC 3, PSoC 5LP devices. 

Most of the fixed function interrupt sources are level interrupts. For these interrupts the peripheral's status register must be read in the ISR, for two reasons: 

1. The status register tells what condition generated the interrupt. For example, in the case of a PICU interrupt, each bit of the PICU status register corresponds to a port pin. 

2. Reading the status register clears the status bits, which brings the interrupt line back low. If the status register is not read in the ISR, the ISR is executed continuously. 

Document No. 001-54460 Rev. *K 

3 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

### **2.1.2 DMA nrq Interrupt Source** 

Each direct memory access (DMA) channel in PSoC 3 and PSoC 5LP generates a pulse signal on the completion of a DMA transfer operation. This transfer complete signal (referred to as the _nrq_ signal) can be used to trigger an interrupt after the DMA data transfer is complete. This is an edge-triggered interrupt. 

### **2.1.3 UDB Interrupt Sources** 

Any digital signal can be configured as an interrupt source by routing it through the digital system interconnect (DSI). These sources are broadly referred to as UDB interrupt sources because most of these interrupt sources are from the universal digital blocks (UDBs) in PSoC. The UDB is the basic building block for configurable digital peripherals, such as UART, SPI, I2C, timers, counters, and PWMs. 

The fixed function interrupt sources can also be routed through the DSI interface, as well as the dedicated routes shown in Figure 4 on page 3. 

There are two paths that exist for the UDB interrupt sources. 

1. The first path is a direct connection of the UDB interrupt source to the interrupt line - see Direct Path in Figure 4 on page 3. This is used for level triggered UDB interrupts, for example by communication peripherals such as UART and SPI to indicate that a data buffer has data to be read. 

2. The second option is to pass the UDB interrupt source through the Rising Edge Detect logic, as Figure 4 shows. Figure 5 shows how a rising edge signal from the UDB interrupt source is converted to a pulse signal. This feature is used for interrupt sources that should be edge-triggered. 

Figure 5. Edge Triggered UDB Interrupt Source 

*[figure omitted]*

We have reviewed the PSoC interrupt features and how they work. The following sections explain how the PSoC Creator IDE makes it easy to use PSoC interrupts. 

# **3 Interrupt Support in PSoC Creator** 

PSoC Creator supports interrupts by providing them as a Component. The Interrupt Component is available under the **System** tab in the Component Catalog window, as Figure 6 shows. Each instance of the Interrupt Component uses one interrupt line. In the project schematic, connect an interrupt source (in this example a Pin Component) to the Interrupt Component. 

Document No. 001-54460 Rev. *K 

4 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

*[figure omitted]*

Figure 6. PSoC Creator Interrupt Component 

*[figure omitted]*

## **3.1 Interrupt Component Configuration** 

Figure 7 shows the Interrupt Component configuration dialog. Use the InterruptType parameter to configure the multiplexer (see Figure 4 on page 3) for the interrupt source. 

Figure 7. Interrupt Component Configuration 

*[figure omitted]*

Details for the InterruptType parameter are as follows. 

- <sup>**DERIVED:**For this option, PSoC Creator configures the multiplexer based on the type of the interrupt source:</sup> <sup>For digital output signals from the fixed function blocks (seeAppendix A) the interrupt source is directly</sup> connected to the interrupt controller. Either the dedicated connection for the interrupt source or the direct path through the DSI interface is used, as Figure 8 shows (see also Figure 4). 

Document No. 001-54460 Rev. *K 

5 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

Figure 8. Derived Interrupt Routing for Fixed Function Blocks in PSoC 3 and PSoC 5LP 

*[figure omitted]*

- <sup>If the interrupt source is the DMA nrq signal, the dedicated path for the DMA nrq interrupt source is</sup> selected, as Figure 9 shows (see also Figure 4). Figure 9. Derived Interrupt Routing for DMA, PSoC 3 and PSoC 5LP 

*[figure omitted]*

- <sup>For any other interrupt source such as UDB-based Components, or other digital signals, the rising edge</sup> option of the DSI interface is selected and the interrupt source is treated as an edge-triggered interrupt, as Figure 10 shows (see also Figure 4 and Figure 5). 

   - Figure 10. Derived Interrupt Routing for UDB Components, PSoC 3 and PSoC 5LP 

*[figure omitted]*

- <sup>**RISING_EDGE:**This option routes the interrupt source signal through the rising edge detect path, asFigure 10</sup> shows. Select this option for interrupt sources that you want to be edge-triggered. 

- <sup>**LEVEL:**This option routes the interrupt source through the direct path in the DSI interface, as Figure 8 on page 6</sup> shows. Select this option for interrupt sources that you want to be level-triggered, for example UDB-based Components such as UART, SPI, timer, counter, and PWM. 

**Note:** Select only the LEVEL option for interrupts generated by UDB-based components such as UART and SPI. The reason is that these components generate a level interrupt to indicate the UDB FIFO buffer status signal. The FIFO buffer, which is 4 bytes deep, is used to temporarily store data to be transmitted (Tx FIFO) or received (Rx FIFO). 

For an Rx FIFO, the FIFO status signal is high as long as there is at least one byte of data to be read by the CPU. If the DERIVED or RISING_EDGE option is selected, the interrupt is triggered only once even if more than one byte is in the buffer. If the ISR is written such that only one byte is read each time the interrupt occurs, additional data in the buffer may be lost. 

Document No. 001-54460 Rev. *K 

6 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

*[figure omitted]*

## **3.2 Interrupt Priority Configuration** 

The design wide resources window ( _project_name.cydwr_ ) of the PSoC Creator project has an **Interrupts** tab, which displays the names, priorities and interrupt vector numbers of all of the interrupts in use, as Figure 11 shows. 

Figure 11. **Interrupt** Tab in _cydwr_ Window 

*[figure omitted]*

Use the _cydwr_ window to change the priority of an interrupt. Remember that 0 has the highest priority, and 7, the lowest priority. The interrupt vector number for each Interrupt Component is automatically allocated by PSoC Creator when the project is built. 

The vector number is generally selected by PSoC Creator automatically, but can be manually changed. See Forcing Interrupt Vector Number for details. 

# **4 Interrupt Projects** 

Four PSoC Creator projects are provided as part of this application note that demonstrate basic interrupt, Port Interrupt Control Unit (PICU), Low Voltage Detect (LVD), and SysTick interrupts in PSoC 3 and PSoC 5LP. Note that SysTick is a feature of the Cortex-M3 CPU and is not available in PSoC 3. 

## **4.1 Simple Interrupt Project** 

This section guides you through a step by step procedure to create a simple interrupt-based PSoC Creator project. A completed version of this project, named _A_InterruptExample_ , is attached to this application note. 

The objective of this project is to generate a periodic interrupt to toggle a pin (and thus blink an LED) at a desired frequency. The frequency is determined by a Clock Component and a Timer Component. Figure 12 shows the project schematic (developed for the Cypress development kit [CY8CKIT-030 /](http://www.cypress.com/documentation/development-kitsboards/cy8ckit-030-psoc-3-development-kit) [CY8CKIT-050). The project can be easily](http://www.cypress.com/documentation/development-kitsboards/cy8ckit-050-psoc-5lp-development-kit) [adapted to other kits as explained in the Knowledge Base Article - Migrating project from CY8CKIT-001 to CY8CKIT-](http://www.cypress.com/?id=4&rID=51598) [030 or CY8CKIT-050.](http://www.cypress.com/?id=4&rID=51598) 

Document No. 001-54460 Rev. *K 

7 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

*[figure omitted]*

Figure 12. Schematic for Project _A_InterruptExample_ 

*[figure omitted]*

The Timer Component is a down counter, and the terminal count refers to the condition when the timer has reached its minimum value (zero). On the terminal count, the timer is reloaded with the period value and counting continues. An interrupt can be generated every time the terminal count condition occurs. 

The interrupt output from the Timer Component is connected to an Interrupt Component. The digital output pin LED1 is toggled by the ISR code each time the Timer terminal count event occurs. 

The interrupt frequency is controlled by the timer_clock frequency and the Timer Period; configure the Timer Component as Figure 13 shows. For a 1-KHz timer_clock frequency and a period of 1000, the terminal count condition is reached once a second. Check the “Interrupt on TC” box, and make sure that the Implementation is UDB. Leave all other parameters at their default settings. 

Figure 13. Timer Component Configuration 

*[figure omitted]*

The Timer Component datasheet states that the interrupt output remains asserted until the Timer status register is read. This implies that the interrupt is level-triggered. Configure the Interrupt Component such that the InterruptType is LEVEL, as Figure 7 on page 5 shows. 

You can leave the priority of the Interrupt Component at its default value (see Figure 11 on page 7) because there is only one interrupt in this project. 

Document No. 001-54460 Rev. *K 

8 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

### **4.1.1 Writing the Interrupt Service Routine** 

After the schematic is complete, go to the PSoC Creator menu Build > Generate Application. PSoC Creator generates the source files and header files for the Components used in the project. This includes a default interrupt service routine (ISR) for each Interrupt Component, in a corresponding source file. This ISR function has the name `CY_ISR(isr_name)` . You must write the ISR code in the placeholder inside the function, as well as add any relevant `#include` statements. 

In this project, the ISR code does two tasks: 

- <sup>Read the Timer status register to clear the interrupt source. The Timer Component header file must be included</sup> in the ISR source file. 

- <sup>Toggle the Pin Component to make the LED blink. The Pin Component header file must be included in the ISR</sup> source file. 

PSoC Creator provides a region in the beginning of the Interrupt source file for including the header files, as Code 1 shows: 

Code 1. Header Code in the ISR Source File 

```
/****************************************
*****
* Place your includes, defines and code
here
*****************************************
****/
/* `#START isr_1_intc` */
/* Timer component header file */
#include “Timer_1.h”
/* LED1 pin component header file */
#include “LED1.h”
/* `#END` */
```

The header code should be written only between the `#START` and `#END` lines. PSoC Creator preserves only the code written between these two lines during the build process. Any code that is written outside of these lines is deleted whenever the project is rebuilt. 

Code 2 shows the ISR code for this project. It is written in the placeholder region provided inside the ISR function. 

Code 2. ISR Code in the ISR Source File 

```
CY_ISR(isr_1_Interrupt)
{
    /* Place your Interrupt code here */
    /* `#START isr_1_Interrupt` */
    /* Read Timer status register to bring the interrupt
line low */
    Timer_1_ReadStatusRegister();
    /* Toggle the LED */
    LED1_Write(~LED1_Read());
    /* `#END` */
}
```

The ISR code should be written only between the `#START` and `#END` lines. PSoC Creator preserves only the code written between these two lines during the build process. Any code that is written outside of these lines is deleted whenever the project is rebuilt. 

Document No. 001-54460 Rev. *K 

9 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

### **4.1.2 Completing the Main Code** 

In the main code, the Components are initialized and started, as Code 3 shows: 

Code 3. Simple Interrupt Project _main.c_ 

`void main() void main() { /* Initialize the interrupt and timer*/ isr_1_Start(); Timer_1_Start(); CyGlobalIntEnable; /* enable Global interrupts */ for(;;) { /* Do nothing in the main loop; code to do something is in the ISR. */ }` } 

In Code 3, the macro `CYGlobalIntEnable` configures the interrupt controller to generate the interrupt request signal to the CPU, and also configures the CPU to accept the request signals. This macro is defined in the autogenerated file _CyLib.h_ , and it takes the appropriate definition based on the PSoC 3 or PSoC 5LP device family selected. Use this macro to ensure code portability across multiple compiler tool chains and device families. 

The `isr_1_Start()` function initializes and enables the _isr_1_ interrupt component. Specifically, it does the following: 

- <sup>Sets the interrupt vector address to the address of the default ISR function provided in the interrupt component</sup> source file 

- <sup>Configures the interrupt priority according to the priority value assigned in the cydwr window</sup> 

- <sup>Enables the interrupt</sup> 

### **4.1.3 Significance of Keyword CY_ISR** 

The interrupt source file defines the ISR function using the `CY_ISR` macro. Every compiler requires a specific function definition format to recognize a function as an ISR. The macro, defined in the auto-generated _cytypes.h_ file, provides an ISR definition format that is independent of the compiler. 

Similarly, the macro `CY_ISR_PROTO` declares an ISR function prototype. The declaration is in the header file of the interrupt component. For example, the interrupt component _isr_1_ has the following function prototype declaration in the header file _isr_1.h_ : 

```
CY_ISR_PROTO(isr_1_Interrupt);
```

This macro is also defined in _cytypes.h_ , and takes the appropriate definition depending on the compiler selected. 

This completes the simple interrupt based project. The same sequence of steps should be followed for any other interrupt based project. The following sections discuss some of the advanced features available for interrupts in PSoC Creator. 

Document No. 001-54460 Rev. *K 

10 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

*[figure omitted]*

## **4.2 PICU Interrupt Project** 

This is the second example project; it is attached to this application note as project _B_PICU_ . It explains the following topics: 

1. Use of Port Interrupt Control Unit (PICU), the interrupt associated with the digital input pins 

2. How to make a user defined function as an ISR instead of using the default ISR generated by PSoC Creator 

This project toggles a pin (and an LED) whenever a switch is _pressed_ , but NOT when it is released. To implement this feature correctly, a switch debounce function is included. Two switches are monitored and debounced, and each switch has a separate LED associated with it. There are many ways to implement these requirements; this project uses an interrupt based implementation. 

This project deals just with the interrupt-specific use of the GPIO pins in PSoC. To understand the GPIO configuration [features in detail with example projects, refer to the application note AN72382 – Using PSoC 3 and PSoC 5LP GPIO](http://www.cypress.com/?rID=57571) Pins. 

[This project was developed for the Cypress development kit CY8CKIT-001, but can be easily adapted to other kits as](http://www.cypress.com/?rID=37464) [explained in the Knowledge Base Article - Migrating project from CY8CKIT-001 to CY8CKIT-030 or CY8CKIT-050.](http://www.cypress.com/?id=4&rID=51598) 

### **4.2.1 PICU Interrupt** 

For detecting the switch press, use the Port Interrupt Control Unit (PICU) interrupt. There is one PICU interrupt for each port, where each port consists of eight I/O pins. Each one of the eight I/O pins can be individually configured to generate a PICU interrupt, either on a falling edge, or a rising edge, or both edges. 

When the configured event occurs on that pin, the corresponding bit of the 8-bit PICU status register is set. The PICU interrupt is the logical OR output of the status register bits. The PICU status register can be read to determine which port pin generated the interrupt. 

### **4.2.2 Project Schematic** 

The project schematic is shown in Figure 14. Switches SW1 and SW2 on the development kit are connected to two input pins, which are represented as a single Digital Input Pin Component named “Switches”. The PICU interrupt signal from each of the input pins is connected to the Interrupt Component “isr_1”. A second Interrupt Component, “isr_2”, is connected to a Clock Component and a TFF Component to generate a 1 kHz tick interrupt, which is used for switch debouncing. 

### Figure 14. Schematic for Project _B_PICU_ 

*[figure omitted]*

Document No. 001-54460 Rev. *K 

11 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

*[figure omitted]*

Each switch is a push button, which momentarily connects to ground when pressed. Hence, the Pin Component is configured on the **General** tab for the resistive pull-up drive mode with an initial state of logic HIGH. The Component is also configured to generate a PICU interrupt on Falling Edge, as Figure 15 shows. 

Figure 15. PICU Interrupt Configuration 

*[figure omitted]*

### **4.2.3 Project Firmware** 

Similar to the Simple Interrupt Project, the code in _main.c_ is very simple – it just starts the two Interrupt Components and enables global interrupts. It does nothing in the main loop; all work is done in the ISRs. 

This project is different in that we do not use the auto-generated Interrupt Component ISRs. Instead, we write our own ISRs, as the next section describes.Review the code in the attached project _B_PICU_ , in files _InterruptRoutines.h_ and _InterruptRoutines.c_ . The two ISRs are named `PICU_ISR` and `Tick_ISR` . The Tick ISR executes once per millisecond, but is normally idle. The PICU ISR executes when either switch is pressed, and initiates a debounce timeout in a corresponding variable. The Tick ISR then counts that variable down and, when it reaches zero, toggles the corresponding pin. 

The PICU ISR does nothing while the debounce timer is nonzero, which means that subsequent falling edges within the debounce period are ignored. 

[For more information on switch debouncing, see application note AN60024 – Switch Debouncer and Glitch Filter with](http://www.cypress.com/?rID=40974) PSoC. 

### **4.2.4 Write Your Own ISR** 

The main reason to write your own ISR is to avoid the fact that, when a project is ported between PSoC device families, multiple copies of your ISR code must be added to the source files of the interrupt component, as Figure 16 shows. This can lead to problems maintaining multiple copies of the same code. 

Instead, the ISR can be written in your own source file instead of in auto-generated code, as Figure 17 shows. Then any changes to the ISR apply to the selected device from any PSoC family. 

Document No. 001-54460 Rev. *K 

12 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

*[figure omitted]*

### Figure 16. Multiple Separate ISR Source 

Figure 17. Common ISR Source Files 

Files 

*[figure omitted]*

*[figure omitted]*

To make your own function, for example `MyCustomISR` , be the ISR for an Interrupt Component _isr_1_ , do the following: 

1. Declare the function using the `CY_ISR_PROTO` macro: 

```
CY_ISR_PROTO(MyCustomISR);
```

2. Define the function using the `CY_ISR` macro: `CY_ISR(MyCustomISR)` 

   - `{` 

   - `/* ISR code goes here */` 

   - `}` 

3. In the startup code of your _main.c_ , add a call to the API function `isr_1_StartEx()` . This function is similar to the `isr_1_Start()` API function except that `isr_1_StartEx()` has a parameter for your ISR function: `isr_1_StartEx(MyCustomISR);` 

The `isr_1_StartEx()` function sets the interrupt vector address to your function. 

For an example of this technique, see the project _B_PICU_ attached to this application note. Code snippets are provided in the sections below for easy reference. 

Document No. 001-54460 Rev. *K 

13 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

The main() function for the project is given below: 

```
#include <device.h>
/* Header file containing the custom ISR prototypes */
#include "InterruptRoutines.h"
void main()
{
    /* Initialize the two custom defined ISRs */
    isr_1_StartEx(PICU_ISR);
    isr_2_StartEx(Tick_ISR);
    CyGlobalIntEnable; /* Enable global interrupts. */
    for(;;)
    {
        /* Do nothing in the main loop; code to do something
        is in the ISRs */
    }
}
```

PICU_ISR for the project is shown below: 

```
CY_ISR(PICU_ISR)
{
      /* copies of PICU registers */
      uint8 CYDATA temp_stat;
      /* read the PICU interrupt status register, with a clear on read */
      temp_stat = Switches_ClearInterrupt();
      /* Process the PICU event on SW1 only if any
         ongoing debounce period has timed out */
      if(((temp_stat & SW1_MASK) != 0) && (switch_1_timeout == TIMED_OUT))
      {
            /* reset the debounce timer for this button */
            switch_1_timeout = DEBOUNCE_TIME;
      }
      /* Process the PICU event on SW2 only if any
         ongoing debounce period has timed out */
      if(((temp_stat & SW2_MASK) != 0) && (switch_2_timeout == TIMED_OUT))
      {
            /* reset the debounce timer for this button */
            switch_2_timeout = DEBOUNCE_TIME;
      }
}
```

The `Switches_ClearInterrupt()` API is used to read the PICU status register and find out if the concerned pin caused the interrupt. If a falling-edge transition is detected on the port pin and the corresponding debounce timer has timed out, the debounce timer is restarted. The debounce timer is implemented in software using the `switch_1_timeout` and `switch_2_timeout` variables respectively. The debounce period is configurable by modifying the macro definition `DEBOUNCE_TIME` in the _InterruptRoutines.h_ file. 

Document No. 001-54460 Rev. *K 

14 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

A 1-ms periodic ISR, named as Tick_ISR, is used to implement the debounce logic on the port pins. The ISR toggles an output pin at the end of the debounce period.Tick_ISR code for the project is shown below. 

```
CY_ISR(Tick_ISR)
{
      if(switch_1_timeout != 0)
      {
            /* Come here if an edge was detected by the PICU.
               Decrement and check timeout.
            */
            if(--switch_1_timeout == TIMED_OUT)
            {
                  /* Timed out. Toggle LED only on a switch press (= 0). */
                  if((Switches_Read() & SW1_MASK) == 0)
                  {
                        LED1_Write(~LED1_Read()); /* toggle the LED */
                  }
            }
      }
      /* repeat for switch 2 */
      if(switch_2_timeout != 0)
      {
            if(--switch_2_timeout == TIMED_OUT)
            {
                  if((Switches_Read() & SW2_MASK) == 0)
                  {
                        LED2_Write(~LED2_Read()); /* toggle the LED */
                  }
            }
      }
```

```
}
```

## **4.3 LVD Interrupt Project** 

This is the third example project; it is attached to this application note as project _C_LVD_ . It explains the following topics: 

1. Use of the Global Signal Reference Component for generating interrupts 

2. Using a semaphore, or flag, variable to communicate between the main code and the ISR 

This project monitors the voltage applied to the device’s Vdd pins. It turns on an LED whenever the voltage drops below a trigger level, and turns it back off when the voltage rises back above that level. The Cypress development kit [CY8CKIT-001 has an adjustable regulator that can be used to test this feature. To use the adjustable regulator, move](http://www.cypress.com/?rID=37464) jumpers J2, J3, J4, J5, J6, and J7 to their VADJ positions. Adjust the regulator output voltage by turning potentiometer R11 (R10 on early revisions of the kit), as Figure 18 shows. To monitor the voltage, connect a voltmeter to the GND and VADJ test points. 

Document No. 001-54460 Rev. *K 

15 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

*[figure omitted]*

Figure 18. Adjustable Regulator Potentiometer and Test Point on CY8CKIT-001 

*[figure omitted]*

Use the Global Signal Reference Component to enable LVD monitoring, as Figure 19 shows: 

Figure 19. Schematic for Project _C_LVD_ 

*[figure omitted]*

The Global Signal Reference Component makes it easy to use a number of system-level interrupts available in PSoC, as Figure 20 shows: 

Figure 20. Global Signal Reference Component Configuration for PSoC 3 and PSoC 5LP 

*[figure omitted]*

Document No. 001-54460 Rev. *K 

16 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

The project also demonstrates the use of a semaphore, or flag, variable to communicate between the ISR and the main code. This is a common practice in embedded systems design – it transfers tasks from the ISR to the main code thus reducing CPU time spent in an ISR. The variable is defined as a global, of static type if the main and ISR are in the same file<sup>1</sup> : 

```
static volatile CYBIT isr_flag = 0; /* semaphore between ISR and main() */
```

The variable is set in the ISR. The LVD_ISR code is given below. 

```
CY_ISR(LVD_ISR)
{
    /* Disable the LVD interrupts. This causes this ISR to execute only once
       when the voltage is below the trigger level, otherwise the interrupt
       occurs continuously.
      */
    isr_1_Disable();
    isr_flag = 1;
}
```

While the VDD voltage is below the trigger level, interrupts are continually generated. For efficiency, we want the ISR to execute only once, so the ISR disables the interrupt<sup>2</sup> . The main code monitors the flag – when it is set by the ISR, the main code turns on the LED and waits for the voltage to rise back above the trigger level. The LED is then turned off and the interrupt is re-enabled. 

**Note:** Handling the interrupt in the main code usually injects an indeterminate amount of delay between the interrupt event and when it is handled. If there is a time-constraint on handling the interrupt, then the code should be placed in the ISR and not in main, and this technique should not be used. 

> 1 Since the variable is boolean, the CYBIT macro can be used to take advantage of the bit processing features of the 8051 CPU in [PSoC 3. For more information, see AN60630 – PSoC 3 8051 Code Optimization and the PSoC Creator System Reference Guide,](http://www.cypress.com/?rID=40986) section 2. For PSoC 5LP, this macro implements type `uint8` . 

> 2 The Interrupt Component parameter InterruptType is set to DERIVED (see Interrupt Component Configuration). This causes a level interrupt, which is why there are continual interrupts while the voltage is below the LVD trigger. It should be possible to set InterruptType to RISING_EDGE to get just one interrupt when the voltage drops below the trigger, however this alternative is not as useful, because of the following reasons: an extra interrupt is generated when the voltage rises back above the trigger level. So the most general and effective way to achieve only one LVD interrupt is to disable it in the ISR, and re-enable it after the voltage rises back above the trigger level. 

Document No. 001-54460 Rev. *K 

17 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

The `main()` code is given below: 

```
void main()
{
    /* initialize LVD for both digital and analog (Vddd and Vdda) */
    CyVdLvDigitEnable(0/*interrupt, not reset*/, 5/*~2.95 V*/);
    CyVdLvAnalogEnable(0/*interrupt, not reset*/, 5/*~2.95 V*/);
    isr_1_StartEx(LVD_ISR); /* initialize the custom defined ISR */
    isr_flag = 0; /* initialize semaphore before turning on interrupts */
    CyGlobalIntEnable; /* Enable global interrupts. */
    for(;;)
    {
        /* monitor for LVD interrupt */
        if(isr_flag != 0)
        { /* an LVD interrupt occurred */
            isr_flag = 0;
            LED_Write(1); /* turn LED on to indicate an interrupt occurred
*/
            /* Wait here for the LVD condition to clear: get the interrupt
               source until the response stays off.
            */
            while(CyVdStickyStatus(3/*LVID and LVIA only*/) != 0)
            {
                /* There is minimal hysteresis in the LVD trigger circuits
so
                   add a delay to compensate.
                */
                CyDelay(1/*msec*/);
            };
            /* LVD condition cleared */
            isr_1_ClearPending(); /* in case the interrupt is still pending
*/
            isr_1_Enable(); /* re-enable LVD interrupt */
            LED_Write(0u); /* turn the LED back off */
        }
        /* Nothing else to do in main except monitor for LVD condition. */
    }
}
```

## **4.4 SysTick Interrupt Project** 

This is the fourth and last example project; it is attached to this application note as project _D_SysTick_ . It explains the use of the SysTick feature in the Cortex-M3 CPU in PSoC 5LP. The 8051 CPU in PSoC 3 does not have a SysTick feature but you can build your own using the technique described in PICU Interrupt Project. This project was [developed for the Cypress development kit CY8CKIT-050, but can be easily adapted to other kits.](http://www.cypress.com/documentation/development-kitsboards/cy8ckit-050-psoc-5lp-development-kit) 

Most real-time operating systems (RTOS) use a system tick interrupt to control task switching and timing. A system tick rate of 1 msec is typical. PSoC Creator simplifies the usage of SysTick timer by providing high level API’s in the files _CyLib.c/CyLib.h_ . For more details on the SysTick API’s, refer to the “System Timer (SysTick)” section in the _[System Reference Guide](http://www.cypress.com/?rID=51972)_ document (also available under the PSoC Creator menu Help > Documentation). 

Document No. 001-54460 Rev. *K 

18 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

Review the code in the attached project _D_SysTick_ , in _main.c_ . In the main function, SysTick is started and a callback function that is called on a Systick interrupt is set. This callback function (SysTickISRCallback) handles a millisecond counter that toggles an LED once every second. The `main()` function code is given below: 

```
void main()
{
uint32 i;
/* Enable global interrupts. */
CyGlobalIntEnable;
/* Configure the SysTick timer to generate interrupt every 1 ms
    * and start its operation. Call the function before assigning the
    * callbacks as it calls CySysTickInit() during first run that
    * re-initializes the callback addresses to the NULL pointers.
    */
    CySysTickStart();
/* Find unused callback slot and assign the callback. */
for (i = 0u; i <CY_SYS_SYST_NUM_OF_CALLBACKS; ++i)
    {
if (CySysTickGetCallback(i) == NULL)
        {
/* Set callback */
            CySysTickSetCallback(i, SysTickISRCallback);
break;
        }
    }
for(;;)
    {
/* Do nothing in the main loop; code to do
            something is in the ISR callback */
    }}
```

Note that there is no Interrupt Component in this project’s schematic, and the SysTick interrupt is not mentioned in the **Interrupts** tab in the _cydwr_ file. PSoC Creator does not support SysTick and other interrupts internal to the Cortex M3 CPU except by providing the functions mentioned above. 

# **5 Advanced Interrupt Topics** 

## **5.1 Optimizing Interrupt Code** 

One of the important performance requirements in interrupt based applications is ISR code execution time. In some applications, critical code in the ISR must be executed within a particular time of receiving the interrupt request. Also, interrupt execution should not take too much time and stall the main code execution or other interrupts. To meet these requirements, use the following guidelines: 

- <sup>**Avoid function calls in the ISR.**Function calls increase the ISR code execution time due to the stack push/pop</sup> overhead involved in calling and returning from functions. Functions may take an indeterminate and overly long time to execute, for example the Character LCD display routines. There is also the case of increased latency in servicing lower-priority interrupts when such function calls are done in a higher-priority ISR. 

   - The recommended technique is to move non-critical function calls to the main code and just set a flag variable in the ISR, as LVD Interrupt Project describes. The main code periodically checks the flag and if set, clears it and calls the function. 

Document No. 001-54460 Rev. *K 

19 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

- <sup>**Assign proper priority to the interrupts.**In applications with multiple interrupts, give higher priority to the more</sup> time-critical interrupts. 

- <sup>**Use code optimization techniques.**PSoC 3, with its 8-bit 8051 CPU, has a longer code execution time than</sup> PSoC 5LP, which has a 32-bit ARM Cortex CPU. Therefore, you may need to optimize the ISR code in PSoC 3 to meet code execution time requirements. 

The 8051 CPU architecture provides various features to speed up code execution. Examples include placing ISR local variables in the 8051 internal data space, and defining the variables that have only binary values (0 and not [0) as bit variables. For more information, see application note AN60630 – PSoC 3 8051 Code Optimization. For](http://www.cypress.com/?rID=40986) information on PSoC 5LP code optimization, see application note [AN89610 – PSoC 4 and PSoC 5LP ARM](http://www.cypress.com/?rID=91945) [Cortex Code Optimization.](http://www.cypress.com/?rID=91945) 

## **5.2 Interrupt Component APIs** 

The source and header files generated for an Interrupt Component provide several APIs for configuring the interrupts. The projects described so far use only the commonly used `isr_Start()` and `isr_StartEx()` functions. Other functions are available to do additional tasks: 

- <sup>`Enable()`,</sup><sup>`Disable()`to enable and disable the interrupt. Note that disabling an interrupt does not clear any</sup> pending interrupt request. `ClearPending()` API should be used to clear the pending request. 

- <sup>`SetVector()`,</sup><sup>`SetPriority()`to dynamically change the interrupt vector address and interrupt priority. Best</sup> practice is to disable the interrupt before calling these functions. 

- <sup>`SetPending()`to pend the interrupt without an interrupt request, i.e., under firmware control.</sup> 

- <sup>`ClearPending()`to clear the pending status of the interrupt, so that it is not serviced. This function does not</sup> have any effect on the interrupt source signal; it only clears the pending status bit of the interrupt line in the interrupt controller. To know the procedure for clearing interrupt signal generation at the source, refer to the component datasheet of the corresponding peripheral. 

[Refer to the Interrupt Component Datasheet for a detailed explanation of the interrupt API’s.](http://www.cypress.com/?rID=46451) 

PSoC Creator also provides a set of generic interrupt functions, in the files _CyLib.h and CyLib.c_ . These functions configure fixed function interrupts that are not supported in PSoC Creator, as explained in the section Unsupported Fixed Function Interrupts. For details on these functions, see the _[System Reference Guide](http://www.cypress.com/?rID=51972)_ document (also available under the PSoC Creator menu Help > Documentation). 

It is a common practice to disable global interrupt generation when performing time-critical tasks, or when updating variables in the main thread that are accessed in the interrupt routines as well. There are two APIs available in PSoC Creator to achieve this dynamic global enabling/disabling of interrupts: `CyEnterCriticalSection` and `CyExitCriticalSection` . These two APIs are used to avoid the corruption of firmware variables and hardware registers. `CyEnterCriticalSection` API disables the interrupts and returns a value indicating whether the interrupts were previously enabled or not. `CyExitCriticalSection` API restores the interrupt. 

To see how this works, an example of writing to a timer control register is shown below. 

```
TIMER_CONTROL_REG |= TIMER_MASK;
```

Following sequence of operations occur while executing the above statement: 

1. CPU reads the control register of Timer and stores in a temporary register. 

2. CPU executes logical OR of the temporary register with the mask value. 

3. Loads the OR result back in to the control register. 

After step 1, an interrupt occurs and its handler loads a new value in the same control register. After executing the handler, when the CPU resumes executing step 2, it uses the stale control register value which was in temporary register leading to corruption of data. 

To avoid this issue, code as following: 

`InterruptState` = `CyEnterCriticalSection(); TIMER_CONTROL_REG |= TIMER_MASK; CyExitCriticalSection(InterruptState);` 

Document No. 001-54460 Rev. *K 

20 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

The use of `CyEnterCriticalSection` and `CyExitCriticalSection` APIs avoid the problem by disabling the occurrence of any interrupt when the control register is written. This scenario can also occur in a simple write operation, as it will result in the use of temporary variables. It is recommended to use these two APIs, if there is any variable or hardware register which is modified in main() function as well as in any interrupt handler. 

For details on these APIs, see the _[System Reference Guide](http://www.cypress.com/?rID=51972)_ document (also available under the PSoC Creator menu Help > Documentation). 

## **5.3 Interrupts and Other Components** 

Many PSoC Creator Components have an Interrupt Component internally as part of their implementation. Examples include the Real Time Clock (RTC), communication components such as UART and SPI, and Delta Sigma ADC. 

Similar to Interrupt Components, the internal ISRs in these Components provide a placeholder region for writing user code. 

Refer to the respective Component datasheets and the associated code examples provided in PSoC Creator to understand the interrupt usage in each of these components. For handling Hard Fault exception, refer to the [Knowledge Base Article - Hard Fault Interrupt Handler Function – KBA86934.](https://community.cypress.com/docs/DOC-10906) 

## **5.4 Interrupt Latency** 

Interrupt latency is defined as the time delay between the assertion of an interrupt and the execution of first instruction in the ISR. PSoC 3’s 8051 CPU has an interrupt latency of 25 cycles, while PSoC 5LP’s ARM Cortex M3 CPU has an interrupt latency of 12 cycles. These latency values are specified in the respective device datasheets, and only include the CPU interrupt architecture specific latency values. The actual interrupt latency observed will be more than this due to the following factors – overhead due to the flash memory wait states for fetching the interrupt code residing in flash memory, function calls in the ISR which will cause the CPU to push all the CPU registers to the stack before executing the actual interrupt code. The techniques listed in Optimizing Interrupt Code section can be used to reduce the interrupt latency. 

Prior to execution of the actual ISR code, the following actions take place: 

1. The processor pushes the current Program Counter (PC), CPU core-specific registers, and some of the generalpurpose CPU registers to the stack. 

2. The processor reads the vector address from NVIC and updates it to the PC. 

3. The processor updates the NVIC registers. To make the interrupt-servicing process efficient, the Cortex M3 processor in PSoC 5LP implements the following two schemes: 

1. _Tail Chaining:_ If an interrupt is in the pending state while the processor is executing another interrupt handler, unstacking is skipped when the execution ends for the first interrupt and the handler for the pending interrupt is immediately executed. This saves the time of restoring the registers from the stack and pushing the same registers again to stack. This is useful for reducing the latency of low-priority interrupts. 

2. _Late Arrival:_ If a higher-priority interrupt occurs during the stacking process of a lower-priority interrupt, the processor jumps to the higher-priority interrupt handler instead of a lower-priority one. The processor reads the vector address of the higher-priority interrupt at the end of the stacking process. Once the higher-priority interrupt handler execution is completed, the vector address for the pending lower-priority interrupt handler is fetched and executed. This reduces the latency for a higher-priority interrupt by eliminating the delay caused by entering the lower-priority ISR and pushing the register values to the stack. 

In the case of device wakeup from the interrupt, an additional delay is caused by voltage stabilization after the powerup sequence, and the associated low-power wakeup code sequence. Refer to the device datasheet for specifications on device wakeup time from different low power modes. 

## **5.5 Debugging** 

PSoC 3 and PSoC 5LP devices support on-chip debug capability using the Serial Wire debug (SWD) interface and Joint Test Action Group (JTAG) interface. PSoC Programmer – [MiniProg3 communicates the debug data and](http://www.cypress.com/?rID=38154) commands from the host (PSoC Creator) through the SWD/JTAG interface. It allows you to add breakpoints, evaluate and edit the variable values, view CPU registers, observe the assembly instructions of the firmware written, and read the memory. Debug mode is useful for checking interrupts as given below: 

Document No. 001-54460 Rev. *K 

21 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

- To check if the interrupts are getting executed, add a breakpoint in one of the instructions of the ISR. 

- • Use the Call Stack window of the debugger to check at what moment a particular interrupt is getting executed. This window lists the function call instructions executed in sequence. This can also be used to check if a highpriority interrupt occurred during the execution of a low-priority ISR. 

Use Breakpoint Hit Count to detect the number of times an interrupt is being triggered. This is particularly useful to check if the interrupt signal has glitches which can cause the interrupt to trigger multiple times. 

For more details on how to use the Debugger, refer to the “Using the Debugger” section in PSoC Creator Help. To access the document, press **[F1]** or use Help > Topics menu in PSoC Creator. 

As an alternative to debugger, you can also bit bang a pin to do the following: 

- Check whether the CPU is entering the ISR. 

- Measure the ISR execution time. This can be done by setting the pin in the beginning of the ISR and resetting the pin at the end. 

## **5.6 Unsupported Fixed Function Interrupts** 

The Global Signal Reference Component notwithstanding, some PSoC interrupt sources are not supported by PSoC Creator. These are listed in the table in Appendix A as “Unsupported”. Though not supported, it is still possible to configure some of these fixed function interrupt sources by using the generic interrupt functions provided in the files _CyLib.c_ and _CyLib.h_ . 

To manually add support for a fixed function interrupt, do the following: 

1. **Configure the fixed function interrupt source to generate the interrupt.** Write the specific peripheral [registers to enable interrupt generation from the peripheral – see the PSoC 3, or PSoC 5LP Technical Reference](http://www.cypress.com/?id=2232&rtID=117) [Manual (TRM) for details on registers.](http://www.cypress.com/?id=4562&rtID=117) 

2. **Enable the interrupt controller logic (PSoC 3 only).** In PSoC 3, the clock signal for the interrupt controller block must be enabled, and the interrupt controller must be configured to generate the IRQ signal to the CPU. You can do this by writing a value of “0x01” to the register CYREG_INTC_CSR_EN: 

```
CY_SET_REG8(CYREG_INTC_CSR_EN, 0x01);
```

PSoC Creator automatically configures this register when an Interrupt Component is placed in the example schematic, but not when configuring interrupts manually. 

3. **Configure the interrupt vector address and interrupt priority.** Use the CyIntSetVector() and CyIntSetPriority() functions declared in the file _CyLib.h_ : `CyIntSetVector(Interrupt_Vector_Num, MyISR);` 

```
CyIntSetPriority(Interrupt_Vector_Num, myPriorityValue);
```

Interrupt_Vector_Num refers to the interrupt vector number of the fixed function interrupt source – see Appendix A. MyISR is the user defined ISR function created according to the steps explained in the section Write Your Own ISR. myPriorityValue is a value between 0 and 7. 

4. **Enable the fixed function interrupt and global interrupts.** Use the following code: 

   - `CyIntEnable(Interrupt_Vector_Num); CYGlobalIntEnable;` 

This completes the sequence of steps to be done to add support for a fixed function interrupt source in PSoC Creator. Because most of the fixed function interrupt sources are level interrupts, you must read the peripheral status register in the ISR to bring the interrupt line low. Refer to the TRM document for the type of interrupt signal generated by the different fixed function peripherals. 

**<u>Important Note</u>** <u>: The procedure explained in this section uses the interrupt vector number of a fixed function interrupt</u> source without the knowledge of the PSoC Creator framework. PSoC Creator is not aware that the interrupt vector number is already being used in the design. So it may allocate the same vector number for Interrupt Components placed on the schematic. If this is the case, you can manually force vector numbers as the next section describes. 

Document No. 001-54460 Rev. *K 

22 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

*[figure omitted]*

## **5.7 Forcing Interrupt Vector Number** 

PSoC Creator automatically assigns vector numbers for the Interrupt Components in a project. After building the project, you can view the assigned vector numbers in the **Interrupts** tab of the _cydwr_ window, as Figure 21 shows. 

Figure 21. Interrupt Vector Numbers in _cydwr_ Window 

*[figure omitted]*

As mentioned in the previous section, you may need to override the vector numbers assigned by PSoC Creator and manually assign a vector number. A _Control File_ is used to do this, as follows: 

1. Click the **Components** tab of the Workspace Explorer window. 

2. Right-click the **TopDesign** component and select **Add Component Item…** . The Add Component Item dialog opens. 

3. Scroll down to the **Misc** group, select **Control File** , and click **Create New** , as Figure 22 shows. Figure 22. Adding the Control File 

*[figure omitted]*

A _TopDesign.ctl_ file is created and added to the Workspace Explorer window. 

4. Double-click the _TopDesign.ctl_ file to open it for editing. The _attribute_ keyword is used in the control file to specify the interrupt vector number for each interrupt component. The method of specifying the interrupt vector number depends on whether the interrupt component has been placed by the user on the example schematic or the interrupt component is used internally in a PSoC Creator component in the schematic. The two methods are as follows: 

Document No. 001-54460 Rev. *K 

23 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

- a) For the interrupt components placed by the user on the schematic, the syntax is:. 

```
attribute placement_force of instance_name : label is "Intr(0,
DesiredVectorNumber)";
```

Here `instance_name` refers to the name of the Interrupt Component in the schematic and `DesiredVectorNumber` is the vector number (0 to 31). For example, to assign vector 17 to the Interrupt Component _isr_1_ : 

```
attribute placement_force of isr_1 : label is "Intr(0, 17)";
```

- b) For components that use interrupts internally such as RTC, UART, SPI, and Delta Sigma ADC, the syntax is: `attribute placement_force of \top_instance_name : InternalInterruptName\: label is "Intr(0, DesiredVectorNumber)";` 

Here, `top_instance_name` refers to the name of the Component that uses the interrupt internally. Examples based on Figure 21 on page 23 are SPIM_1, UART_1, and RTC_1. 

`InternalInterruptName` refers to the name assigned for the internal interrupt in the component. This can be found from th _e_ **Interrupts** tab of the _cydwr_ window (Figure 21), where the interrupt name is appended to the top component instance name. In Figure 21, _isr_ is the internal interrupt name for the RTC component, RTC_1. I2C_IRQ is the internal interrupt name for the I2C component, I2C_1. Example assignments based on the interrupts in Figure 21 are as follows: 

```
attribute placement_force of \I2C_1:I2C_IRQ\ : label is "Intr(0,19)";
attribute placement_force of \RTC_1:isr\ : label is "Intr(0,3)";
attribute placement_force of \SPIM_1:RxInternalInterrupt\ : label is
"Intr(0,4)";
```

5. After assigning the interrupt vector numbers, click **Save** to save the changes made to the control file. 

6. **Clean and Build** the example for the new interrupt vector assignments to take effect. The **Interrupts** tab in the _cydwr_ window now shows the modified interrupt vector number assignments. 

Document No. 001-54460 Rev. *K 

24 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

# **6 Summary** 

Interrupts are commonly used in embedded applications. For system-on-chip architectures such as those of PSoC 3, and PSoC 5LP, interrupts play the critical role of communicating the status of on-chip peripherals to the CPU. This application note has provided the information needed to quickly and easily create interrupt based PSoC Creator projects. In addition, advanced interrupt features were also explained. 

## **6.1 Project Summary** 

_AN54460.cywrk_ : 

This workspace contains four code examples to demonstrate the different topics explained in this application note. 

- <sup>_A_InterruptExample_: Demonstrates a simple</sup> application using a timer interrupt to toggle a pin. 

- <sup>_B_PICU_: Demonstrates the use of Port</sup> Interrupt Control Unit (PICU) interrupt and using multiple interrupts. 

- <sup>_C_LVD_: Demonstrates how to use the Global</sup> Signal Reference Component, using the Low Voltage Detect (LVD) interrupt as an example. 

- <sup>_D_SysTick_:</sup> (For PSoC 5LP only) Demonstrates how to use the SysTick interrupt in the Cortex-M3 CPU. 

# **About the Author** 

Name: Vivek Shankar Kannan 

Title: Applications Engineer Sr 

Document No. 001-54460 Rev. *K 

25 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

# **A Interrupt Sources in PSoC** 

The list of interrupt sources for the 32 interrupt vectors in PSoC 3 and PSoC 5LP is given in Table 1. The PSoC Creator components that generate the fixed function interrupt signals are also provided. Fixed function interrupts not yet supported in PSoC Creator are marked as “Unsupported”. 

Note that there is no PSoC Creator component name in the tables for the UDB Interrupt Sources or the DMA nrq Interrupt Sources. This is because PSoC Creator allocates the interrupt vectors for the DMA and UDB interrupt sources dynamically based on complex factors such as digital signal routing. These interrupts are referred to by their internal signal names. You do need to know the details about these internal signals as their assignment is controlled internally by PSoC Creator. 

For PSoC 5LP, the interrupt vectors 0 to 31 correspond to the Cortex-M3 exception numbers 16 to 47. Refer to the [PSoC 5LP Technical Reference Manual (TRM) for details.](http://www.cypress.com/?id=4562&rtID=117) 

Table 1. PSoC 3 and PSoC 5LP Interrupt Sources 

|**Interrupt**<br>**V**|**Fixed Func**<br>~~S~~|**tion Interrupt Sources**<br>~~E~~|**DMA nrq Interrupt**<br>**S**|**UDB Interrupt**<br>**S**|
|---|---|---|---|---|
|**ector #**|**Interrupt Source**|**PSoC Creator Component**|**ources**|**ources**|
|0<br><br>|Low Voltage Detect (LVD)<br><br>|Global Signal Reference<br>|phub_termout0[0]<br>|udb_intr[0]<br>|
|1<br>~~a~~<br>|Cache<br>~~es~~<br>|Global Signal Reference|phub_termout0[1]<br>|udb_intr[1]<br>|
|2<br><br>~~[|~~<br>|Reserved<br><br>|Not Applicable|phub_termout0[2]<br>~~ee~~|udb_intr[2]<br>~~eee~~|
|3<br><br>~~es~~<br>|Power Manager<br>|RTC, SleepTimer, Global Signal<br>Reference|phub_termout0[3]<br> <br>|udb_intr[3]<br> <br>|
|4<br><br>~~re~~<br>|PICU[0]|Digital Input Pin, Digital Bidirectional<br>|phub_termout0[4]<br>~~e~~<br>|udb_intr[4]<br>~~e~~<br>|
|5<br><br>~~a~~<br>|PICU[1]|Pin|phub_termout0[5]<br><br>~~ee~~<br>|udb_intr[5]<br><br>~~ee~~<br>|
|6<br><br>~~es~~<br>|PICU[2]||phub_termout0[6]<br><br>~~ee~~<br>|udb_intr[6]<br><br>~~ee~~<br>|
|7<br><br>~~ee~~<br>|PICU[3]||phub_termout0[7]<br><br>~~e~~<br>|udb_intr[7]<br><br>~~e~~<br>|
|8<br><br>~~a~~<br>|PICU[4]||phub_termout0[8]<br><br>~~ee~~<br>|udb_intr[8]<br><br>~~ee~~<br>|
|9<br><br>~~es~~<br>|PICU[5]<br>||phub_termout0[9]<br><br>~~e~~<br>|udb_intr[9]<br><br>~~e~~<br>|
|10<br><br>~~a~~<br>|PICU[6]<br>~~|~~||phub_termout0[10]<br><br>~~e~~<br>|udb_intr[10]<br><br>~~e~~<br>|
|11<br>~~re~~<br>|PICU[12]||phub_termout0[11]<br>~~e~~<br>|udb_intr[11]<br>~~e~~<br>|
|12<br><br>~~rs~~<br>|PICU[15]<br>||phub_termout0[12]<br><br>~~e~~<br>|udb_intr[12]<br><br>~~e~~<br>|
|13<br><br>~~a ~~<br>|Comparators Combined<br> <br>|Unsupported<br> <br>|phub_termout0[13]<br><br> <br>|udb_intr[13]<br><br>|
|14<br>~~e~~<br>|Switched Caps Combined<br>~~s~~<br>|Unsupported<br>~~GO~~|phub_termout0[14]<br>|udb_intr[14]|
|15<br>~~a~~<br>|I2C<br>~~es~~<br>|I2C<br>|phub_termout0[15]|udb_intr[15]|
|16<br><br>~~a~~|CAN<br><br>~~rs~~|CAN<br>~~G~~|phub_termout1[0]|udb_intr[16]|
|17<br><br>~~a ~~<br>|Timer/Counter0<br><br>~~G~~<br>|Timer, Counter, PWM<br><br>|phub_termout1[1]<br>|udb_intr[17]<br>|
|18<br>~~a ~~<br>|Timer/Counter1<br> ~~a~~<br>|Timer, Counter, PWM<br>|phub_termout1[2]<br>|udb_intr[18]<br>|
|19<br><br>|Timer/Counter2<br><br>|Timer, Counter, PWM<br><br>|phub_termout1[3]<br><br>|udb_intr[19]<br><br>|
|20<br>~~a ~~<br>|Timer/Counter3<br>|Timer, Counter, PWM<br>|phub_termout1[4]<br> <br>|udb_intr[20]<br> <br>|
|21<br>~~ee~~<br>|USB SOF Int<br>|USBFS|phub_termout1[5]<br>~~e~~<br>|udb_intr[21]<br>~~e~~<br>|
|22<br><br><br>|USB Arb Int<br>~~|~~||phub_termout1[6]<br><br>~~ee~~<br>|udb_intr[22]<br><br>~~ee~~<br>|
|23<br><br>~~es~~|USB Bus Int<br>||phub_termout1[7]<br><br>~~ee~~|udb_intr[23]<br><br>~~ee~~|
|24<br><br>~~a~~<br>|USB Endpoint[0]<br>~~|~~<br>||phub_termout1[8]<br><br>~~e~~<br>|udb_intr[24]<br><br>~~e~~<br>|
|25<br>|USB Endpoint Data<br>~~|~~||phub_termout1[9]<br>~~ee~~|udb_intr[25]<br>~~ee~~|

Document No. 001-54460 Rev. *K 

26 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

|**Interrupt**|**Fixed Funct**|**ion Interrupt Sources**|**DMA nrq Interrupt**|**UDB Interrupt**|
|---|---|---|---|---|
|**Vector #**|**Interrupt Source**|**PSoC Creator Component**|**Sources**|**Sources**|
|26|Reserved|Not Applicable|phub_termout1[10]|udb_intr[26]|
|27|LCD|Segment LCD|phub_termout1[11]|udb_intr[27]|
|28|DFB|Filter|phub_termout1[12]|udb_intr[28]|
|29|Decimator|Delta Sigma ADC|phub_termout1[13]|udb_intr[29]|
|30|PHUB Error|Unsupported|phub_termout1[14]|udb_intr[30]|
|31|EEPROM Fault|Unsupported|phub_termout1[15]|udb_intr[31]|

Document No. 001-54460 Rev. *K 

27 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

# **B Re-Entrant Functions in PSoC 3** 

A re-entrant function is one that can be executed by multiple separate processes, such as main and an ISR, at the same time. For example, when a re-entrant function is being executed by main, an interrupt can occur and the ISR can call the same function. 

Function re-entrancy is a standard feature of the C programming language, and is supported by the PSoC 5LP compilers. However due to limitations in the PSoC 3 8051 CPU, function re-entrancy is not usually implemented by the the Keil C51 compiler. This section explains the procedure for handling re-entrant functions with the Keil C51 compiler. 

## **B.1 Re-Entrancy in Keil C51 Compiler** 

Due to the limited amount of stack and RAM space available in the PSoC 3’s 8051 CPU, the Keil C51 compiler considers functions as non re-entrant by default. The Keil compiler stores the function arguments and the local variables in fixed memory locations. Simultaneous calls to the function use the same memory locations which can cause function arguments and local variables to become corrupted. 

While not re-entrant by default, functions can be made to support re-entrancy on an individual basis. The Keil compiler creates a separate stack on which the function’s local variables and arguments are stored. The pointer to this stack is adjusted on function calls so that multiple calls to the function are executed correctly. The re-entrant stack is created in the xdata memory space (SRAM memory space in PSoC 3). 

If a re-entrant function is present in the PSoC Creator project, the _KeilStart.a51_ file of the project has auto-generated code to enable the re-entrant stack and initialize the stack pointer: 

```
XBPSTACK      EQU   1
XBPSTACKTOP   EQU   CYDEV_SRAM_SIZE
```

The first statement locates the stack in the xdata memory space (SRAM memory). The second statement assigns the top-of-the-stack address to the last byte of the SRAM. This is because the re-entrant stack pointer grows downward. Since the stack pointer is assigned to the last address of SRAM, the risk of the stack overwriting variables in SRAM is minimized. 

## **B.2 Re-entrancy Support in PSoC Creator** 

The procedure to make a function re-entrant in PSoC Creator depends on whether the function is an API generated by PSoC Creator, a user defined function, or a function associated with a custom component created by the user. The different procedures are explained in the following sections. 

### **B.2.1 Making Generated API Functions Re-entrant** 

These are the functions associated with the source code generated by PSoC Creator, as in the Component APIs. PSoC Creator allows you to specify which of the generated API functions should be made re-entrant, in a ‘re-entrancy file’ _(cyre_ file). This file specifies which functions should be made re-entrant. During the build process, functions noted in the re-entrancy file are automatically marked to support re-entrancy. 

Most functions in the API files are candidates for re-entrancy. If a function cannot be made re-entrant, comments in the component source files indicate that the function is not a candidate for re-entrancy. This may be due to the fact that the function might use global or static variables, or call other functions, which cannot be made re-entrant. 

Document No. 001-54460 Rev. *K 

28 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

*[figure omitted]*

### **To add a** **_cyre_ file to a project:** 

1. Right-click on the project in the Workspace Explorer, and select Add > New Item. 

2. In the New Item dialog, select the **Keil Re-entrancy File** and click **OK** (see Figure 23). The _Project_Name.cyre_ file opens in the code editor. 

   - Figure 23. Adding a _cyre_ File to a Project 

*[figure omitted]*

### **To enter re-entrant functions:** 

3. Type a single function name in each line in the _cyre_ file – only one function name per line. Note that only the function name needs to be entered in the _cyre_ file, and the function name is case sensitive. The function return type or the brackets used to indicate a function should not be entered in the _cyre_ file. For example: `ADC_Start PWM_Start` 

4. Save the _cyre_ file when complete. 

### **B.2.2 Making User Defined Functions Re-entrant** 

These are functions that you define as part of your application code. The _cyre_ file cannot be used for specifying user defined functions as re-entrant. To support re-entrancy for user defined functions, use the `CYREENTRANT` macro from _cytypes.h_ as part of the function prototype, and also the function definition. For the Keil tool chain, this evaluates to the `REENTRANT` keyword, while for all other tool chains it evaluates to nothing. This allows the code to function properly across multiple tool chains and multiple device families. The following example shows how to make a user defined function `Foo` re-entrant. 

```
void Foo(void) CYREENTRANT;
```

```
void Foo(void) CYREENTRANT
```

- `. . . }` 

Document No. 001-54460 Rev. *K 

29 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

### **B.2.3 Making Custom Component API Functions Re-entrant** 

These are the functions that are part of the Component source and header files that the user creates. PSoC Creator allows you to create and use your own Components. 

When creating a custom component, any function in the source file and the header file of the component can be made to support re-entrancy using the build expression 

```
`=ReentrantKeil($INSTANCE_NAME . “_FunctionName)”`
```

Replace the FunctionName in the build expression with the actual function name; all other fields must be left unchanged. Both the function declaration in the _.h_ file and the function definition in the _.c_ file must include this expression. This allows the function to behave in the same manner as other components shipped with PSoC Creator. By default, it is a standard function; however, the user can make it re-entrant by adding the function name to the _*.cyre_ file (see the section Making Generated API Functions Re-entrant). 

Original function declaration and definition: 

```
void `$INSTANCE_NAME`_Foo (void);
```

```
void `$INSTANCE_NAME`_Foo (void)
{
   . . .
}
```

Modified re-entrant function: 

```
void `$INSTANCE_NAME`_Foo(void) `=ReentrantKeil($INSTANCE_NAME . “_Foo”)`;
```

```
void `$INSTANCE_NAME`_Foo(void) `=ReentrantKeil($INSTANCE_NAME . “_Foo”)`
{
```

```
  . . .
}
```

## **B.3 Determining Re-entrant Functions** 

You must mark a function as re-entrant only when the Keil compiler allocates RAM space for the function, in addition to being called concurrently. The Keil compiler can help determine which functions should be marked re-entrant. When the optimization level is set to 2 or higher and a build is performed, the compiler outputs a warning for each function that can be called simultaneously that is not marked as re-entrant. 

```
Warning: L15 MULTIPLE CALL TO FUNCTION MYFUNCTION/MAIN ?C_C51STARTUP
ISR_1_INTERRUPT/ISR_1
```

In this warning message, `L15 MULTIPLE CALL TO FUNCTION` refers to the re-entrancy warning. `MYFUNCTION/MAIN` refers to the fact that the function `MyFunction,` defined in the file _main.c_ , is the one that is being called concurrently. One of the callers of `MyFunction` is the main code. The Keil compiler uses the term `?C_C51STARTUP` to refer to the main flow of execution that originates from the `main()` function. 

The second caller of `MyFunction` is the function `isr_1_Interrupt` in the file _isr_1.c_ , which is indicated by `ISR_1_INTERRUPT/ISR_1` . This is the interrupt service routine. Therefore, the function `MyFunction` needs to be made re-entrant. Notice that the Keil compiler re-entrancy warnings always refer to the function names and file names in capital letters even when they are in a different case. 

Another example of the warning message is: 

WARNING: L15: MULTIPLE CALL TO FUNCTION DELAY/TIMING ISR_1/INTERRUPT_1 ISR_2/INTERRUPT_2 

In this warning message, the function `Delay()` in the file _Timing.c_ is concurrently called from two interrupt service routines - the function `isr_1()` in the file _Interrupt_1.c_ , and also the function `isr_2()` in the file _Interrupt_2.c_ . So, the function `Delay()` must be made re-entrant. 

Document No. 001-54460 Rev. *K 

30 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

The warning message formats are according to how they appear in the Notice List window of PSoC Creator. The format is slightly different in the Output window and the map file of the example. In both the Output window and the map file, the earlier warning that was shown would be in the following format. 

Warning: L15 MULTIPLE CALL TO FUNCTION NAME: MYFUNCTION/MAIN CALLER1: ?C_C51STARTUP CALLER2: ISR_1_INTERRUPT/ISR_1 

Re-entrancy warnings should never be ignored, even if those warnings may not be applicable under all the cases. As an example, the interrupt might be disabled when the function is called from the main code. So, there is no possibility of the function being called concurrently from both the main and the ISR. However, the Keil linker will not be able to identify these scenarios. It still throws the re-entrancy warnings seeing the concurrent function calls. Ignoring the reentrancy warnings, even if not applicable, may cause the linker to allocate the same memory locations for different execution flows during data overlaying. This may potentially result in data corruption and the functionality of the code can get affected. 

Document No. 001-54460 Rev. *K 

31 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

# **7 Document History** 

Document Title: AN54460 - PSoC 3 and PSoC 5LP Interrupts Document Number: 001-54460 

|**Revision**|**ECN**|**Submission**<br>**Date**|**Description of Change**|
|---|---|---|---|
|**|2733933|07/09/2009|New Application Note|
|*A|2764026|09/15/2009|Updated Figures 7, 8, and 9.<br>Added content in “Interrupt Priority Configuration” section on page 4.<br>Added content in the section “Re-entrant Functions” on page 7.|
|*B|2969819|08/25/2010|Content and projects updated for Beta 5 of PSoC Creator.|
|*C|3452593|12/01/2011|Complete rewrite of the application note including support for PSoC Creator 2.0.|
|*D|3709462|08/10/2012|UpdatedInterrupt Component Configuration.<br>Updated in new template.|
|*E|3809428|11/12/2012|Updated for PSoC 5LP|
|*F|4028654|06/15/2013|Updated for PSoC 4, PSoC Creator 2.2 SP1, Global Signal Reference<br>Component, and Cortex SysTick|
|*G|4483429|08/25/2014|Updated title.<br>Updated content to make the AN specific to PSoC 3 and PSoC 5 LP. Removed<br>PSoC 4-specific content.<br>Modified abstract, introduction, added sections on interrupt latency, debugging<br>techniques, and added code snippets|
|*H|5701881|04/19/2017|Updated logo and copyright|
|*I|5860758|08/24/2017|Updated projects for PSoC Creator 4.1 Update 1.<br>Updated the SysTick timer project to use PSoC Creator SysTick API’s.|
|*J|6809464|02/18/2020|Sunset review.<br>UpdatedWorldwide Sales and Design Supportand Copyright year.|
|*K|6848132|04/07/2020|Updated document title.|

Document No. 001-54460 Rev. *K 

32 

www.cypress.com 

PSoC 3 and PSoC 5LP Interrupts - AN54460 

# **Worldwide Sales and Design Support** 

Cypress maintains a worldwide network of offices, solution centers, manufacturer’s representatives, and distributors. To find [the office closest to you, visit us at Cypress Locations.](http://www.cypress.com/?id=1062) 

# **[Products](http://www.cypress.com/products)** 

Arm<sup>®</sup> Cortex<sup>®</sup> Microcontrollers Automotive Clocks & Buffers Interface Internet of Things Memory Microcontrollers PSoC Power Management ICs Touch Sensing USB Controllers Wireless Connectivity 

[cypress.com/arm](http://www.cypress.com/products/32-bit-arm-cortex-mcus) [cypress.com/automotive](http://www.cypress.com/applications/automotive-solutions) [cypress.com/clocks](http://www.cypress.com/products/clocks-buffers) [cypress.com/interface](http://www.cypress.com/products/interface) [cypress.com/iot](http://www.cypress.com/internet-things-iot) [cypress.com/memory](http://www.cypress.com/products/memory-products) [cypress.com/mcu](http://www.cypress.com/mcu) [cypress.com/psoc](http://www.cypress.com/psoc/) [cypress.com/pmic](http://www.cypress.com/products/power-management) [cypress.com/touch](http://www.cypress.com/products/touch-sensing) [cypress.com/usb](http://www.cypress.com/products/usb-controllers) [cypress.com/wireless](http://www.cypress.com/products/wireless-connectivity) 

# **PSoC**<sup>**®**</sup> **[Solutions](http://www.cypress.com/psoc)** 

[PSoC 1 | PSoC 3 | PSoC 4 | PSoC 5LP | PSoC 6 MCU](http://www.cypress.com/products/psoc-1) 

# **[Cypress Developer Community](http://www.cypress.com/cdc)** 

[Community | Code Examples | Projects | Videos | Blogs |](https://community.cypress.com/welcome) [Training | Components](http://www.cypress.com/training) 

# **[Technical Support](http://www.cypress.com/support)** 

[cypress.com/support](http://www.cypress.com/support) 

All other trademarks or registered trademarks referenced herein are the property of their respective owners. 

Cypress Semiconductor 198 Champion Court San Jose, CA 95134-1709 

© Cypress Semiconductor Corporation, 2009-2020. This document is the property of Cypress Semiconductor Corporation and its subsidiaries ("Cypress").  This document, including any software or firmware included or referenced in this document ("Software"), is owned by Cypress under the intellectual property laws and treaties of the United States and other countries worldwide.  Cypress reserves all rights under such laws and treaties and does not, except as specifically stated in this paragraph, grant any license under its patents, copyrights, trademarks, or other intellectual property rights.  If the Software is not accompanied by a license agreement and you do not otherwise have a written agreement with Cypress governing the use of the Software, then Cypress hereby grants you a personal, nonexclusive, nontransferable license (without the right to sublicense) (1) under its copyright rights in the Software (a) for Software provided in source code form, to modify and reproduce the Software solely for use with Cypress hardware products, only internally within your organization, and (b) to distribute the Software in binary code form externally to end users (either directly or indirectly through resellers and distributors), solely for use on Cypress hardware product units, and (2) under those claims of Cypress's patents that are infringed by the Software (as provided by Cypress, unmodified) to make, use, distribute, and import the Software solely for use with Cypress hardware products.  Any other use, reproduction, modification, translation, or compilation of the Software is prohibited. 

TO THE EXTENT PERMITTED BY APPLICABLE LAW, CYPRESS MAKES NO WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, WITH REGARD TO THIS DOCUMENT OR ANY SOFTWARE OR ACCOMPANYING HARDWARE, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE.  No computing device can be absolutely secure.  Therefore, despite security measures implemented in Cypress hardware or software products, Cypress shall have no liability arising out of any security breach, such as unauthorized access to or use of a Cypress product.  CYPRESS DOES NOT REPRESENT, WARRANT, OR GUARANTEE THAT CYPRESS PRODUCTS, OR SYSTEMS CREATED USING CYPRESS PRODUCTS, WILL BE FREE FROM CORRUPTION, ATTACK, VIRUSES, INTERFERENCE, HACKING, DATA LOSS OR THEFT, OR OTHER SECURITY INTRUSION (collectively, "Security Breach").  Cypress disclaims any liability relating to any Security Breach, and you shall and hereby do release Cypress from any claim, damage, or other liability arising from any Security Breach.  In addition, the products described in these materials may contain design defects or errors known as errata which may cause the product to deviate from published specifications.  To the extent permitted by applicable law, Cypress reserves the right to make changes to this document without further notice. Cypress does not assume any liability arising out of the application or use of any product or circuit described in this document.  Any information provided in this document, including any sample design information or programming code, is provided only for reference purposes.  It is the responsibility of the user of this document to properly design, program, and test the functionality and safety of any application made of this information and any resulting product.  "High-Risk Device" means any device or system whose failure could cause personal injury, death, or property damage.  Examples of High-Risk Devices are weapons, nuclear installations, surgical implants, and other medical devices.  "Critical Component" means any component of a High-Risk Device whose failure to perform can be reasonably expected to cause, directly or indirectly, the failure of the High-Risk Device, or to affect its safety or effectiveness.  Cypress is not liable, in whole or in part, and you shall and hereby do release Cypress from any claim, damage, or other liability arising from any use of a Cypress product as a Critical Component in a High-Risk Device.  You shall indemnify and hold Cypress, its directors, officers, employees, agents, affiliates, distributors, and assigns harmless from and against all claims, costs, damages, and expenses, arising out of any claim, including claims for product liability, personal injury or death, or property damage arising from any use of a Cypress product as a Critical Component in a High-Risk Device.  Cypress products are not intended or authorized for use as a Critical Component in any High-Risk Device except to the limited extent that (i) Cypress's published data sheet for the product explicitly states Cypress has qualified the product for use in a specific High-Risk Device, or (ii) Cypress has given you advance written authorization to use the product as a Critical Component in the specific High-Risk Device and you have signed a separate indemnification agreement. 

Cypress, the Cypress logo, Spansion, the Spansion logo, and combinations thereof, WICED, PSoC, CapSense, EZ-USB, F-RAM, and Traveo are trademarks or registered trademarks of Cypress in the United States and other countries.  For a more complete list of Cypress trademarks, visit cypress.com.  Other names and brands may be claimed as property of their respective owners. 

Document No. 001-54460 Rev. *K 

33 

www.cypress.com 

