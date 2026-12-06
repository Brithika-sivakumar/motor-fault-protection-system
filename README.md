# Motor Fault Detection & Protection System

**STM32F103 (FreeRTOS) + ESP32 + ThingSpeak IoT**

An embedded system that continuously monitors a 12 V DC motor for **over-current, over-voltage, under-voltage and over-temperature**.
When it detects a fault it **disconnects the motor through a relay** within a few hundred milliseconds.
It also gives a local alarm (buzzer + red LED) and reports the event to the cloud: **ThingSpeak dashboard + e-mail alert**.

![MCU](https://img.shields.io/badge/MCU-STM32F103C8-03234B)
![RTOS](https://img.shields.io/badge/RTOS-FreeRTOS%2010.3.1-green)
![IDE](https://img.shields.io/badge/IDE-STM32CubeIDE-blue)
![IoT](https://img.shields.io/badge/IoT-ESP32%20%2B%20ThingSpeak-orange)
![License](https://img.shields.io/badge/license-MIT-lightgrey)
![Hardware setup](docs/images/setup.jpg)

---

## Highlights

- **Real-time protection on STM32 (bare-metal HAL + FreeRTOS)**: three prioritised tasks, a queue and a mutex.
- **1 kHz sampling** of three analog channels with **100-sample averaging** (100 ms windows) through the ADC *injected group*. No DMA or interrupt overhead.
- **Debounced fault detection**: a fault must persist for 3 consecutive windows, so short spikes and noise are rejected.
- **Start-up inrush blanking**: the current check is ignored for the first 1 s after boot.
- **Latched fail-safe shutdown**: the motor stays off until a manual reset. The relay also trips on any firmware error (HardFault, stack overflow, malloc failure, stalled sensor task).
- **Two-MCU architecture**: the STM32 handles hard real-time protection, and the ESP32 handles Wi-Fi, HTTP/HTTPS and the cloud. A network problem can never delay a motor shutdown.
- **IoT telemetry**: live current, voltage, temperature and fault code on a ThingSpeak dashboard every 16 s.
- **E-mail alert**: sent once per fault through the ThingSpeak Alerts API, with no repeated mails.
- **Configurable**: all limits and calibration constants are `#define`s at the top of one file.

---

## System Architecture

```mermaid
flowchart LR
    subgraph Power["12 V motor circuit"]
        AD["12 V / 2 A adapter"] --> RL["Relay (COM→NC)"]
        RL --> ACS["ACS712-05B<br/>current sensor"]
        ACS --> M(("DC motor"))
        AD --> FZ["FZ0430<br/>voltage sensor"]
    end

    subgraph STM["STM32F103C8 – FreeRTOS"]
        ST["SensorTask<br/>1 kHz ADC, 100-sample avg"] -->|queue| FT["FaultTask<br/>limits, debounce, latch"]
        FT -->|mutex| CT["CommTask<br/>UART every 16 s"]
    end

    ACS -- PA0 --> ST
    FZ  -- PA1 --> ST
    LM["LM35<br/>temperature"] -- PA2 --> ST
    FT -- PB12 --> RL
    FT -- PB13/14/15 --> IO["Buzzer · Red LED · Green LED"]

    CT -- "USART1 115200<br/>I=..,V=..,T=..,F=.." --> ESP["ESP32<br/>Wi-Fi gateway"]
    ESP -- HTTP --> TS[("ThingSpeak<br/>dashboard")]
    ESP -- HTTPS --> EM["Alerts API<br/>e-mail"]
```

---

## Fault Logic

| Code | Fault | Condition (default) | Debounce |
|:---:|---|---|---|
| 0 | None | – | – |
| 1 | Over-current | I > **1.2 A** (ignored for the first 1 s, start-up inrush) | 3 × 100 ms |
| 2 | Over-voltage | V > **14 V** | 3 × 100 ms |
| 3 | Under-voltage | V < **10 V** | 3 × 100 ms |
| 4 | Over-temperature | T > **70 °C** | 3 × 100 ms |

| State | Relay | Motor | Buzzer | Red LED | Green LED |
|---|---|---|---|---|---|
| Normal | coil OFF (COM–NC closed) | **Running** | off | off | **on** |
| Fault (latched) | coil ON (NC open) | **Stopped** | **on** | **on** | off |
| Firmware error | coil ON | **Stopped** | **on** | **blinking** | off |

The fault is **latched**: the motor stays off until the STM32 RESET button is pressed.

---

## Firmware Design (STM32)

```mermaid
sequenceDiagram
    participant ADC as ADC1 (PA0/PA1/PA2)
    participant S as SensorTask (prio 2)
    participant F as FaultTask (prio 3)
    participant C as CommTask (prio 1)
    participant E as ESP32

    loop every 1 ms
        S->>ADC: injected conversion (3 ch)
    end
    S->>F: queue: averaged sample (every 100 ms)
    F->>F: limits + debounce → latch, drive relay/LEDs/buzzer
    F-->>C: task notification (on new fault)
    loop every 16 s (or immediately on fault)
        C->>E: "I=812,V=12034,T=284,F=0\n"
    end
```

| Task | Priority | Period | Responsibility |
|---|---|---|---|
| `FaultTask` | High (3) | 100 ms (queue driven) | Threshold checks, debounce counters, fault latch, actuators. Watchdogs the sensor path |
| `SensorTask` | Medium (2) | 1 ms (`vTaskDelayUntil`) | Samples 3 ADC channels, averages 100 samples, converts to engineering units |
| `CommTask` | Low (1) | 16 s | Formats and sends the status line to the ESP32 over USART1 |

**Key implementation details**
- **Clock:** 8 MHz HSE → PLL ×9 → **72 MHz**. ADC clock 12 MHz, with 239.5-cycle sample time for the high-impedance divider input.
- **ADC:** the injected group in scan mode converts PA0, PA1 and PA2 in one software trigger. The ADC is self-calibrated at start-up.
- **Shared data:** the status structure is protected by a **mutex**. Samples pass from `SensorTask` to `FaultTask` through a **queue**.
- **Relay output (PB12):** configured as **open-drain**, so the 5 V relay module's own pull-up switches it fully off. PB12 is 5 V tolerant.
- **Fail-safe:** `Error_Handler`, HardFault, the stack-overflow hook and the malloc-failed hook all force the relay into the motor-off state through direct register access.
- **SysTick** drives both the HAL tick and the FreeRTOS tick.
- **Integer-only UART protocol:** no floating-point `printf` is needed on the link.

**Conversions**

| Quantity | Formula |
|---|---|
| Current | `I = abs(V_pin − 2.5 V) / 0.185 V/A` (ACS712-05B) |
| Voltage | `V = V_pin × 5` (FZ0430 divider) |
| Temperature | `T = V_pin / 0.010 V/°C` (LM35) |

---

## IoT Gateway (ESP32)

- Receives `I=<mA>,V=<mV>,T=<0.1 °C>,F=<code>` lines on `Serial2` (GPIO16 RX / GPIO17 TX) and validates them.
- Connects to Wi-Fi and **reconnects automatically**.
- Uploads to ThingSpeak at most every **16 s** (the free tier requires at least 15 s between updates):

  | Field | Data |
  |---|---|
  | field1 | Current (A) |
  | field2 | Voltage (V) |
  | field3 | Temperature (°C) |
  | field4 | Fault code (0–4) |
  | status | Fault text, for example `FAULT OVER-CURRENT` |

- Sends **one e-mail per fault** through the ThingSpeak Alerts API (HTTPS). It re-arms after the STM32 reports `F=0` again, and handles API rate limiting (HTTP 429) with a back-off.
- Prints all activity to the USB serial monitor for debugging.

---

## Hardware

| Component | Purpose |
|---|---|
| STM32F103C8T6 "Blue Pill" | Real-time protection controller |
| ESP32 DevKit (WROOM) | Wi-Fi / cloud gateway |
| ACS712-05B (±5 A, 185 mV/A) | Motor current |
| FZ0430 voltage sensor (÷5) | Supply voltage |
| LM35 (10 mV/°C) | Motor temperature |
| 5 V relay module (active-LOW), NC contact | Motor disconnect |
| Active buzzer, red and green LEDs (330 Ω) | Local alarm and status |
| 12 V DC motor, 12 V / 2 A adapter, 1N4007 flyback diode | Load circuit |
| ST-LINK V2 | SWD programming |

Full pin map and power wiring: **[docs/hardware.md](docs/hardware.md)**

---

## Repository Structure

```
motor-fault-protection-system/
├── stm32-firmware/                 STM32CubeIDE project (HAL + FreeRTOS)
│   ├── Core/
│   │   ├── Inc/                    main.h, FreeRTOSConfig.h, HAL config
│   │   ├── Src/main.c              ← application: tasks, fault logic, tunables
│   │   ├── Src/stm32f1xx_it.c      exception handlers, SysTick
│   │   ├── Src/stm32f1xx_hal_msp.c ADC / UART low-level init
│   │   └── Startup/                startup_stm32f103c8tx.s
│   ├── Drivers/                    STM32F1 HAL + CMSIS (ST)
│   ├── Middlewares/                FreeRTOS kernel 10.3.1
│   └── STM32F103C8TX_FLASH.ld      linker script (64 KB flash / 20 KB RAM)
├── esp32-firmware/
│   └── ESP32_MotorMonitor/
│       ├── ESP32_MotorMonitor.ino  UART parser, Wi-Fi, ThingSpeak, e-mail
│       └── secrets.example.h       template for Wi-Fi / API keys
└── docs/
    ├── hardware.md                 wiring and pin map
    ├── calibration.md              calibration procedure
    └── testing.md                  bench test plan
```

---

## Build & Flash

### STM32 (STM32CubeIDE + STM32CubeProgrammer)
1. In STM32CubeIDE: **File → Import → General → Existing Projects into Workspace**, then select `stm32-firmware/`.
2. **Project → Build Project** produces `Debug/MotorFault.elf`.
   (For a `.hex`, enable *Properties → C/C++ Build → Settings → MCU Post build outputs → Convert to Intel Hex*.)
3. Connect the ST-LINK V2 (SWDIO → PA13, SWCLK → PA14, GND).
4. In STM32CubeProgrammer: **ST-LINK → Connect → Erasing & Programming**. Select the `.elf`/`.hex` and click **Start Programming**.
   Or from the command line:
   ```
   STM32_Programmer_CLI -c port=SWD -w MotorFault.elf -v -rst
   ```

### ESP32 (Arduino IDE)
1. Install the **esp32 by Espressif** board package.
2. Copy `secrets.example.h` to `secrets.h` and enter your Wi-Fi credentials, ThingSpeak Write API key and Alerts API key.
3. Board: **ESP32 Dev Module**. Upload, then open the Serial Monitor at 115200 baud.

### ThingSpeak
Create a channel with **Field 1 to Field 4** (Current, Voltage, Temperature, Fault code).
Your Alerts API key is under *My Profile*.

---

## Configuration

All tunables are at the top of [`stm32-firmware/Core/Src/main.c`](stm32-firmware/Core/Src/main.c):

```c
#define OC_LIMIT_A              1.20f    // over-current threshold
#define OV_LIMIT_V              14.0f    // over-voltage threshold
#define UV_LIMIT_V              10.0f    // under-voltage threshold
#define OT_LIMIT_C              70.0f    // over-temperature threshold
#define DEBOUNCE_WINDOWS        3U       // consecutive 100 ms windows
#define INRUSH_IGNORE_MS        1000U    // start-up current blanking

#define VDDA_V                  3.300f   // ADC reference (measured 3.3 V rail)
#define ACS712_OFFSET_V         2.500f   // ACS712 zero-current output
#define ACS712_SENS_V_PER_A     0.185f
#define FZ0430_FACTOR           5.000f
#define LM35_V_PER_C            0.010f
```

See **[docs/calibration.md](docs/calibration.md)** for the calibration procedure and **[docs/testing.md](docs/testing.md)** for the bench test plan.

---

## Skills Demonstrated

`Embedded C` · `STM32 HAL` · `FreeRTOS (tasks, queues, mutexes, notifications)` · `ADC sampling & signal averaging` ·
`UART protocol design` · `Fault detection & debouncing` · `Fail-safe design` · `ESP32 / Arduino` ·
`Wi-Fi & HTTP/HTTPS REST APIs` · `IoT cloud (ThingSpeak)` · `Sensor interfacing & calibration` · `SWD debugging (ST-LINK)`

---

## Future Improvements

- Independent watchdog (IWDG), with the fault latch kept in backup registers
- Over-current detection by hardware comparator or ADC analog watchdog, for microsecond response
- Fault history logged to flash, plus a remote reset command from the dashboard
- Motor speed control (PWM) with soft-start

---

## License

MIT. See [LICENSE](LICENSE). The STM32 HAL/CMSIS (ST) and the FreeRTOS kernel keep their own licenses, included in their folders.
