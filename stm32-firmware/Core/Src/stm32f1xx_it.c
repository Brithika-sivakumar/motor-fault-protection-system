/*
 * stm32f1xx_it.c - Cortex-M3 exception handlers
 *
 * SVC_Handler and PendSV_Handler are provided by the FreeRTOS port
 * (mapped in FreeRTOSConfig.h). SysTick drives both the HAL tick and
 * the FreeRTOS tick.
 */
#include "main.h"
#include "stm32f1xx_it.h"
#include "FreeRTOS.h"
#include "task.h"

extern void xPortSysTickHandler(void);

void NMI_Handler(void)        { Fault_SafeStop(); }
void HardFault_Handler(void)  { Fault_SafeStop(); }
void MemManage_Handler(void)  { Fault_SafeStop(); }
void BusFault_Handler(void)   { Fault_SafeStop(); }
void UsageFault_Handler(void) { Fault_SafeStop(); }
void DebugMon_Handler(void)   { }

void SysTick_Handler(void)
{
  HAL_IncTick();
  if (xTaskGetSchedulerState() != taskSCHEDULER_NOT_STARTED)
  {
    xPortSysTickHandler();
  }
}
