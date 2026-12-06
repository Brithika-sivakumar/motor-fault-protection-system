# Calibration

All constants are in `stm32-firmware/Core/Src/main.c`.

To see raw pin voltages, temporarily set `CAL_DEBUG` to `1`. The STM32 then sends an extra line every second, which the ESP32 Serial Monitor shows:

```
[STM32 raw] DBG A0=2512mV A1=2398mV A2=251mV I=68mA V=11990mV T=251 F=0
```

| Constant | Default | Procedure |
|---|---|---|
| `VDDA_V` | 3.300 | Measure the Blue Pill 3.3 V pin with a multimeter. This is the ADC reference and scales all three channels |
| `ACS712_OFFSET_V` | 2.500 | With **zero motor current**, read `A0` and enter it in volts. The ACS712 is ratiometric to its 5 V supply, so the zero point varies slightly from board to board |
| `ACS712_SENS_V_PER_A` | 0.185 | (A0 under load − A0 at 0 A) ÷ current measured with a reference ammeter |
| `FZ0430_FACTOR` | 5.000 | Supply voltage measured with a multimeter ÷ `A1` in volts (for example, 12.10 V / 2.398 V = 5.046) |
| `LM35_V_PER_C` | 0.010 | Usually unchanged. Compare with a reference thermometer |
| `OC_LIMIT_A` | 1.2 | About 1.5 × the motor's normal running current |
| `OV_LIMIT_V` / `UV_LIMIT_V` | 14 / 10 | Acceptable supply window for the motor |
| `OT_LIMIT_C` | 70 | Maximum allowed motor body temperature |
| `DEBOUNCE_WINDOWS` | 3 | Increase to reject longer transients |
| `INRUSH_IGNORE_MS` | 1000 | Increase if the motor's start-up current exceeds the limit for longer |

Set `CAL_DEBUG` back to `0` after calibration.
