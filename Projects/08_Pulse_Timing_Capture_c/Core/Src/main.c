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
 * 08_Pulse_Timing_Capture_c  —  [계층: HAL(입력 캡처·PWM) + 레지스터(SR.CCxOF, CCMRx.ICxF, PSC)]  연구용 펄스 타이밍 측정
 *
 * 하는 일
 *   두 디지털 입력의 상승·하강 시각을 타이머 하드웨어로 잡아, 입력마다 주기·폭과 "A 상승 -> B 상승" 지연을 잰다.
 *   예: 동공반사(PLR) 실험의 빛 자극 트리거(A)와 카메라 프레임 동기(B), 07 자극기 출력(A)과 반응 신호(B).
 *   시각 분해능은 1 us(기본) 또는 15.625 ns(set res 1)이고, 64비트 시각이라 오래 재도 되돌지 않는다.
 *
 * 핀 (모두 Proteus의 STM32F103C8에도 있는 핀)
 *   입력 A  = PA6 (Arduino D12): TIM3_CH1(상승) + CH2(하강, 간접)
 *   입력 B  = PB0 (Arduino A3) : TIM3_CH3(상승) + CH4(하강, 간접)
 *   시험 A  = PA0 (Arduino A0) : TIM2_CH1, 2 Hz, 폭 10 ms
 *   시험 B  = PA1 (Arduino A1) : TIM2_CH2, 같은 주기, 25 ms 뒤 상승  -> 점퍼 A0->D12, A1->A3
 *
 * 02에서 달라진 점
 *   1) app_cap.c: 캡처 콜백 -> 64비트 시각 -> 이벤트 큐 -> 작업이 주기·폭·지연 통계(최소·최대·평균).
 *   2) TIM2 시험 신호 발생기(셸로 주파수·폭·지연 변경).
 *   3) 셸: start / stop / stat / clear, 변수 res, filt, print, t_en, t_hz10, t_w_us, t_dly_us.
 *
 * 작업 표 (s_tasks[], USER CODE 0)
 *   led      500 ms : LD2 토글
 *   cli        5 ms : 셸 (app_cli.c)
 *   cap        2 ms : 이벤트 큐 -> 통계·출력 (app_cap.c)
 *   report    20 ms : stat 명령 때 작업 통계 한 줄씩
 *
 * ISR vs 콜백
 *   ISR  : SysTick_Handler, TIM3_IRQHandler, USART2_IRQHandler (stm32f1xx_it.c)
 *   콜백 : HAL_TIM_IC_CaptureCallback / HAL_TIM_PeriodElapsedCallback (app_cap.c, 시각을 큐에 넣기만), UART 3개 (app_cli.c)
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
#include "app_cap.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
IWDG_HandleTypeDef hiwdg;

TIM_HandleTypeDef htim2;
TIM_HandleTypeDef htim3;

UART_HandleTypeDef huart2;

/* USER CODE BEGIN PV */
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_IWDG_Init(void);
static void MX_USART2_UART_Init(void);
static void MX_TIM2_Init(void);
static void MX_TIM3_Init(void);
void HAL_TIM_MspPostInit(TIM_HandleTypeDef *htim);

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
static uint32_t s_res    = 0;       /* 0 = 1 us 눈금, 1 = 15.625 ns 눈금 */
static uint32_t s_filt   = 0;       /* 입력 필터 ICxF 0~15 */
static uint32_t s_print  = 1;       /* 0 없음, 1 펄스마다, 2 에지마다 CSV */
static uint32_t s_t_en   = 1;       /* 시험 신호 켬 */
static uint32_t s_t_hz10 = 20;      /* 시험 신호 주파수 x 10 (20 = 2 Hz) */
static uint32_t s_t_w    = 10000;   /* 시험 A 펄스 폭 [us] */
static uint32_t s_t_dly  = 25000;   /* 시험 B 상승 지연 [us] */

/* ---- 작업 ------------------------------------------------------------------ */
static void task_led(void) { HAL_GPIO_TogglePin(LD2_GPIO_Port, LD2_Pin); }   /* GPIOA->ODR bit5 */

static uint32_t s_rep_step;
static uint8_t  s_rep_req;
static void task_report(void)       /* stat 명령 때 작업 통계 표를 한 줄씩 (02와 같다) */
{
    if (s_rep_step == 0) { if (!s_rep_req) return; s_rep_req = 0; sched_print_header(); s_rep_step = 2; }
    else { sched_print_task(s_rep_step - 2); s_rep_step = (s_rep_step - 2 + 1 < sched_count()) ? s_rep_step + 1 : 0; }
}

static sched_task_t s_tasks[] = {
    /* name      period  function */
    { "led",      500,   task_led    },
    { "cli",        5,   cli_poll    },
    { "cap",        2,   cap_poll    },   /* app_cap.c */
    { "report",    20,   task_report },
};

/* ---- 셸: 변수 표 ----------------------------------------------------------- */
static void on_res(void)   { cap_set_res((uint8_t)s_res); }
static void on_filt(void)  { cap_set_filter((uint8_t)s_filt); }
static void on_print(void) { cap_set_print((uint8_t)s_print); }
static void on_test(void)  { cap_test((uint8_t)s_t_en, s_t_hz10, s_t_w, s_t_dly); }

static const cli_var_t s_vars[] = {
    /* name        pointer     min   max      changed   help */
    { "res",      &s_res,     0,    1,       on_res,   "0 = 1 us tick (wrap-safe 64-bit), 1 = 15.625 ns tick" },
    { "filt",     &s_filt,    0,    15,      on_filt,  "input filter ICxF (RM0008), 0 = none" },
    { "print",    &s_print,   0,    2,       on_print, "0 = quiet, 1 = per pulse, 2 = CSV per edge" },
    { "t_en",     &s_t_en,    0,    1,       on_test,  "test signal on PA0/PA1" },
    { "t_hz10",   &s_t_hz10,  16,   10000,   on_test,  "test frequency x10 (16 = 1.6 Hz .. 10000 = 1 kHz)" },
    { "t_w_us",   &s_t_w,     10,   600000,  on_test,  "test A pulse width [us] (10 us steps)" },
    { "t_dly_us", &s_t_dly,   10,   600000,  on_test,  "test B rise delay after A rise [us]" },
};

/* ---- 셸: 명령 표 ----------------------------------------------------------- */
static void print_stat(const char *name, const cap_stat_t *s)
{
    printf("  %-10s n %-6lu", name, (unsigned long)s->n);
    if (!s->n) { printf("\n"); return; }
    printf(" mean "); cap_print_ns(s->sum / s->n);
    printf("  min "); cap_print_ns(s->min);
    printf("  max "); cap_print_ns(s->max);
    printf("  p-p "); cap_print_ns(s->max - s->min);
    printf("\n");
}

static void cmd_start(int argc, char **argv) { (void)argc; (void)argv; cap_start(); printf("capture started (tick %lu ps)\n", (unsigned long)cap_tick_ps()); }
static void cmd_stop(int argc, char **argv)  { (void)argc; (void)argv; cap_stop(); }
static void cmd_clear(int argc, char **argv) { (void)argc; (void)argv; cap_start(); }

static void cmd_stat(int argc, char **argv)
{
    (void)argc; (void)argv;
    const cap_stats_t *s = cap_get_stats();
    print_stat("A period", &s->period[0]);
    print_stat("A width",  &s->width[0]);
    print_stat("B period", &s->period[1]);
    print_stat("B width",  &s->width[1]);
    print_stat("A->B lat", &s->lat);
    printf("  edges A %lu/%lu B %lu/%lu  overcapture %lu  queue full %lu  tick %lu ps  filter %lu\n",
           (unsigned long)s->edges[0], (unsigned long)s->edges[1], (unsigned long)s->edges[2], (unsigned long)s->edges[3],
           (unsigned long)s->overcapture, (unsigned long)s->qfull, (unsigned long)cap_tick_ps(), (unsigned long)s_filt);
    s_rep_req = 1;
}

static void cmd_reset(int argc, char **argv) { (void)argc; (void)argv; printf("resetting...\n"); cli_flush(); NVIC_SystemReset(); }

static const cli_cmd_t s_cmds[] = {
    { "start", cmd_start, "clear statistics and start capturing" },
    { "stop",  cmd_stop,  "stop capturing" },
    { "clear", cmd_clear, "same as start" },
    { "stat",  cmd_stat,  "period / width / latency statistics + task statistics" },
    { "reset", cmd_reset, "software reset" },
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
  MX_IWDG_Init();
  MX_USART2_UART_Init();
  MX_TIM2_Init();
  MX_TIM3_Init();
  /* USER CODE BEGIN 2 */
  setvbuf(stdout, NULL, _IONBF, 0);    /* printf를 바로 __io_putchar로 (02와 같다) */
  cli_init(&huart2, s_cmds, sizeof s_cmds / sizeof s_cmds[0], s_vars, sizeof s_vars / sizeof s_vars[0]);

  printf("\n[boot] 08_Pulse_Timing_Capture  SYSCLK=%lu Hz  reset cause:%s%s%s%s\n",
         (unsigned long)SystemCoreClock,
         __HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) ? " IWDG" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST)  ? " SOFTWARE" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PORRST)  ? " POWER-ON" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PINRST)  ? " NRST-PIN" : "");
  __HAL_RCC_CLEAR_RESET_FLAGS();       /* RCC->CSR.RMVF = 1 */

  cap_init(&htim3, &htim2);
  cap_set_print((uint8_t)s_print);
  cap_test((uint8_t)s_t_en, s_t_hz10, s_t_w, s_t_dly);   /* 시험 신호: PA0 = A, PA1 = B */
  cap_start();
  sched_init(s_tasks, sizeof s_tasks / sizeof s_tasks[0]);
  printf("IN A = PA6 (D12), IN B = PB0 (A3). Test: jumper A0->D12, A1->A3. 'stat', 'set print 0', 'set res 1'.\n");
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
  hiwdg.Init.Prescaler = IWDG_PRESCALER_64;
  hiwdg.Init.Reload = 624;
  if (HAL_IWDG_Init(&hiwdg) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN IWDG_Init 2 */
  /* [레지스터] IWDG->KR = 0x5555 (PR/RLR 접근 허용), IWDG->PR = 64 분주 (40kHz/64 = 625Hz), IWDG->RLR = 624 ((624+1)/625Hz = 1.0s),
   * IWDG->KR = 0xCCCC 로 시작 (이후 리셋 외에는 끌 수 없고 LSI 도 자동으로 켜진다). F1 의 IWDG 는 MspInit 이 없다. */
  /* USER CODE END IWDG_Init 2 */

}

/**
  * @brief TIM2 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM2_Init(void)
{

  /* USER CODE BEGIN TIM2_Init 0 */

  /* USER CODE END TIM2_Init 0 */

  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};
  TIM_OC_InitTypeDef sConfigOC = {0};

  /* USER CODE BEGIN TIM2_Init 1 */

  /* USER CODE END TIM2_Init 1 */
  htim2.Instance = TIM2;
  htim2.Init.Prescaler = 639;
  htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim2.Init.Period = 49999;
  htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim2) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim2, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_Init(&htim2) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim2, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 1000;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_HIGH;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim2, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM2;
  sConfigOC.Pulse = 2500;
  if (HAL_TIM_PWM_ConfigChannel(&htim2, &sConfigOC, TIM_CHANNEL_2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM2_Init 2 */
  /* 시험 신호 발생기 (입력 캡처를 점퍼로 시험하기 위한 것):
   *   TIM2: PSC 639 -> 100 kHz (10 us 눈금), ARR 49999 -> 2 Hz.
   *   CH1 (PA0 = A0): PWM 모드 1, CCR1 = 1000 -> 주기 시작에 10 ms High 펄스 ("자극 트리거" 흉내)
   *   CH2 (PA1 = A1): PWM 모드 2, CCR2 = 2500 -> 25 ms 뒤 High로 올라가 주기 끝까지 ("지연된 반응" 흉내)
   *   -> A0 상승과 A1 상승의 간격 = CCR2 x 10 us = 25 ms. 셸 변수 t_hz10, t_w_us, t_dly_us로 바꾼다(app_cap.c). */
  /* USER CODE END TIM2_Init 2 */
  HAL_TIM_MspPostInit(&htim2);

}

/**
  * @brief TIM3 Initialization Function
  * @param None
  * @retval None
  */
static void MX_TIM3_Init(void)
{

  /* USER CODE BEGIN TIM3_Init 0 */

  /* USER CODE END TIM3_Init 0 */

  TIM_ClockConfigTypeDef sClockSourceConfig = {0};
  TIM_MasterConfigTypeDef sMasterConfig = {0};
  TIM_IC_InitTypeDef sConfigIC = {0};

  /* USER CODE BEGIN TIM3_Init 1 */

  /* USER CODE END TIM3_Init 1 */
  htim3.Instance = TIM3;
  htim3.Init.Prescaler = 63;
  htim3.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim3.Init.Period = 65535;
  htim3.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim3.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim3) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim3, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_IC_Init(&htim3) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim3, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigIC.ICPolarity = TIM_INPUTCHANNELPOLARITY_RISING;
  sConfigIC.ICSelection = TIM_ICSELECTION_DIRECTTI;
  sConfigIC.ICPrescaler = TIM_ICPSC_DIV1;
  sConfigIC.ICFilter = 0;
  if (HAL_TIM_IC_ConfigChannel(&htim3, &sConfigIC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigIC.ICPolarity = TIM_INPUTCHANNELPOLARITY_FALLING;
  sConfigIC.ICSelection = TIM_ICSELECTION_INDIRECTTI;
  if (HAL_TIM_IC_ConfigChannel(&htim3, &sConfigIC, TIM_CHANNEL_2) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigIC.ICPolarity = TIM_INPUTCHANNELPOLARITY_RISING;
  sConfigIC.ICSelection = TIM_ICSELECTION_DIRECTTI;
  if (HAL_TIM_IC_ConfigChannel(&htim3, &sConfigIC, TIM_CHANNEL_3) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigIC.ICPolarity = TIM_INPUTCHANNELPOLARITY_FALLING;
  sConfigIC.ICSelection = TIM_ICSELECTION_INDIRECTTI;
  if (HAL_TIM_IC_ConfigChannel(&htim3, &sConfigIC, TIM_CHANNEL_4) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM3_Init 2 */
  /* 입력 캡처 (F1 타이머는 한 채널이 상승 또는 하강 중 하나만 잡는다: CCER.CCxP, RM0008 15.4.9)
   *   입력 A = PA6 (TI1): CH1 = IC1 <- TI1 상승 (CCMR1.CC1S = 01), CH2 = IC2 <- TI1 하강 (CC2S = 10, 간접)
   *   입력 B = PB0 (TI3): CH3 = IC3 <- TI3 상승 (CCMR2.CC3S = 01), CH4 = IC4 <- TI3 하강 (CC4S = 10, 간접)
   *   PA7(TI2)·PB1(TI4) 핀은 쓰지 않는다. PSC 63 -> 1 MHz (1 us), ARR 65535, 넘침(업데이트) 인터럽트로 64비트 시각을 만든다(app_cap.c). */
  /* USER CODE END TIM3_Init 2 */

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
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(B1_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : LD2_Pin */
  GPIO_InitStruct.Pin = LD2_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LD2_GPIO_Port, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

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
