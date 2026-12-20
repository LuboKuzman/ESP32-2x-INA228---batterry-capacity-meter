# ESP32-2x-INA228---batterry-discharge-capacity-meter
The corrected code, `merac_kapacity_fixed.ino`, along with both updated 2-page PDF documents (`esp32-algoritmus.pdf` and `esp32-schema.pdf`), are attached above.

All pins (GPIO21/22, 13, 15, 12, 32), I²C addresses (0x3C, 0x41, 0x45), the 200 µΩ shunt, LED polarity, and display layout remain unchanged; you can upload the code directly to your existing hardware (the syntax checked out with no errors or warnings—you can perform the actual compilation in the Arduino IDE).

Changes made to the code (marked with comments labeled "OPRAVA:"):

"KONIEC." (FINISHED) status after auto-stop – following an automatic shutdown (triggered when voltage drops below $U_{off} - 0.08\text{ V}$), the display now shows "KONIEC.", whereas a manual pause or period of inactivity shows "STOP". Additionally, a bug causing an immediate, false auto-stop upon startup has been fixed.
Non-blocking button handling – the `delay(200)` has been replaced with a non-blocking 40 ms debounce on the falling edge, ensuring that contact bounce upon release does not trigger any unintended state changes.
OLED initialization precedes INA228 – if the sensor is missing, an error message is displayed on both the OLED screen and the Serial monitor, and the load remains switched off; if the display is absent, the program continues to run.
Cleaner measurement and display – a reliable `filterInitialized` flag (reset upon system reset) has been implemented; $U_{off}$ is now calculated as an average of 16 samples (excluding min/max values); text wrapping issues at exactly 1.00 Wh have been fixed; a time limit of 99:59:59 has been set; unused fonts have been removed; and the comments regarding INA228 addresses have been corrected.
