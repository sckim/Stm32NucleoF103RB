/* USER CODE BEGIN Header */
/**
 ******************************************************************************
 * @file           : main.c
 * @brief          : Main program body
 ******************************************************************************
 * @attention
 *
 * Copyright (c) 2026 STMicroelectronics.
 * All rights reserved.
 *
 * This software is licensed under terms that can be found in the LICENSE file
 * in the root directory of this software component.
 * If no LICENSE file comes with this software, it is provided AS-IS.
 *
 ******************************************************************************
 */
/**
 * 05_LowPower_SensorNode_c  —  [계층: HAL (+ CMSIS DWT·PRIMASK)]  02 셸 + I2C 센서 + RTC 알람 + Stop 모드 + BKP
 *
 * 하는 일
 *   MPU6050(I2C1, PB8 SCL / PB9 SDA = Arduino D15/D14 = AD2_extension 실드 J1)을 period_s(기본 5 s)마다 한 번 읽고,
 *   그 사이에는 Stop 모드로 잔다. RTC 알람(EXTI 17)이 깨운다. 기상 횟수와 마지막 온도는 백업 레지스터(BKP)에 남는다.
 *   부팅 직후와 B1(EXTI 13)을 누른 뒤 awake_s(기본 30 s) 동안은 깨어 있어 셸을 쓸 수 있다.
 *
 * 02에서 달라진 점
 *   1) app_node.c: 센서 읽기, 알람 설정, Stop 진입·복구, 기상 원인 구분, BKP 기록.
 *   2) B1은 디바운스 작업 대신 EXTI13 하강 에지 인터럽트이다. Stop 중에는 SysTick이 멈춰 폴링으로는 깨어날 수 없다.
 *   3) IWDG를 최대 타임아웃(PR 256, RLR 4095 -> 17.5~35 s)으로 바꿨다. IWDG는 Stop 중에도 세므로
 *      알람 주기 period_s의 상한을 15 s로 둔다.
 *   4) 셸: sample / sleep / stat / bkp / bkpclr, 변수 period_s, awake_s, dbg.
 *
 * 작업 표 (s_tasks[], AWAKE 동안만 돈다)
 *   led      500 ms : LD2 토글 (깨어 있음 표시)
 *   cli        5 ms : 셸 (app_cli.c)
 *   sample   period : 깨어 있는 동안에도 같은 주기로 측정
 *   node      10 ms : B1 처리, AWAKE 창이 끝나면 SLEEP 반복으로 들어감 (app_node.c)
 *   report    20 ms : stat 명령 때 작업 통계를 한 줄씩
 *
 * 사용 레지스터 (RM0008)
 *   PWR->CR.LPDS·PDDS, SCB->SCR.SLEEPDEEP (Stop 진입), DBGMCU->CR.DBG_STOP (Stop 중 디버거 유지)
 *   RTC->ALRH/ALRL, RTC->CRH.ALRIE, RTC->CRL.ALRF, EXTI 라인 17 (RTC 알람), EXTI 라인 13 + AFIO->EXTICR4 (B1)
 *   BKP->DR1~DR4, PWR->CR.DBP (백업 도메인 쓰기 허용), RCC->BDCR (LSE, RTCSEL, RTCEN)
 *   AFIO->MAPR.I2C1_REMAP (PB8/PB9), IWDG->PR = 6, IWDG->RLR = 4095
 *
 * ISR vs 콜백
 *   ISR  : SysTick_Handler, USART2_IRQHandler, EXTI15_10_IRQHandler, RTC_Alarm_IRQHandler (stm32f1xx_it.c)
 *   콜백 : HAL_GPIO_EXTI_Callback, HAL_RTC_AlarmAEventCallback (app_node.c, 기상 원인 플래그만),
 *          UART 콜백 3개 (app_cli.c)
 */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>
#include <string.h>
#include "app_sched.h"
#include "app_cli.h"
#include "app_node.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define I_RUN_UA   25000U   /* 평균 전류 추정용 Run 전류 [uA]: DS5319 Table 17, HSI 64 MHz 23.9~31.4 mA 사이 값 */
#define I_STOP_UA     14U   /* Stop 전류 [uA]: DS5319 Table 16, 저전력 레귤레이터 3.3 V 전형값(IWDG 끈 조건) */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
I2C_HandleTypeDef hi2c1;

IWDG_HandleTypeDef hiwdg;

RTC_HandleTypeDef hrtc;

UART_HandleTypeDef huart2;

/* USER CODE BEGIN PV */
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_I2C1_Init(void);
static void MX_IWDG_Init(void);
static void MX_RTC_Init(void);
static void MX_USART2_UART_Init(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
/* ---- printf 리다이렉션 (02와 같다: 송신 링에 넣고 바로 반환) ---------------- */
int __io_putchar(int ch)
{
    if (ch == '\n') cli_putc('\r');
    cli_putc((char)ch);
    return ch;
}

/* ---- 설정 변수 (get/set 대상) --------------------------------------------- */
static uint32_t s_period_s = 5;     /* 측정·기상 주기 [s], 최대 15 (IWDG) */
static uint32_t s_awake_s  = 30;    /* 깨어 있는 창 [s] */
static uint32_t s_dbg      = 1;     /* 1 = DBG_STOP (디버거 유지, 전류 큼), 0 = 전류 측정용 */

/* ---- 작업 ------------------------------------------------------------------ */
static void task_led(void)    { HAL_GPIO_TogglePin(LD2_GPIO_Port, LD2_Pin); }   /* GPIOA->ODR bit5 */
static void task_sample(void) { node_sample(); }

static uint32_t s_rep_step;
static uint8_t  s_rep_req;
static void task_report(void)       /* stat 명령 때 작업 통계 표를 한 줄씩 (02와 같은 상태기계) */
{
    if (s_rep_step == 0)
    {
        if (!s_rep_req) return;
        s_rep_req = 0;
        sched_print_header();
        s_rep_step = 2;
    }
    else
    {
        sched_print_task(s_rep_step - 2);
        s_rep_step = (s_rep_step - 2 + 1 < sched_count()) ? s_rep_step + 1 : 0;
    }
}

static sched_task_t s_tasks[] = {
    /* name      period  function */
    { "led",      500,   task_led    },
    { "cli",        5,   cli_poll    },   /* app_cli.c */
    { "sample",  5000,   task_sample },   /* 주기는 set period_s로 바뀐다 */
    { "node",      10,   node_poll   },   /* app_node.c: AWAKE 창이 끝나면 여기서 SLEEP 반복으로 들어간다 */
    { "report",    20,   task_report },
};

/* ---- 셸: 변수 표 ----------------------------------------------------------- */
static void on_cfg(void)
{
    node_config(s_period_s, s_awake_s, (uint8_t)s_dbg);
    sched_set_period((uint32_t)sched_find("sample"), s_period_s * 1000U);
}

static const cli_var_t s_vars[] = {
    /* name        pointer      min  max                 changed  help */
    { "period_s", &s_period_s,  2,  NODE_PERIOD_MAX_S,  on_cfg,  "sample / RTC wake period [s] (<= IWDG min 17.5 s)" },
    { "awake_s",  &s_awake_s,   5,  600,                on_cfg,  "shell window after boot or B1 [s]" },
    { "dbg",      &s_dbg,       0,  1,                  on_cfg,  "1 = keep debugger in Stop (DBG_STOP), 0 = low current" },
};

/* ---- 셸: 명령 표 ----------------------------------------------------------- */
static void cmd_sample(int argc, char **argv) { (void)argc; (void)argv; node_sample(); }
static void cmd_sleep(int argc, char **argv)  { (void)argc; (void)argv; node_sleep_now(); }
static void cmd_bkp(int argc, char **argv)    { (void)argc; (void)argv; node_print_bkp(); }
static void cmd_bkpclr(int argc, char **argv) { (void)argc; (void)argv; node_clear_bkp(); node_print_bkp(); }

static void cmd_stat(int argc, char **argv)
{
    (void)argc; (void)argv;
    const node_stats_t *n = node_get_stats();
    uint64_t stop_ms = (uint64_t)n->slept_s * 1000U, tot = stop_ms + n->run_ms;
    uint32_t avg_ua = tot ? (uint32_t)(((uint64_t)n->run_ms * I_RUN_UA + stop_ms * I_STOP_UA) / tot) : 0;
    printf("  samples %lu  i2c err %lu  wakes rtc %lu btn %lu other %lu  awake left %lu s\n",
           (unsigned long)n->samples, (unsigned long)n->sensor_err, (unsigned long)n->wake_rtc,
           (unsigned long)n->wake_btn, (unsigned long)n->wake_other, (unsigned long)(node_awake_left_ms() / 1000U));
    printf("  sleep loop: stop %lu s, run %lu ms -> duty %lu.%02lu %%, avg current estimate %lu uA (run %u uA, stop %u uA)\n",
           (unsigned long)n->slept_s, (unsigned long)n->run_ms,
           (unsigned long)(tot ? n->run_ms * 100U / tot : 0), (unsigned long)(tot ? (n->run_ms * 10000ULL / tot) % 100U : 0),
           (unsigned long)avg_ua, (unsigned)I_RUN_UA, (unsigned)I_STOP_UA);
    s_rep_req = 1;
}

static void cmd_reset(int argc, char **argv)
{
    (void)argc; (void)argv;
    printf("resetting...\n");
    cli_flush();
    NVIC_SystemReset();
}

static const cli_cmd_t s_cmds[] = {
    { "sample", cmd_sample, "read the sensor now" },
    { "sleep",  cmd_sleep,  "end the awake window now (B1 wakes)" },
    { "stat",   cmd_stat,   "wake counters, duty, current estimate, task statistics" },
    { "bkp",    cmd_bkp,    "show backup registers DR1..DR4" },
    { "bkpclr", cmd_bkpclr, "clear backup counters" },
    { "reset",  cmd_reset,  "software reset (BKP survives)" },
};
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */
  __HAL_DBGMCU_FREEZE_IWDG();                          /* DBGMCU->CR.DBG_IWDG_STOP = 1: 디버거 중단점에서 카운터 정지 (IWDG 시작 전에 설정) */
  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_I2C1_Init();
  MX_IWDG_Init();
  MX_RTC_Init();
  MX_USART2_UART_Init();
  /* USER CODE BEGIN 2 */
  setvbuf(stdout, NULL, _IONBF, 0);    /* printf를 바로 __io_putchar로 (02와 같다) */
  cli_init(&huart2, s_cmds, sizeof s_cmds / sizeof s_cmds[0], s_vars, sizeof s_vars / sizeof s_vars[0]);

  printf("\n[boot] 05_LowPower_SensorNode  SYSCLK=%lu Hz  reset cause:%s%s%s%s\n",
         (unsigned long)SystemCoreClock,
         __HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) ? " IWDG" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST)  ? " SOFTWARE" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PORRST)  ? " POWER-ON" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PINRST)  ? " NRST-PIN" : "");
  __HAL_RCC_CLEAR_RESET_FLAGS();       /* RCC->CSR.RMVF = 1 */

  node_config(s_period_s, s_awake_s, (uint8_t)s_dbg);
  node_init(&hi2c1, &hrtc, &hiwdg);    /* BKP 확인, RTC 클럭 원천 출력, MPU6050 확인 후 센서를 재운다 */
  node_print_bkp();
  sched_init(s_tasks, sizeof s_tasks / sizeof s_tasks[0]);
  sched_set_period((uint32_t)sched_find("sample"), s_period_s * 1000U);
  printf("awake for %lu s (shell). Then Stop + RTC wake every %lu s. B1 = back to shell.\n",
         (unsigned long)s_awake_s, (unsigned long)s_period_s);
  cli_prompt();
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
    sched_run();                 /* 시각이 된 작업만 실행 (비차단) */
    HAL_IWDG_Refresh(&hiwdg);    /* IWDG->KR = 0xAAAA: 루프가 돌고 있다는 증거. 작업이 멈추면 여기에 오지 못한다 */
    /* 저전력이 필요하면 여기서 __WFI()로 다음 인터럽트(SysTick, 1 ms)까지 잠들 수 있다 (05 템플릿 참고). */
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI_DIV2;
  RCC_OscInitStruct.PLL.PLLMUL = RCC_PLL_MUL16;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV2;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_2) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief I2C1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_I2C1_Init(void)
{

  /* USER CODE BEGIN I2C1_Init 0 */

  /* USER CODE END I2C1_Init 0 */

  /* USER CODE BEGIN I2C1_Init 1 */

  /* USER CODE END I2C1_Init 1 */
  hi2c1.Instance = I2C1;
  hi2c1.Init.ClockSpeed = 100000;
  hi2c1.Init.DutyCycle = I2C_DUTYCYCLE_2;
  hi2c1.Init.OwnAddress1 = 0;
  hi2c1.Init.AddressingMode = I2C_ADDRESSINGMODE_7BIT;
  hi2c1.Init.DualAddressMode = I2C_DUALADDRESS_DISABLE;
  hi2c1.Init.OwnAddress2 = 0;
  hi2c1.Init.GeneralCallMode = I2C_GENERALCALL_DISABLE;
  hi2c1.Init.NoStretchMode = I2C_NOSTRETCH_DISABLE;
  if (HAL_I2C_Init(&hi2c1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN I2C1_Init 2 */
  /* HAL_I2C_Init 결과 (PCLK1 = 32 MHz): I2C1->CR2.FREQ = 32, CCR = 160 (표준 모드 100 kHz), TRISE = 33 */
  /* USER CODE END I2C1_Init 2 */

}

/**
  * @brief IWDG Initialization Function
  * @param None
  * @retval None
  */
static void MX_IWDG_Init(void)
{

  /* USER CODE BEGIN IWDG_Init 0 */

  /* USER CODE END IWDG_Init 0 */

  /* USER CODE BEGIN IWDG_Init 1 */

  /* USER CODE END IWDG_Init 1 */
  hiwdg.Instance = IWDG;
  hiwdg.Init.Prescaler = IWDG_PRESCALER_256;
  hiwdg.Init.Reload = 4095;
  if (HAL_IWDG_Init(&hiwdg) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN IWDG_Init 2 */
  /* [레지스터] IWDG->PR = 6 (256 분주), IWDG->RLR = 4095 (최대) -> t = 4096 x 256 / f_LSI
   *   = 26.2 s (40 kHz 공칭), 17.5 s (60 kHz 최단), 35.0 s (30 kHz 최장).
   * IWDG는 Stop·Standby 모드에서도 계속 센다(RM0008 5.3, 19.2). 그래서 잠든 동안에도 최단 17.5 s 안에
   * 깨어나 리프레시해야 하고, RTC 알람 주기(period_s)의 상한을 15 s로 둔다. F1 의 IWDG 는 MspInit 이 없다. */
  /* USER CODE END IWDG_Init 2 */

}

/**
  * @brief RTC Initialization Function
  * @param None
  * @retval None
  */
static void MX_RTC_Init(void)
{

  /* USER CODE BEGIN RTC_Init 0 */

  /* USER CODE END RTC_Init 0 */

  /* USER CODE BEGIN RTC_Init 1 */

  /* USER CODE END RTC_Init 1 */
  hrtc.Instance = RTC;
  hrtc.Init.AsynchPrediv = RTC_AUTO_1_SECOND;
  hrtc.Init.OutPut = RTC_OUTPUTSOURCE_NONE;
  if (HAL_RTC_Init(&hrtc) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN RTC_Init 2 */
  /* [레지스터] AsynchPrediv = RTC_AUTO_1_SECOND: 선택된 RTC 클럭에서 1초 분주비를 자동 계산해 RTC->PRLH/PRLL 에 기록.
   * 백업 도메인 리셋(RCC->BDCR.BDRST)은 절대 하지 않는다 (BKP/RTC 값 유지). 클럭 소스 선택은 HAL_RTC_MspInit 참고. */
  /* USER CODE END RTC_Init 2 */

}

/**
  * @brief USART2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART2_UART_Init(void)
{

  /* USER CODE BEGIN USART2_Init 0 */

  /* USER CODE END USART2_Init 0 */

  /* USER CODE BEGIN USART2_Init 1 */

  /* USER CODE END USART2_Init 1 */
  huart2.Instance = USART2;
  huart2.Init.BaudRate = 115200;
  huart2.Init.WordLength = UART_WORDLENGTH_8B;
  huart2.Init.StopBits = UART_STOPBITS_1;
  huart2.Init.Parity = UART_PARITY_NONE;
  huart2.Init.Mode = UART_MODE_TX_RX;
  huart2.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart2.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART2_Init 2 */
  /* USART2 (ST-Link 가상 COM, PA2=TX / PA3=RX) 기본 폴링 송신용. 클럭/핀 설정은 stm32f1xx_hal_msp.c 의 HAL_UART_MspInit 에 있다. */
  /* USER CODE END USART2_Init 2 */

}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_RESET);

  /*Configure GPIO pin : B1_Pin */
  GPIO_InitStruct.Pin = B1_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_IT_FALLING;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(B1_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : LD2_Pin */
  GPIO_InitStruct.Pin = LD2_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LD2_GPIO_Port, &GPIO_InitStruct);

  /* EXTI interrupt init*/
  HAL_NVIC_SetPriority(EXTI15_10_IRQn, 1, 0);
  HAL_NVIC_EnableIRQ(EXTI15_10_IRQn);

  /* USER CODE BEGIN MX_GPIO_Init_2 */
  /* [레지스터] B1(PC13) 하강 에지 EXTI: AFIO->EXTICR[3] = 포트 C 선택, EXTI->FTSR bit13 = 1, EXTI->IMR bit13 = 1.
   * AFIO 클럭(RCC->APB2ENR.AFIOEN)은 HAL_MspInit 에서 켜진다. NVIC: EXTI15_10_IRQn (우선순위 1) */
  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */
/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1) {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line
     number, ex: printf("Wrong parameters value: file %s on line %d\r\n", file,
     line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
