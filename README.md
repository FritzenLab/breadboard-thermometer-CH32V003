# Breadboard thermometer with CH32V003

## Project description

A thermometer with the small 0.49” OLED display and CH32V003 microcontroller. PCB based on the breadboard voltmeter project [https://github.com/FritzenLab/breadboard-voltmeter](https://github.com/FritzenLab/breadboard-voltmeter "smartCard-inline") .

![20261215_222226.jpg](20261215_222226.jpg)

## Necessary materials and software

- VScode with PlatformIO installed
- WCH-LinkUtility (I used version 3.10)
- CH32V003 SOIC-8 microcontroller
- 0.49” OLED i2c display
- 2x 100nF 0805 capacitors
- 1x 4k7 0805 resistor
- 1x 10k 0805 resistor
- 1x 10k 0805 NTC thermistor (Beta 3940 - that is configurable)

**This project  uses VScode code editor and PlatformIO plugin.**

## Schematic diagram and assembly

Schematic diagram available in this repository. Snapshot below:

![breadboard-thermometer-schematic-diagram-snapshot.png](breadboard-thermometer-schematic-diagram-snapshot.png)

## Firmware

This code was largely made by Claude. You can swap (rotate) screen direction by changing (commenting and uncommenting) these lines of the code:

```
        0xA0,           /* segment remap reversed (PCB pins at the bottom) */
        0xC0,           /* COM scan direction reversed */
        // 0xA1,           /* segment remap (PCB pins at the top) */
        // 0xC8,           /* COM scan direction */
```

Claude made a special font for me, based on the Figtree Google font [https://fonts.google.com/specimen/Figtree?preview.script=Latn](https://fonts.google.com/specimen/Figtree?preview.script=Latn "‌")  . The “.h” file is also in this repo.

The CH32V003 chip runs at 48MHz, but I decided that I wanted to go lower, for reducing power consumption. I asked Copilot for help, and it created code to run the chip at 8MHz.

Add these two lines to the “Platformio.ini” file in the main project folder. Add them after “`framework = noneos-sdk`“:

```
; Clock configuration
board_build.clock_source = hsi+pll
board_build.f_cpu = 8000000L
```

You can go further down to 4MHz by adding a single line as first thing, inside “int main(void)”:

```
int main(void)
{
    // Divide the 8 MHz system clock (configured on "platformio.ini") by 2
    RCC_HCLKConfig(RCC_SYSCLK_Div2);

    SystemCoreClockUpdate();
```

Both 8MHz and 4MHz were tested in my bench. Both control the OLED display, analog reading and LED blinking successfully.

## Software

- VScode with PlatformIO
- WCH-LinkUtility (I used version 3.10)
- Wlink that comes with PlatformIO

## Building details

The original resistors for the input voltage divider (68k and 12k Ohm) will have to go. Place the 0805 NTC thermistor in place of the 68k Ohm resistor and the 10k Ohm resistor in place of the 12k Ohm resistor.

![20261215_210025.jpg](20261215_210025.jpg)

Wire-up the +VCC (3V3) point to the input voltage point, to supply 3.3V for the NTC + 10k Ohm resistor divider.

![20261215_210004.jpg](20261215_210004.jpg)

## Testing details

Get a breadboard (400 pins is more than enough) and a stable 3V3 power supply. That could be an AMS1117-3.3 getting 5V from USB and generating 3.3V. Connect you HCW-linkE programmer (has to be the “linkE”, not “link”) to the board using three wires:

- 3V3
- GND
- SWIO (PD1 pin 8)

Try and upload code from the VScode window, clicking the “PlatformIO: upload” arrow “→” on the bottom of the screen. If it does not work right away and presents you with

```
Wlink open error
```

or something similar, open the software WCH-LinkUtility. Configure the memory type to “internal”, core to “RISC-V” and series to “CH32V003”. The click the top menu “Target > Connect WCH-link”.

![wch-linkutility_310.png](wch-linkutility_310.png)

Right below there is a check box called “Erase All”, mark it. Now click the last button to the to right “Clear code flash + Disable protect + Execute operation”.

There is a small table near the top right, it has to be saying “Read protect: Disable” and “Write protect: Disable”. Now go back to VScode and try to upload code again.

**The whole process below is only necessary if you plan to use the PD4 (pin 8 of the SOIC-8) as GPIO. Since that is shared with the SWIO programming port (which is programatically called PD1 but is phisically connected to PD4), you have to essentially erase the chip at every programming.**

You have to swap from WCH-Link programmer to Wlink. Open the “Platformio.ini” file that comes with the project. Comment the WCH-Link line as below and add the other two lines:

```
;upload_protocol = wch-link
upload_protocol = wlink
extra_scripts = post:pre_upload.py
```

Create a file called “pre_upload.py” (available in this repository) and put it alongside the “platformio.ini” file:

![python_script_location.png](python_script_location.png)

When clicking “Upload” “->” on VScode, the CH32V003 code will be updated and this extra “step/text” will show on logs:

```
[pre_upload] Performing CH32V003 power-off erase...
00:53:15 [INFO] Connected to WCH-Link v2.22(v42) (WCH-LinkE-CH32V305)
00:53:15 [INFO] Erase chip by PowerOff
[pre_upload] Erase command completed; starting upload.
```

## References

CH32V003 chip datasheet [https://akizukidenshi.com/goodsaffix/CH32V003.pdf](https://akizukidenshi.com/goodsaffix/CH32V003.pdf "‌")

---

## License

This project is provided for educational and personal use.

If you use or adapt it, a reference is always appreciated.

## Author

**Clóvis Fritzen**
[Linkedin](https://www.linkedin.com/in/clovis-fritzen-5a841220/)
