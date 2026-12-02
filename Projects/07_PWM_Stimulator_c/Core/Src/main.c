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
 * 07_PWM_Stimulator_c  —  [계층: HAL + 레지스터(TIMx PSC/ARR/CCR/CCMR/CCER, AFIO MAPR)]  연구용 2채널 PWM 자극 출력
 *
 * 하는 일
 *   채널 A(TIM2_CH2, PB3 = D3 -> 실드 J7)와 채널 B(TIM3_CH1, PB4 = D5 -> 실드 J8)에서 주파수·듀티·버스트를
 *   셸로 정한 PWM 펄스열을 낸다. PEMF 코일 드라이버, LED 광자극, 서보 등 바깥 구동단의 제어 신호로 쓴다.
 *   세션 시간 제한(limit_s)이 지나면 자동으로 멈추고, B1을 누르면 즉시 멈춘다(비상 정지).
 *
 * 02에서 달라진 점
 *   1) app_stim.c: 주파수 -> PSC/ARR 자동 선택, 듀티 -> CCR, 프리로드로 실행 중 변경, OCxM 강제 비활성으로 즉시 정지.
 *   2) 핀: PB3은 JTDO, PB4는 NJTRST가 리셋 기본값이다. HAL_MspInit의 SWJ_CFG = 010(SWD만)으로 풀고,
 *      TIM2 부분 리맵 1(PB3 = TIM2_CH2), TIM3 부분 리맵(PB4 = TIM3_CH1)으로 타이머에 연결한다(stm32f1xx_hal_msp.c).
 *   3) 기본 극성은 "자극 = Low, 휴지 = High"이다. 실드 J7·J8은 MCU가 리셋되거나 핀이 떠 있으면 High가 되기 때문이다(app_stim.c).
 *
 * 작업 표 (s_tasks[], USER CODE 0)
 *   led      100 ms : 출력 중 켜짐, 멈춤 중 1 s 간격 깜빡임
 *   button    10 ms : B1 디바운스, 눌림 확정 즉시 정지 (시작은 셸 start로만)
 *   cli        5 ms : 셸 (app_cli.c)
 *   stim       1 ms : 버스트 켜고 끄기, 세션 시간 제한 (app_stim.c)
 *   report    20 ms : stat 명령 때 작업 통계 한 줄씩
 *
 * 안전: 이 템플릿은 제어 신호만 만든다. 코일·전극·광원을 직접 구동하지 않는다. 사람에게 자극을 줄 때의 안전,
 *       절연, 승인 절차는 연구자의 책임이다. README의 "안전" 절을 먼저 읽는다.
 *
 * ISR vs 콜백
 *   ISR  : SysTick_Handler, USART2_IRQHandler.  콜백: UART 3개(app_cli.c).
 *   PWM 파형은 타이머 하드웨어가 만들므로 인터럽트가 없다.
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
#include "app_stim.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define LIMIT_S_DEFAULT  600U   /* 세션 시간 제한 기본값 [s] */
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

/* ---- 설정 변수: 채널 설정은 app_stim의 구조체를 직접 가리킨다 ------------------- */
static uint32_t s_pol   = 0;                 /* 0 = 자극 Low(휴지 High, 실드 기본), 1 = 자극 High */
static uint32_t s_limit = LIMIT_S_DEFAULT;   /* 세션 시간 제한 [s] */

/* ---- 작업 ------------------------------------------------------------------ */
static void task_led(void)                   /* 출력 중 켜짐, 멈춤 중 1 s 간격 깜빡임 */
{
    GPIO_PinState on = stim_running() ? GPIO_PIN_SET : (((HAL_GetTick() / 500U) & 1U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
    HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, on);            /* GPIOA->BSRR bit5 / bit21 */
}

static uint8_t s_btn_hist = 0x07, s_btn_pressed;
static void task_button(void)                /* B1 = 비상 정지. 눌림이 확정되는 순간(20~30 ms) 바로 멈춘다 */
{
    uint8_t raw = (HAL_GPIO_ReadPin(B1_GPIO_Port, B1_Pin) == GPIO_PIN_SET);   /* GPIOC->IDR bit13 */
    s_btn_hist = (uint8_t)(((s_btn_hist << 1) | raw) & 0x07);
    if (!s_btn_pressed && s_btn_hist == 0x00)
    {
        s_btn_pressed = 1;
        if (stim_running()) { stim_stop(); printf("[B1] STOP\n"); }
    }
    else if (s_btn_pressed && s_btn_hist == 0x07) s_btn_pressed = 0;
}

static uint8_t s_was_running;
static void task_stim(void)
{
    stim_poll();
    if (s_was_running && !stim_running()) printf("[stim] stopped (limit %lu s or stop)\n", (unsigned long)s_limit);
    s_was_running = stim_running();
}

static uint32_t s_rep_step;
static uint8_t  s_rep_req;
static void task_report(void)                /* stat 명령 때 작업 통계 표를 한 줄씩 (02와 같다) */
{
    if (s_rep_step == 0) { if (!s_rep_req) return; s_rep_req = 0; sched_print_header(); s_rep_step = 2; }
    else { sched_print_task(s_rep_step - 2); s_rep_step = (s_rep_step - 2 + 1 < sched_count()) ? s_rep_step + 1 : 0; }
}

static sched_task_t s_tasks[] = {
    /* name      period  function */
    { "led",      100,   task_led    },
    { "button",    10,   task_button },
    { "cli",        5,   cli_poll    },
    { "stim",       1,   task_stim   },
    { "report",    20,   task_report },
};

/* ---- 셸: 변수 표 ----------------------------------------------------------- */
static void on_a(void)   { stim_apply(0); }
static void on_b(void)   { stim_apply(1); }
static void on_pol(void) { stim_set_active_high((uint8_t)s_pol); }

#define A (&g_stim_cfg[0])
#define B (&g_stim_cfg[1])
static const cli_var_t s_vars[] = {
    /* name        pointer        min            max            changed  help */
    { "a_hz10",   &A->hz10,       STIM_HZ10_MIN, STIM_HZ10_MAX, on_a,   "A (J7, PB3) frequency x10, e.g. 100 = 10.0 Hz" },
    { "a_duty10", &A->duty10,     0,             1000,          on_a,   "A duty x10, e.g. 250 = 25.0 %" },
    { "a_on",     &A->on_ms,      0,             60000,         NULL,   "A burst on [ms], 0 = continuous" },
    { "a_off",    &A->off_ms,     0,             60000,         NULL,   "A burst off [ms]" },
    { "a_en",     &A->en,         0,             1,             NULL,   "A enabled at start" },
    { "b_hz10",   &B->hz10,       STIM_HZ10_MIN, STIM_HZ10_MAX, on_b,   "B (J8, PB4) frequency x10" },
    { "b_duty10", &B->duty10,     0,             1000,          on_b,   "B duty x10" },
    { "b_on",     &B->on_ms,      0,             60000,         NULL,   "B burst on [ms], 0 = continuous" },
    { "b_off",    &B->off_ms,     0,             60000,         NULL,   "B burst off [ms]" },
    { "b_en",     &B->en,         0,             1,             NULL,   "B enabled at start" },
    { "pol",      &s_pol,         0,             1,             on_pol, "0 = pulse LOW / idle HIGH (shield), 1 = pulse HIGH" },
    { "limit_s",  &s_limit,       1,             3600,          NULL,   "session limit [s], auto stop" },
};
#undef A
#undef B

/* ---- 셸: 명령 표 ----------------------------------------------------------- */
static void show_ch(uint32_t ch)
{
    const stim_cfg_t *c = &g_stim_cfg[ch];
    const stim_hw_t *w = stim_hw(ch);
    printf("  %c %s  set %lu.%lu Hz %lu.%lu %%  -> actual %lu.%02lu Hz %lu.%lu %%  PSC %lu ARR %lu CCR %lu (%lu steps)  burst %s",
           ch ? 'B' : 'A', c->en ? "on " : "off",
           (unsigned long)(c->hz10 / 10U), (unsigned long)(c->hz10 % 10U), (unsigned long)(c->duty10 / 10U), (unsigned long)(c->duty10 % 10U),
           (unsigned long)(w->hz100 / 100U), (unsigned long)(w->hz100 % 100U), (unsigned long)(w->duty1000 / 10U), (unsigned long)(w->duty1000 % 10U),
           (unsigned long)w->psc, (unsigned long)w->arr, (unsigned long)w->ccr, (unsigned long)(w->arr + 1U),
           (c->on_ms && c->off_ms) ? "" : "continuous\n");
    if (c->on_ms && c->off_ms) printf("%lu/%lu ms\n", (unsigned long)c->on_ms, (unsigned long)c->off_ms);
}

static void cmd_show(int argc, char **argv)
{
    (void)argc; (void)argv;
    show_ch(0); show_ch(1);
    printf("  polarity: pulse %s, idle %s   %s, %lu s left (limit %lu s)\n", s_pol ? "HIGH" : "LOW", s_pol ? "LOW" : "HIGH",
           stim_running() ? "RUNNING" : "stopped", (unsigned long)stim_left_s(), (unsigned long)s_limit);
}

static void cmd_start(int argc, char **argv)
{
    (void)argc; (void)argv;
    stim_apply(0); stim_apply(1);
    stim_start(s_limit);
    printf("[stim] START (B1 = stop)\n");
    cmd_show(0, NULL);
}

static void cmd_stop(int argc, char **argv) { (void)argc; (void)argv; stim_stop(); }

static void cmd_stat(int argc, char **argv) { (void)argc; (void)argv; cmd_show(0, NULL); s_rep_req = 1; }

static void cmd_reset(int argc, char **argv)
{
    (void)argc; (void)argv;
    stim_stop();
    printf("resetting...\n");
    cli_flush();
    NVIC_SystemReset();
}

static const cli_cmd_t s_cmds[] = {
    { "start", cmd_start, "start enabled channels (session limit applies)" },
    { "stop",  cmd_stop,  "stop all outputs now (B1 does the same)" },
    { "show",  cmd_show,  "requested vs actual frequency/duty, PSC/ARR/CCR" },
    { "stat",  cmd_stat,  "show + task statistics" },
    { "reset", cmd_reset, "stop and software reset" },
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

  /* 출력 먼저 휴지 레벨로: TIM 초기화 직후 PB3·PB4는 이미 타이머 출력이고 CCR = 0이라 휴지 레벨이다.
   * stim_init()이 OCxM = 강제 비활성으로 한 번 더 확실히 하고 카운터를 돌린다. */
  stim_init(&htim2, &htim3);
  stim_set_active_high((uint8_t)s_pol);

  printf("\n[boot] 07_PWM_Stimulator  SYSCLK=%lu Hz  reset cause:%s%s%s%s\n",
         (unsigned long)SystemCoreClock,
         __HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) ? " IWDG" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST)  ? " SOFTWARE" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PORRST)  ? " POWER-ON" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PINRST)  ? " NRST-PIN" : "");
  __HAL_RCC_CLEAR_RESET_FLAGS();       /* RCC->CSR.RMVF = 1 */

  sched_init(s_tasks, sizeof s_tasks / sizeof s_tasks[0]);
  printf("A = J7 (PB3/D3), B = J8 (PB4/D5). Outputs idle. 'show', 'set a_hz10 100', 'start'. B1 = STOP.\n");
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
  htim2.Init.Prescaler = 63;
  htim2.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim2.Init.Period = 999;
  htim2.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim2.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_ENABLE;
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
  sConfigOC.Pulse = 0;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_LOW;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim2, &sConfigOC, TIM_CHANNEL_2) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM2_Init 2 */
  /* TIM2: 64 MHz / (PSC+1) / (ARR+1). 초기값 PSC 63, ARR 999 -> 1 kHz. 실행 중 app_stim.c가 PSC·ARR·CCR을 바꾼다.
   *   CR1.ARPE = 1, CCMR.OC2PE = 1 (프리로드): 새 값은 다음 업데이트 이벤트에 한꺼번에 적용되어 파형이 깨지지 않는다.
   *   OC2M = 110 (PWM 모드 1: CNT < CCR2일 때 OC2REF = 1), CCER.CC2P = 1 (극성 Low: OC2REF = 1일 때 핀 Low)
   *   Pulse(CCR) = 0이면 OC2REF가 항상 0 -> 핀은 휴지 레벨(High). 자세한 이유는 app_stim.c 머리 주석. */
  htim2.Instance->CCER |= TIM_CCER_CC2E;   /* CCER.CC2E = 1을 핀을 AF로 바꾸기(아래 PostInit) 전에: 출력이 꺼진 채
                                              AF가 되면 짧게 Low(= 자극)가 나갈 수 있다. 지금 CCR = 0이라 핀은 High */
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
  TIM_OC_InitTypeDef sConfigOC = {0};

  /* USER CODE BEGIN TIM3_Init 1 */

  /* USER CODE END TIM3_Init 1 */
  htim3.Instance = TIM3;
  htim3.Init.Prescaler = 63;
  htim3.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim3.Init.Period = 999;
  htim3.Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;
  htim3.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_ENABLE;
  if (HAL_TIM_Base_Init(&htim3) != HAL_OK)
  {
    Error_Handler();
  }
  sClockSourceConfig.ClockSource = TIM_CLOCKSOURCE_INTERNAL;
  if (HAL_TIM_ConfigClockSource(&htim3, &sClockSourceConfig) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_TIM_PWM_Init(&htim3) != HAL_OK)
  {
    Error_Handler();
  }
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_RESET;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim3, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  sConfigOC.OCMode = TIM_OCMODE_PWM1;
  sConfigOC.Pulse = 0;
  sConfigOC.OCPolarity = TIM_OCPOLARITY_LOW;
  sConfigOC.OCFastMode = TIM_OCFAST_DISABLE;
  if (HAL_TIM_PWM_ConfigChannel(&htim3, &sConfigOC, TIM_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM3_Init 2 */
  /* TIM3: 64 MHz / (PSC+1) / (ARR+1). 초기값 PSC 63, ARR 999 -> 1 kHz. 실행 중 app_stim.c가 PSC·ARR·CCR을 바꾼다.
   *   CR1.ARPE = 1, CCMR.OC1PE = 1 (프리로드): 새 값은 다음 업데이트 이벤트에 한꺼번에 적용되어 파형이 깨지지 않는다.
   *   OC1M = 110 (PWM 모드 1: CNT < CCR1일 때 OC1REF = 1), CCER.CC1P = 1 (극성 Low: OC1REF = 1일 때 핀 Low)
   *   Pulse(CCR) = 0이면 OC1REF가 항상 0 -> 핀은 휴지 레벨(High). 자세한 이유는 app_stim.c 머리 주석. */
  htim3.Instance->CCER |= TIM_CCER_CC1E;   /* CCER.CC1E = 1을 핀을 AF로 바꾸기(아래 PostInit) 전에: 출력이 꺼진 채
                                              AF가 되면 짧게 Low(= 자극)가 나갈 수 있다. 지금 CCR = 0이라 핀은 High */
  /* USER CODE END TIM3_Init 2 */
  HAL_TIM_MspPostInit(&htim3);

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
