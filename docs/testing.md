# Bench Test Plan

Monitor the ESP32 Serial Monitor (115200 baud) and the ThingSpeak channel during all tests.
After each fault test, press the STM32 **RESET** button to clear the latch.

## 1. Sensor verification

| # | Test | Expected result |
|---|---|---|
| 1.1 | Power up with the motor running | Green LED on. `I`, `V`, `T` reported every 16 s, `F=0` |
| 1.2 | Compare `V` with a multimeter on the 12 V supply | Within calibration tolerance |
| 1.3 | Compare `I` with an ammeter in series with the motor | Within calibration tolerance |
| 1.4 | Compare `T` with a reference thermometer at the LM35 | Within ±1 °C |
| 1.5 | Check the ThingSpeak channel | field1 to field4 update every 16 s |

## 2. Fault injection

Thresholds can be lowered temporarily in `main.c` so that each fault can be triggered safely without overstressing the motor.

| # | Fault | Method | Expected result |
|---|---|---|---|
| 2.1 | Under-voltage (3) | Disconnect the 12 V adapter while running | Trips after about 300 ms. Relay opens, buzzer and red LED on, `F=3` |
| 2.2 | Over-current (1) | Set `OC_LIMIT_A` just below the running current | Trips after the 1 s inrush blanking + 300 ms debounce, `F=1` |
| 2.3 | Over-voltage (2) | Set `OV_LIMIT_V` below the supply voltage, or feed the sensor from a variable bench supply above 14 V | `F=2` |
| 2.4 | Over-temperature (4) | Set `OT_LIMIT_C` to about 35 °C and warm the LM35 (fingers or hair dryer) | `F=4` |

For every fault, verify:
- The motor stops and **stays stopped** after the cause is removed (latch).
- ThingSpeak shows the fault code in field4 and the status text.
- **Exactly one** alert e-mail arrives.
- After RESET, the motor restarts, the green LED is on, `F=0`, and the e-mail alert is re-armed.

## 3. Robustness

| # | Test | Expected result |
|---|---|---|
| 3.1 | Power-cycle the motor several times with the default limits | No false over-current trips (inrush blanking) |
| 3.2 | Short supply dips under 300 ms | No trip (debounce) |
| 3.3 | Disconnect the ESP32 Wi-Fi router | STM32 protection unaffected. ESP32 reconnects automatically and resumes uploads |
| 3.4 | Disconnect the UART TX wire | ESP32 reports "No data line received for 40 s" |
| 3.5 | Restore all thresholds to their final values | – |
