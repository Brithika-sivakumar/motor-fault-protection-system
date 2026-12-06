/*
 * main.c - Motor Fault Detection & Protection System
 *          STM32F103C8 (Blue Pill) + FreeRTOS, STM32CubeIDE / HAL
 *
 * Tasks
 *   FaultTask  (prio 3, high)   : limit checks + debounce, relay/buzzer/LEDs, fault latch
 *   SensorTask (prio 2, medium) : samples PA0/PA1/PA2 every 1 ms, 100-sample average -> queue
 *   CommTask   (prio 1, low)    : every 16 s sends "I=<mA>,V=<mV>,T=<0.1C>,F=<code>\n" on USART1
 *
 * Relay (NC wiring, active-LOW module):
 *   normal -> PB12 released (open-drain high-Z) -> coil OFF -> COM-NC closed -> motor RUNS
 *   fault  -> PB12 driven LOW                    -> coil ON  -> NC opens     -> motor STOPS
 *   The fault is latched until the Blue Pill RESET button is pressed.
 */
#include "main.h"
#include <stdio.h>
#include <string.h>
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "semphr.h"

/* =====================================================================
 *  USER-TUNABLE FAULT LIMITS
 * ===================================================================== */
#define OC_LIMIT_A              1.20f    /* over-current  : I > 1.2 A   */
#define OV_LIMIT_V              14.0f    /* over-voltage  : V > 14 V    */
#define UV_LIMIT_V              10.0f    /* under-voltage : V < 10 V    */
#define OT_LIMIT_C              70.0f    /* over-temp     : T > 70 degC */
#define DEBOUNCE_WINDOWS        3U       /* consecutive 100 ms windows  */
#define INRUSH_IGNORE_MS        1000U    /* no current check for 1 s after boot */

/* =====================================================================
 *  CALIBRATION VALUES  (see README.md -> "Calibration")
 * ===================================================================== */
#define VDDA_V                  3.300f   /* measure the Blue Pill 3.3V pin with a meter */
#define ACS712_OFFSET_V         2.500f   /* ACS712 output at 0 A (measure with motor stopped) */
#define ACS712_SENS_V_PER_A     0.185f   /* ACS712-05B: 185 mV/A */
#define FZ0430_FACTOR           5.000f   /* Vin = Vpin * factor (nominal 5) */
#define LM35_V_PER_C            0.010f   /* 10 mV/degC */

/* =====================================================================
 *  TIMING / COMMUNICATION
 * ===================================================================== */
#define SAMPLE_PERIOD_MS        1U
#define SAMPLES_PER_WINDOW      100U     /* 100 x 1 ms = 100 ms window */
#define COMM_PERIOD_MS          16000U   /* status line to ESP32 every 16 s */
#define SEND_ON_FAULT_NOW       1        /* 1 = also send one line the moment a fault latches */
#define CAL_DEBUG               0        /* 1 = extra "DBG ..." line every second (raw pin volts, for calibration) */
#define CAL_DEBUG_PERIOD_MS     1000U

/* ===================================================================== */

typedef struct
{
  float pinA0_V;     /* raw pin voltages (for calibration) */
  float pinA1_V;
  float pinA2_V;
  float current_A;
  float voltage_V;
  float temp_C;
} SensorSample_t;

typedef struct
{
  SensorSample_t s;
  uint8_t fault;     /* 0..4 */
  uint8_t latched;
} SystemStatus_t;

ADC_HandleTypeDef  hadc1;
UART_HandleTypeDef huart1;

static SystemStatus_t    g_status;        /* shared, protected by g_statusMutex */
static SemaphoreHandle_t g_statusMutex;
static QueueHandle_t     g_sampleQueue;
static TaskHandle_t      g_commTaskHandle;

static void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_ADC1_Init(void);
static void MX_USART1_UART_Init(void);
static void Outputs_Apply(uint8_t fault);
static void SensorTask(void *arg);
static void FaultTask(void *arg);
static void CommTask(void *arg);

/* --------------------------------------------------------------------- */
int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MX_GPIO_Init();          /* outputs go to the safe "normal" state first */
  MX_ADC1_Init();
  MX_USART1_UART_Init();

  memset(&g_status, 0, sizeof(g_status));
  Outputs_Apply(FAULT_NONE);

  g_statusMutex = xSemaphoreCreateMutex();
  g_sampleQueue = xQueueCreate(4, sizeof(SensorSample_t));
  if (g_statusMutex == NULL || g_sampleQueue == NULL)
  {
    Error_Handler();
  }

  if (xTaskCreate(FaultTask,  "Fault",  192, NULL, 3, NULL) != pdPASS ||
      xTaskCreate(SensorTask, "Sensor", 192, NULL, 2, NULL) != pdPASS ||
      xTaskCreate(CommTask,   "Comm",   320, NULL, 1, &g_commTaskHandle) != pdPASS)
  {
    Error_Handler();
  }

  vTaskStartScheduler();

  /* Only reached if there was not enough heap for the idle task */
  Error_Handler();
  for (;;) { }
}

/* --------------------------------------------------------------------- */
/*  Helpers                                                              */
/* --------------------------------------------------------------------- */
static int32_t round_i32(float x)
{
  return (x >= 0.0f) ? (int32_t)(x + 0.5f) : (int32_t)(x - 0.5f);
}

/* One conversion of the 3 injected channels (rank1=PA0, rank2=PA1, rank3=PA2) */
static HAL_StatusTypeDef ADC_ReadAll(uint16_t raw[3])
{
  if (HAL_ADCEx_InjectedStart(&hadc1) != HAL_OK)
  {
    return HAL_ERROR;
  }
  if (HAL_ADCEx_InjectedPollForConversion(&hadc1, 2) != HAL_OK)
  {
    HAL_ADCEx_InjectedStop(&hadc1);
    return HAL_ERROR;
  }
  raw[0] = (uint16_t)HAL_ADCEx_InjectedGetValue(&hadc1, ADC_INJECTED_RANK_1);
  raw[1] = (uint16_t)HAL_ADCEx_InjectedGetValue(&hadc1, ADC_INJECTED_RANK_2);
  raw[2] = (uint16_t)HAL_ADCEx_InjectedGetValue(&hadc1, ADC_INJECTED_RANK_3);
  return HAL_OK;   /* ADC stays enabled for the next 1 ms sample */
}

static void Outputs_Apply(uint8_t fault)
{
  if (fault != FAULT_NONE)
  {
    HAL_GPIO_WritePin(OUT_PORT, RELAY_PIN,     GPIO_PIN_RESET);  /* coil ON -> motor OFF */
    HAL_GPIO_WritePin(OUT_PORT, BUZZER_PIN,    GPIO_PIN_SET);
    HAL_GPIO_WritePin(OUT_PORT, LED_RED_PIN,   GPIO_PIN_SET);
    HAL_GPIO_WritePin(OUT_PORT, LED_GREEN_PIN, GPIO_PIN_RESET);
  }
  else
  {
    HAL_GPIO_WritePin(OUT_PORT, RELAY_PIN,     GPIO_PIN_SET);    /* released (high-Z) -> motor ON */
    HAL_GPIO_WritePin(OUT_PORT, BUZZER_PIN,    GPIO_PIN_RESET);
    HAL_GPIO_WritePin(OUT_PORT, LED_RED_PIN,   GPIO_PIN_RESET);
    HAL_GPIO_WritePin(OUT_PORT, LED_GREEN_PIN, GPIO_PIN_SET);
  }
}

/* --------------------------------------------------------------------- */
/*  SensorTask: 1 ms sampling, 100-sample average, result -> queue        */
/* --------------------------------------------------------------------- */
static void SensorTask(void *arg)
{
  (void)arg;
  uint32_t sum[3] = {0, 0, 0};
  uint32_t n = 0;
  TickType_t lastWake = xTaskGetTickCount();
  const float k = VDDA_V / 4095.0f;

  for (;;)
  {
    vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(SAMPLE_PERIOD_MS));

    uint16_t raw[3];
    if (ADC_ReadAll(raw) != HAL_OK)
    {
      continue;             /* skip this sample; FaultTask watchdogs the queue */
    }
    sum[0] += raw[0];
    sum[1] += raw[1];
    sum[2] += raw[2];

    if (++n >= SAMPLES_PER_WINDOW)
    {
      SensorSample_t s;
      s.pinA0_V = ((float)sum[0] / (float)n) * k;
      s.pinA1_V = ((float)sum[1] / (float)n) * k;
      s.pinA2_V = ((float)sum[2] / (float)n) * k;

      float d = s.pinA0_V - ACS712_OFFSET_V;
      s.current_A = ((d < 0.0f) ? -d : d) / ACS712_SENS_V_PER_A;
      s.voltage_V = s.pinA1_V * FZ0430_FACTOR;
      s.temp_C    = s.pinA2_V / LM35_V_PER_C;

      (void)xQueueSend(g_sampleQueue, &s, 0);

      sum[0] = sum[1] = sum[2] = 0;
      n = 0;
    }
  }
}

/* --------------------------------------------------------------------- */
/*  FaultTask: debounce, latch, drive outputs                            */
/* --------------------------------------------------------------------- */
static void FaultTask(void *arg)
{
  (void)arg;
  uint8_t cnt[5] = {0, 0, 0, 0, 0};   /* index = fault code */
  SensorSample_t s;

  for (;;)
  {
    /* A window arrives every 100 ms. If none for 1 s the sensor path is dead:
       stop the motor (fail-safe). */
    if (xQueueReceive(g_sampleQueue, &s, pdMS_TO_TICKS(1000)) != pdTRUE)
    {
      Error_Handler();
    }

    uint8_t cond[5];
    cond[FAULT_NONE]         = 0;
    cond[FAULT_OVERCURRENT]  = (xTaskGetTickCount() >= pdMS_TO_TICKS(INRUSH_IGNORE_MS)) &&
                               (s.current_A > OC_LIMIT_A);
    cond[FAULT_OVERVOLTAGE]  = (s.voltage_V > OV_LIMIT_V);
    cond[FAULT_UNDERVOLTAGE] = (s.voltage_V < UV_LIMIT_V);
    cond[FAULT_OVERTEMP]     = (s.temp_C > OT_LIMIT_C);

    uint8_t detected = FAULT_NONE;
    for (uint8_t i = 1; i <= 4; i++)
    {
      cnt[i] = cond[i] ? (uint8_t)((cnt[i] < 255U) ? cnt[i] + 1U : 255U) : 0U;
      if (detected == FAULT_NONE && cnt[i] >= DEBOUNCE_WINDOWS)
      {
        detected = i;
      }
    }

    uint8_t justTripped = 0;
    uint8_t active;

    xSemaphoreTake(g_statusMutex, portMAX_DELAY);
    g_status.s = s;
    if (!g_status.latched && detected != FAULT_NONE)
    {
      g_status.fault   = detected;
      g_status.latched = 1;
      justTripped      = 1;
    }
    active = g_status.fault;
    xSemaphoreGive(g_statusMutex);

    Outputs_Apply(active);   /* re-asserted every 100 ms */

#if SEND_ON_FAULT_NOW
    if (justTripped)
    {
      xTaskNotifyGive(g_commTaskHandle);
    }
#endif
  }
}

/* --------------------------------------------------------------------- */
/*  CommTask: UART line to ESP32                                         */
/* --------------------------------------------------------------------- */
static void UART_SendStr(const char *str, int len)
{
  if (len > 0)
  {
    (void)HAL_UART_Transmit(&huart1, (uint8_t *)str, (uint16_t)len, 100);
  }
}

static TickType_t remaining(TickType_t now, TickType_t last, TickType_t period)
{
  TickType_t el = now - last;
  return (el >= period) ? 0 : (period - el);
}

static void CommTask(void *arg)
{
  (void)arg;
  char line[96];
  const TickType_t commPeriod = pdMS_TO_TICKS(COMM_PERIOD_MS);
  TickType_t lastSend = xTaskGetTickCount();
#if CAL_DEBUG
  const TickType_t dbgPeriod = pdMS_TO_TICKS(CAL_DEBUG_PERIOD_MS);
  TickType_t lastDbg = lastSend;
#endif

  for (;;)
  {
    TickType_t now  = xTaskGetTickCount();
    TickType_t wait = remaining(now, lastSend, commPeriod);
#if CAL_DEBUG
    TickType_t w2 = remaining(now, lastDbg, dbgPeriod);
    if (w2 < wait) wait = w2;
#endif
    uint32_t notified = ulTaskNotifyTake(pdTRUE, wait);
    now = xTaskGetTickCount();

    SystemStatus_t st;
    xSemaphoreTake(g_statusMutex, portMAX_DELAY);
    st = g_status;
    xSemaphoreGive(g_statusMutex);

    if (notified || remaining(now, lastSend, commPeriod) == 0)
    {
      int len = snprintf(line, sizeof(line), "I=%ld,V=%ld,T=%ld,F=%u\n",
                         (long)round_i32(st.s.current_A * 1000.0f),
                         (long)round_i32(st.s.voltage_V * 1000.0f),
                         (long)round_i32(st.s.temp_C * 10.0f),
                         (unsigned)st.fault);
      UART_SendStr(line, len);
      lastSend = now;
    }

#if CAL_DEBUG
    if (remaining(now, lastDbg, dbgPeriod) == 0)
    {
      int len = snprintf(line, sizeof(line),
                         "DBG A0=%ldmV A1=%ldmV A2=%ldmV I=%ldmA V=%ldmV T=%ld F=%u\n",
                         (long)round_i32(st.s.pinA0_V * 1000.0f),
                         (long)round_i32(st.s.pinA1_V * 1000.0f),
                         (long)round_i32(st.s.pinA2_V * 1000.0f),
                         (long)round_i32(st.s.current_A * 1000.0f),
                         (long)round_i32(st.s.voltage_V * 1000.0f),
                         (long)round_i32(st.s.temp_C * 10.0f),
                         (unsigned)st.fault);
      UART_SendStr(line, len);
      lastDbg = now;
    }
#endif
  }
}

/* --------------------------------------------------------------------- */
/*  Peripheral init                                                      */
/* --------------------------------------------------------------------- */
static void SystemClock_Config(void)
{
  RCC_OscInitTypeDef osc = {0};
  RCC_ClkInitTypeDef clk = {0};

  /* 8 MHz crystal -> PLL x9 -> 72 MHz */
  osc.OscillatorType      = RCC_OSCILLATORTYPE_HSE;
  osc.HSEState            = RCC_HSE_ON;
  osc.HSEPredivValue      = RCC_HSE_PREDIV_DIV1;
  osc.HSIState            = RCC_HSI_ON;
  osc.PLL.PLLState        = RCC_PLL_ON;
  osc.PLL.PLLSource       = RCC_PLLSOURCE_HSE;
  osc.PLL.PLLMUL          = RCC_PLL_MUL9;
  if (HAL_RCC_OscConfig(&osc) != HAL_OK)
  {
    Error_Handler();
  }

  clk.ClockType      = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                       RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
  clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
  clk.AHBCLKDivider  = RCC_SYSCLK_DIV1;
  clk.APB1CLKDivider = RCC_HCLK_DIV2;     /* 36 MHz max */
  clk.APB2CLKDivider = RCC_HCLK_DIV1;
  if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
}

static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef g = {0};
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();   /* OSC_IN/OSC_OUT */

  /* Preload levels before switching pins to output (no glitch on the relay) */
  HAL_GPIO_WritePin(OUT_PORT, RELAY_PIN, GPIO_PIN_SET);
  HAL_GPIO_WritePin(OUT_PORT, BUZZER_PIN | LED_RED_PIN | LED_GREEN_PIN, GPIO_PIN_RESET);

  /* Relay IN: open-drain. "High" = released, the module's own pull-up to 5V
     turns the opto fully off (a 3.3V push-pull high may not, on 5V modules).
     PB12 is 5V tolerant. */
  g.Pin   = RELAY_PIN;
  g.Mode  = GPIO_MODE_OUTPUT_OD;
  g.Pull  = GPIO_NOPULL;
  g.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(OUT_PORT, &g);

  g.Pin   = BUZZER_PIN | LED_RED_PIN | LED_GREEN_PIN;
  g.Mode  = GPIO_MODE_OUTPUT_PP;
  HAL_GPIO_Init(OUT_PORT, &g);
}

static void MX_ADC1_Init(void)
{
  hadc1.Instance                   = ADC1;
  hadc1.Init.ScanConvMode          = ADC_SCAN_ENABLE;
  hadc1.Init.ContinuousConvMode    = DISABLE;
  hadc1.Init.DiscontinuousConvMode = DISABLE;
  hadc1.Init.ExternalTrigConv      = ADC_SOFTWARE_START;
  hadc1.Init.DataAlign             = ADC_DATAALIGN_RIGHT;
  hadc1.Init.NbrOfConversion       = 1;
  if (HAL_ADC_Init(&hadc1) != HAL_OK)
  {
    Error_Handler();
  }

  /* Injected group: 3 channels, longest sample time (FZ0430 divider is ~6 kohm) */
  ADC_InjectionConfTypeDef inj = {0};
  inj.InjectedNbrOfConversion       = 3;
  inj.InjectedSamplingTime          = ADC_SAMPLETIME_239CYCLES_5;
  inj.ExternalTrigInjecConv         = ADC_INJECTED_SOFTWARE_START;
  inj.AutoInjectedConv              = DISABLE;
  inj.InjectedDiscontinuousConvMode = DISABLE;
  inj.InjectedOffset                = 0;

  const uint32_t ch[3]   = { CURRENT_ADC_CH, VOLTAGE_ADC_CH, TEMP_ADC_CH };
  const uint32_t rank[3] = { ADC_INJECTED_RANK_1, ADC_INJECTED_RANK_2, ADC_INJECTED_RANK_3 };
  for (int i = 0; i < 3; i++)
  {
    inj.InjectedChannel = ch[i];
    inj.InjectedRank    = rank[i];
    if (HAL_ADCEx_InjectedConfigChannel(&hadc1, &inj) != HAL_OK)
    {
      Error_Handler();
    }
  }

  if (HAL_ADCEx_Calibration_Start(&hadc1) != HAL_OK)
  {
    Error_Handler();
  }
}

static void MX_USART1_UART_Init(void)
{
  huart1.Instance          = USART1;
  huart1.Init.BaudRate     = 115200;
  huart1.Init.WordLength   = UART_WORDLENGTH_8B;
  huart1.Init.StopBits     = UART_STOPBITS_1;
  huart1.Init.Parity       = UART_PARITY_NONE;
  huart1.Init.Mode         = UART_MODE_TX_RX;
  huart1.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
  huart1.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart1) != HAL_OK)
  {
    Error_Handler();
  }
}

/* --------------------------------------------------------------------- */
/*  Fail-safe handling                                                   */
/* --------------------------------------------------------------------- */
/* Any unexpected error: motor OFF, buzzer ON, red LED BLINKING (a normal
   latched fault keeps the red LED steady). Uses raw registers so it also
   works from HardFault before the HAL is up. Leave with RESET. */
void Fault_SafeStop(void)
{
  __disable_irq();
  RCC->APB2ENR |= RCC_APB2ENR_IOPBEN;
  (void)RCC->APB2ENR;

  GPIOB->BSRR = (1U << 12);                         /* relay released while reconfiguring */
  uint32_t crh = GPIOB->CRH;
  crh &= ~(0xFFFFU << 16);                          /* PB12..PB15 */
  crh |=  (0x6U << 16)                              /* PB12: output 2 MHz open-drain */
       |  (0x2U << 20) | (0x2U << 24) | (0x2U << 28); /* PB13..15: output 2 MHz push-pull */
  GPIOB->CRH = crh;

  GPIOB->BRR  = (1U << 12) | (1U << 15);            /* relay ON (motor OFF), green OFF */
  GPIOB->BSRR = (1U << 13);                         /* buzzer ON */

  for (;;)
  {
    GPIOB->ODR ^= (1U << 14);                       /* blink red */
    for (volatile uint32_t i = 0; i < 600000U; i++) { }
  }
}

void Error_Handler(void)
{
  Fault_SafeStop();
}

void vAssertCalled(const char *file, int line)
{
  (void)file; (void)line;
  Fault_SafeStop();
}

void vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
  (void)xTask; (void)pcTaskName;
  Fault_SafeStop();
}

void vApplicationMallocFailedHook(void)
{
  Fault_SafeStop();
}

#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
  (void)file; (void)line;
  Fault_SafeStop();
}
#endif
