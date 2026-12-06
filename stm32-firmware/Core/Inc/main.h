/*
 * main.h - Motor Fault Detection & Protection System (STM32F103C8 Blue Pill)
 */
#ifndef MAIN_H
#define MAIN_H

#include "stm32f1xx_hal.h"

/* ---------------- Pin map (matches the wiring) ---------------- */
/* Analog inputs (GPIOA) */
#define CURRENT_ADC_CH      ADC_CHANNEL_0   /* PA0  <- ACS712 OUT   */
#define VOLTAGE_ADC_CH      ADC_CHANNEL_1   /* PA1  <- FZ0430 S     */
#define TEMP_ADC_CH         ADC_CHANNEL_2   /* PA2  <- LM35 OUT     */

/* Outputs (GPIOB) */
#define OUT_PORT            GPIOB
#define RELAY_PIN           GPIO_PIN_12     /* active-LOW relay module IN (open-drain) */
#define BUZZER_PIN          GPIO_PIN_13     /* active buzzer +          */
#define LED_RED_PIN         GPIO_PIN_14     /* red LED via 330 ohm      */
#define LED_GREEN_PIN       GPIO_PIN_15     /* green LED via 330 ohm    */

/* UART to ESP32: USART1 PA9 (TX) / PA10 (RX) */

/* Fault codes */
#define FAULT_NONE          0U
#define FAULT_OVERCURRENT   1U
#define FAULT_OVERVOLTAGE   2U
#define FAULT_UNDERVOLTAGE  3U
#define FAULT_OVERTEMP      4U

void Error_Handler(void);
void Fault_SafeStop(void) __attribute__((noreturn));

#endif /* MAIN_H */
