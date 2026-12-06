# Hardware & Wiring

## Pin Map – STM32F103C8 (Blue Pill)

| Pin | Direction | Connected to | Notes |
|---|---|---|---|
| PA0 | Analog in | ACS712 OUT | 2.5 V at 0 A, 185 mV/A |
| PA1 | Analog in | FZ0430 `S` | Vout = Vin / 5 (12 V → 2.4 V) |
| PA2 | Analog in | LM35 OUT | 10 mV/°C |
| PB12 | Output (open-drain) | Relay module IN | Active-LOW: LOW = coil ON = motor OFF |
| PB13 | Output | Active buzzer + | |
| PB14 | Output | Red LED (330 Ω) | Fault indicator |
| PB15 | Output | Green LED (330 Ω) | Normal indicator |
| PA9 | USART1 TX | ESP32 GPIO16 (RX2) | 115200 8N1, 3.3 V |
| PA10 | USART1 RX | ESP32 GPIO17 (TX2) | |
| PA13 / PA14 | SWD | ST-LINK SWDIO / SWCLK | Programming and debug |

## Motor Power Circuit (12 V)

```
 12 V adapter (+) ──┬──────────────► Relay COM
                    │                Relay NC ──► ACS712 IP+
                    │                             ACS712 IP- ──► Motor (+) ──┐
                    │                                                        │  1N4007
                    │                                                     ───┴─── (stripe → Motor +)
                    │                                                        │
                    └──► FZ0430 VCC (screw terminal)          Motor (-) ─────┘
                                                                  │
 12 V adapter (−) ──┬──────────────────────────────────────────────┘
                    └──► FZ0430 GND (screw terminal)
```

- The relay is wired **normally-closed (NC)**: with the coil off the motor runs, and energising the coil opens the circuit.
- The 1N4007 flyback diode across the motor clamps inductive voltage spikes when the relay opens.
- An inline fuse (about 2 A) in the adapter (+) line is recommended.

## Sensor & Module Power

| Module | VCC | GND | Signal |
|---|---|---|---|
| ACS712-05B | Blue Pill 5V | GND | OUT → PA0 |
| FZ0430 | – (passive divider) | `−` → GND | `S` → PA1 (`+` header pin unused) |
| LM35 | Blue Pill 5V (left pin) | GND (right pin) | middle pin → PA2 |
| Relay module | Blue Pill 5V | GND | IN → PB12 |

## Power, Ground & Programming

- Blue Pill powered from micro-USB; ESP32 powered from its own micro-USB.
- **Common ground:** Blue Pill GND = ESP32 GND = adapter (−) = all module grounds.
- ST-LINK V2: SWDIO → PA13, SWCLK → PA14, GND → GND (3.3 V not connected).
- BOOT0 = 0, BOOT1 = 0 (boot from flash).

## ESP32

| ESP32 pin | Connected to |
|---|---|
| GPIO16 (RX2) | STM32 PA9 (TX) |
| GPIO17 (TX2) | STM32 PA10 (RX) |
| GND | Common GND |

Use an ESP32-WROOM DevKit. On WROVER modules GPIO16/17 are used by the PSRAM.
