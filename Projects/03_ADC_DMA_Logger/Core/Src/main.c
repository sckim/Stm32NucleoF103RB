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
 * 03_ADC_DMA_Logger  —  [계층: HAL (+ CMSIS DWT·PRIMASK)]  02 셸 + 타이머 트리거 ADC 로거(CSV 텍스트)
 *
 * 하는 일
 *   A0(PA0), A1(PA1)을 fs(기본 100 Hz)로 동시에 샘플링해 "t_ms,a0,a1" CSV 줄로 USART2에 내보낸다.
 *   SerialPlot·Arduino 시리얼 플로터·엑셀로 바로 볼 수 있다(학습용 텍스트 형식. 연구용 이진 프레임은 06 템플릿).
 *   샘플 간격은 TIM3가 하드웨어로 정하므로 printf나 다른 작업이 늦어도 흔들리지 않는다.
 *
 * 02에서 달라진 점
 *   1) TIM3 TRGO -> ADC1 스캔 -> DMA1 CH1 원형 버퍼(앞/뒤 절반 각 32스캔)를 더했다(app_adclog.c).
 *   2) log 작업(5 ms)이 준비된 절반을 복사해 CSV로 출력한다. 출력은 02의 송신 링으로 나간다.
 *   3) 셸: start / stop / stat, 변수 fs(2~500 Hz), unit(0 count, 1 mV), tcol(시각 열 0/1).
 *      B1 짧게 누름 = 기록 시작/정지 전환.
 *
 * 작업 표 (s_tasks[], USER CODE 0)
 *   led      blink ms : LD2 토글 (기록 중 100 ms, 정지 중 500 ms)
 *   button     10 ms  : B1 디바운스, 짧게 누름 -> 기록 시작/정지
 *   cli         5 ms  : 셸 (app_cli.c)
 *   log         5 ms  : 준비된 절반 -> CSV 32줄 (app_adclog.c)
 *   report     20 ms  : stat 명령 때 작업 통계를 한 줄씩
 *
 * 사용 레지스터 (RM0008)
 *   TIM3->PSC = 639(100 kHz), ARR = 100000/fs - 1, CR2.MMS = 010(TRGO = 업데이트)
 *   ADC1->CR2.EXTSEL = 100(TIM3_TRGO), EXTTRIG, DMA, CAL / CR1.SCAN / SQR1.L = 1 / SQR3 = {0, 1} / SMPR2 = 55.5 사이클
 *   RCC->CFGR.ADCPRE = /6 (ADC 클럭 10.67 MHz, 최대 14 MHz)
 *   DMA1_Channel1: CPAR = &ADC1->DR, CMAR = 버퍼, CNDTR = 128, CCR.CIRC·MINC·HTIE·TCIE
 *   USART2, IWDG, DWT: 01·02와 같다
 *
 * ISR vs 콜백
 *   ISR  : SysTick_Handler, DMA1_Channel1_IRQHandler, USART2_IRQHandler (stm32f1xx_it.c)
 *   콜백 : HAL_ADC_ConvHalfCpltCallback / ConvCpltCallback (app_adclog.c, "절반 준비됨" 플래그만),
 *          HAL_UART_RxCplt / TxCplt / ErrorCallback (app_cli.c)
 *   복사·서식·출력은 모두 main 루프의 작업이 한다.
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
#include "app_adclog.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define BLINK_IDLE_MS  500U    /* 정지 중 LED 주기 */
#define BLINK_LOG_MS   100U    /* 기록 중 LED 주기 */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
ADC_HandleTypeDef hadc1;
DMA_HandleTypeDef hdma_adc1;

IWDG_HandleTypeDef hiwdg;

TIM_HandleTypeDef htim3;

UART_HandleTypeDef huart2;

/* USER CODE BEGIN PV */
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_DMA_Init(void);
static void MX_ADC1_Init(void);
static void MX_IWDG_Init(void);
static void MX_TIM3_Init(void);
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
static uint32_t s_fs    = 100;   /* 샘플링 주파수 [Hz] */
static uint32_t s_unit  = 0;     /* 0 = ADC 값(0~4095), 1 = mV */
static uint32_t s_tcol  = 1;     /* 1 = 첫 열에 시각[ms] */

/* ---- 작업 1: LED (기록 중이면 빠르게) ---------------------------------------- */
static void task_led(void)
{
    HAL_GPIO_TogglePin(LD2_GPIO_Port, LD2_Pin);  /* GPIOA->ODR bit5 반전 */
}

static void log_toggle(void)
{
    if (adclog_running()) { adclog_stop(); printf("# stopped\n"); }
    else                  { adclog_start(); }
    sched_set_period((uint32_t)sched_find("led"), adclog_running() ? BLINK_LOG_MS : BLINK_IDLE_MS);
}

/* ---- 작업 2: 버튼 디바운스 (01과 같은 3샘플 시프트 레지스터). 짧게 누르면 기록 전환 ---- */
static uint8_t  s_btn_hist = 0x07;
static uint8_t  s_btn_pressed;

static void task_button(void)
{
    uint8_t raw = (HAL_GPIO_ReadPin(B1_GPIO_Port, B1_Pin) == GPIO_PIN_SET); /* GPIOC->IDR bit13 */
    s_btn_hist = (uint8_t)(((s_btn_hist << 1) | raw) & 0x07);
    if (!s_btn_pressed && s_btn_hist == 0x00) s_btn_pressed = 1;
    else if (s_btn_pressed && s_btn_hist == 0x07) { s_btn_pressed = 0; log_toggle(); }  /* 뗄 때 전환 */
}

/* ---- 작업 3: 상태 보고 (02와 같은 한 줄씩 상태기계, stat 명령 때만) -------------- */
static uint32_t s_rep_step;
static uint8_t  s_rep_req;

static void task_report(void)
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

/* ---- 작업 표 --------------------------------------------------------------- */
static sched_task_t s_tasks[] = {
    /* name      period  function */
    { "led",      500,   task_led    },
    { "button",    10,   task_button },
    { "cli",        5,   cli_poll    },   /* app_cli.c */
    { "log",        5,   adclog_poll },   /* app_adclog.c: 절반(32스캔)이 준비되면 CSV 출력 */
    { "report",    20,   task_report },
};

/* ---- 변수가 바뀌었을 때 ----------------------------------------------------- */
static void on_fs(void)
{
    adclog_set_fs(s_fs);                 /* 기록 중이면 다시 시작한다(머리글이 다시 나온다) */
    uint32_t fc = adclog_fs_centi();
    if (!adclog_running())
        printf("  actual fs = %lu.%02lu Hz (TIM3 ARR = %lu)\n", (unsigned long)(fc / 100U),
               (unsigned long)(fc % 100U), (unsigned long)(ADCLOG_TICK_HZ / s_fs - 1U));
}
static void on_format(void) { adclog_set_format((uint8_t)s_unit, (uint8_t)s_tcol); }

static const cli_var_t s_vars[] = {
    /* name    pointer  min                 max                 changed    help */
    { "fs",   &s_fs,   ADCLOG_FS_MIN,      ADCLOG_FS_MAX,      on_fs,     "sampling rate [Hz] (TIM3 ARR = 100000/fs - 1)" },
    { "unit", &s_unit, 0,                  1,                  on_format, "0 = ADC count, 1 = mV" },
    { "tcol", &s_tcol, 0,                  1,                  on_format, "1 = time column [ms]" },
};

/* ---- 명령 핸들러 ------------------------------------------------------------ */
static void cmd_start(int argc, char **argv) { (void)argc; (void)argv; if (!adclog_running()) log_toggle(); }
static void cmd_stop(int argc, char **argv)  { (void)argc; (void)argv; if (adclog_running()) log_toggle(); }

static void cmd_stat(int argc, char **argv)
{
    (void)argc; (void)argv;
    static uint32_t last_tx, last_t;
    const cli_stats_t *cs = cli_get_stats();
    const adclog_stats_t *as = adclog_get_stats();
    uint32_t now = HAL_GetTick(), dt = now - last_t, dtx = cs->tx_bytes - last_tx;
    /* 선로 사용률 = 보낸 비트 / 보낼 수 있는 비트 = (바이트 x 10) / (115200 x 초) */
    uint32_t load = dt ? (uint32_t)((uint64_t)dtx * 10U * 1000U * 100U / (115200ULL * dt)) : 0;
    last_tx = cs->tx_bytes; last_t = now;
    uint32_t fc = adclog_fs_centi();
    printf("  log %s  fs %lu.%02lu Hz  halves %lu  samples %lu  overrun %lu  max_copy %lu us\n",
           adclog_running() ? "ON" : "off", (unsigned long)(fc / 100U), (unsigned long)(fc % 100U),
           (unsigned long)as->halves, (unsigned long)as->samples, (unsigned long)as->overrun,
           (unsigned long)as->max_copy_us);
    printf("  uart tx %lu B  wait %lu  peak %lu/%u B  line load since last stat %lu %%  rx drop %lu\n",
           (unsigned long)cs->tx_bytes, (unsigned long)cs->tx_wait, (unsigned long)cs->tx_peak,
           (unsigned)CLI_TX_SIZE, (unsigned long)load, (unsigned long)cs->rx_drop);
    s_rep_req = 1;
}

static void cmd_reset(int argc, char **argv)
{
    (void)argc; (void)argv;
    adclog_stop();
    printf("resetting...\n");
    cli_flush();
    NVIC_SystemReset();
}

static const cli_cmd_t s_cmds[] = {
    { "start", cmd_start, "start logging (B1 short press toggles)" },
    { "stop",  cmd_stop,  "stop logging" },
    { "stat",  cmd_stat,  "logger + uart counters + task statistics" },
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
  MX_DMA_Init();
  MX_ADC1_Init();
  MX_IWDG_Init();
  MX_TIM3_Init();
  MX_USART2_UART_Init();
  /* USER CODE BEGIN 2 */
  setvbuf(stdout, NULL, _IONBF, 0);    /* printf를 바로 __io_putchar로 (02와 같다) */
  cli_init(&huart2, s_cmds, sizeof s_cmds / sizeof s_cmds[0], s_vars, sizeof s_vars / sizeof s_vars[0]);

  printf("\n[boot] 03_ADC_DMA_Logger  SYSCLK=%lu Hz  reset cause:%s%s%s%s\n",
         (unsigned long)SystemCoreClock,
         __HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) ? " IWDG" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST)  ? " SOFTWARE" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PORRST)  ? " POWER-ON" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PINRST)  ? " NRST-PIN" : "");
  __HAL_RCC_CLEAR_RESET_FLAGS();       /* RCC->CSR.RMVF = 1 */

  adclog_init(&hadc1, &htim3);         /* ADC 보정 (ADC1->CR2.CAL). 변환은 start 때 시작한다 */
  adclog_set_fs(s_fs);
  adclog_set_format((uint8_t)s_unit, (uint8_t)s_tcol);
  sched_init(s_tasks, sizeof s_tasks / sizeof s_tasks[0]);
  printf("A0=PA0, A1=PA1. 'start' or B1 to log CSV, 'stop' to end, 'help' for more.\n");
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
  RCC_PeriphCLKInitTypeDef PeriphClkInit = {0};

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

  PeriphClkInit.PeriphClockSelection = RCC_PERIPHCLK_ADC;
  PeriphClkInit.AdcClockSelection = RCC_ADCPCLK2_DIV6;
  if (HAL_RCCEx_PeriphCLKConfig(&PeriphClkInit) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief ADC1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_ADC1_Init(void)
{

  /* USER CODE BEGIN ADC1_Init 0 */

  /* USER CODE END ADC1_Init 0 */

  ADC_ChannelConfTypeDef sConfig = {0};

  /* USER CODE BEGIN ADC1_Init 1 */

  /* USER CODE END ADC1_Init 1 */

  /** Common config
  */
  hadc1.Instance = ADC1;
  hadc1.Init.ScanConvMode = ADC_SCAN_ENABLE;
  hadc1.Init.ContinuousConvMode = DISABLE;
  hadc1.Init.DiscontinuousConvMode = DISABLE;
  hadc1.Init.ExternalTrigConv = ADC_EXTERNALTRIGCONV_T3_TRGO;
  hadc1.Init.DataAlign = ADC_DATAALIGN_RIGHT;
  hadc1.Init.NbrOfConversion = 2;
  if (HAL_ADC_Init(&hadc1) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Regular Channel
  */
  sConfig.Channel = ADC_CHANNEL_0;
  sConfig.Rank = ADC_REGULAR_RANK_1;
  sConfig.SamplingTime = ADC_SAMPLETIME_55CYCLES_5;
  if (HAL_ADC_ConfigChannel(&hadc1, &sConfig) != HAL_OK)
  {
    Error_Handler();
  }

  /** Configure Regular Channel
  */
  sConfig.Channel = ADC_CHANNEL_1;
  sConfig.Rank = ADC_REGULAR_RANK_2;
  sConfig.SamplingTime = ADC_SAMPLETIME_55CYCLES_5;
  if (HAL_ADC_ConfigChannel(&hadc1, &sConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN ADC1_Init 2 */
  /* ADC1->CR1.SCAN = 1, CR2.CONT = 0 (트리거 1번 = 스캔 1회), CR2.EXTSEL = 100 (TIM3_TRGO), CR2.EXTTRIG = 1
   * ADC1->SQR1.L = 1 (변환 2개), SQR3 = {CH0, CH1}, SMPR2 = 55.5 사이클
   * CR2.DMA = 1 은 HAL_ADC_Start_DMA() 가 설정한다. ADC 클럭 prescaler (RCC->CFGR.ADCPRE, 64/6 = 10.67MHz) 는 SystemClock_Config() */
  /* USER CODE END ADC1_Init 2 */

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

  /* USER CODE BEGIN TIM3_Init 1 */

  /* USER CODE END TIM3_Init 1 */
  htim3.Instance = TIM3;
  htim3.Init.Prescaler = 639;
  htim3.Init.CounterMode = TIM_COUNTERMODE_UP;
  htim3.Init.Period = 999;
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
  sMasterConfig.MasterOutputTrigger = TIM_TRGO_UPDATE;
  sMasterConfig.MasterSlaveMode = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim3, &sMasterConfig) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN TIM3_Init 2 */
  /* TIM3: 64MHz / (PSC+1 = 640) = 100kHz (10us 눈금), ARR = 999 -> 100Hz 업데이트 이벤트 (기본 fs).
   *   TIM3->PSC = 639, TIM3->ARR = 100000/fs - 1 (실행 중 adclog_set_fs()가 바꾼다),
   *   TIM3->CR2.MMS = 010 (업데이트 이벤트 -> TRGO -> ADC1 외부 트리거). 인터럽트는 쓰지 않는다 */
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
  * Enable DMA controller clock
  */
static void MX_DMA_Init(void)
{

  /* DMA controller clock enable */
  __HAL_RCC_DMA1_CLK_ENABLE();

  /* DMA interrupt init */
  /* DMA1_Channel1_IRQn interrupt configuration */
  HAL_NVIC_SetPriority(DMA1_Channel1_IRQn, 1, 0);
  HAL_NVIC_EnableIRQ(DMA1_Channel1_IRQn);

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
