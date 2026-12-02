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
 * 02_UART_CLI_Shell  —  [계층: HAL (+ CMSIS DWT·PRIMASK)]  01 뼈대 + UART 명령줄 셸
 *
 * 01에서 달라진 점
 *   1) 송신이 비차단이 됐다. printf -> __io_putchar -> cli_putc()는 송신 링 버퍼(1 KB)에 넣고 바로 돌아온다.
 *      실제 전송은 USART2 TXE/TC 인터럽트가 한다. 그래서 report 한 줄의 실행 시간이 01의 약 4.2 ms에서
 *      서식 처리 시간(수십 us 추정)으로 줄어든다.
 *   2) 수신이 인터럽트 + 링 버퍼(256 B)가 됐다. cli 작업(5 ms)이 링을 비우며 줄 편집과 명령 실행을 한다.
 *   3) 명령 표(s_cmds[])와 변수 표(s_vars[])로 기능을 늘린다. get/set으로 실행 중 설정을 바꾼다.
 *      예: "set blink 100" -> led 작업 주기가 100 ms로 바뀐다(sched_set_period).
 *
 * 작업 표 (s_tasks[], USER CODE 0)
 *   led      blink ms : LD2(PA5) 토글. 주기는 변수 blink(기본 500)로 바꾼다. "led on/off"면 토글을 멈춘다
 *   button     10 ms  : B1(PC13) 디바운스 (01과 같다)
 *   cli         5 ms  : 수신 링 -> 줄 편집 -> 명령 실행 (app_cli.c)
 *   report     20 ms  : 변수 report(기본 0 = 끔) 초마다, 또는 stat 명령 때 작업 통계를 한 줄씩 출력
 *
 * 명령 (터미널 115200 8N1, Enter = CR 또는 LF 또는 CR+LF)
 *   help / get [name] / set <name> <value>   (app_cli.c 내장)
 *   led on|off|blink    uptime    stat    reset   (이 파일의 s_cmds[])
 *   변수: blink(50~5000 ms), report(0~3600 s, 0 = 끔), verbose(0/1, 버튼 메시지)
 *
 * 사용 레지스터 (RM0008 / PM0056)
 *   USART2->SR/CR1: RXNE·TXE·TC 플래그와 인터럽트 허용 비트 — HAL_UART_Receive_IT/Transmit_IT가 다룬다(app_cli.c)
 *   NVIC: USART2_IRQn(38) 우선순위 1 (stm32f1xx_hal_msp.c)
 *   IWDG->KR/PR/RLR, RCC->CSR, DBGMCU->CR, DWT->CYCCNT: 01과 같다
 *
 * ISR vs 콜백
 *   ISR  : SysTick_Handler(1 ms 시간 기준), USART2_IRQHandler(stm32f1xx_it.c)
 *   콜백 : HAL_UART_RxCpltCallback / TxCpltCallback / ErrorCallback (app_cli.c, ISR 문맥에서 링만 다룬다)
 *   명령 핸들러(cmd_*)와 작업(task_*)은 모두 main 루프(스레드 모드)에서 실행된다. 그래서 printf를 써도 된다.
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
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define LONG_PRESS_MS  3000U   /* B1을 이 시간 이상 누르면 멈춤을 흉내 낸다 */
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
IWDG_HandleTypeDef hiwdg;

UART_HandleTypeDef huart2;

/* USER CODE BEGIN PV */
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_IWDG_Init(void);
static void MX_USART2_UART_Init(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
/* ---- printf 리다이렉션 (01과 달라진 곳) -----------------------------------
 * newlib의 _write()(syscalls.c)가 글자마다 __io_putchar()를 부른다. 01은 여기서 폴링 송신(글자당 87 us)을 했지만,
 * 02는 송신 링 버퍼에 넣고 바로 돌아온다. 링이 가득 차면 스레드 모드에서는 빈자리가 날 때까지 기다린다(app_cli.c).
 * stdout은 main()에서 버퍼 없음(_IONBF)으로 바꾼다. 그래야 줄바꿈 없는 "> " 프롬프트도 바로 나간다. */
int __io_putchar(int ch)
{
    if (ch == '\n') cli_putc('\r');
    cli_putc((char)ch);
    return ch;
}

/* ---- 설정 변수 (get/set 대상) --------------------------------------------- */
static uint32_t s_blink_ms  = 500;   /* led 작업 주기 [ms] */
static uint32_t s_report_s  = 0;     /* 자동 보고 간격 [s], 0 = 끔 */
static uint32_t s_verbose   = 1;     /* 1 = 버튼 메시지 출력 */
static uint8_t  s_led_manual;        /* 1 = led on/off로 고정, 토글 안 함 */

/* ---- 작업 1: LED ---------------------------------------------------------- */
static void task_led(void)
{
    if (s_led_manual) return;
    HAL_GPIO_TogglePin(LD2_GPIO_Port, LD2_Pin); /* GPIOA->ODR bit5 반전 (HAL은 BSRR로 쓴다) */
}

/* ---- 작업 2: 버튼 디바운스 (01과 같다) ------------------------------------- */
static uint8_t  s_btn_hist = 0x07;   /* 하위 3비트, 1 = High(떼어짐) */
static uint8_t  s_btn_pressed;       /* 확정된 상태 */
static uint32_t s_btn_t0;            /* 눌린 시각 */

static void task_button(void)
{
    uint8_t raw = (HAL_GPIO_ReadPin(B1_GPIO_Port, B1_Pin) == GPIO_PIN_SET); /* GPIOC->IDR bit13 */
    s_btn_hist = (uint8_t)(((s_btn_hist << 1) | raw) & 0x07);

    if (!s_btn_pressed && s_btn_hist == 0x00)
    {
        s_btn_pressed = 1;
        s_btn_t0 = HAL_GetTick();
    }
    else if (s_btn_pressed && s_btn_hist == 0x07)
    {
        s_btn_pressed = 0;
        if (s_verbose) printf("[button] short press (%lu ms)\n", (unsigned long)(HAL_GetTick() - s_btn_t0));
    }
    else if (s_btn_pressed && (HAL_GetTick() - s_btn_t0) >= LONG_PRESS_MS)
    {
        printf("[button] long press: simulating a hang -> IWDG reset in ~1 s\n");
        cli_flush();    /* 송신 링을 비운 뒤 멈춘다 (안 그러면 위 메시지가 다 나가기 전에 멈춤이 시작된다) */
        while (1) { }   /* 멈춘 작업 흉내: main 루프가 돌지 않으므로 IWDG 리프레시도 멈춘다 */
    }
}

/* ---- 작업 3: 상태 보고 (01의 상태기계 그대로, 시작 조건만 다르다) ----------
 * 02에서는 printf가 링에 넣기만 하므로 한 번에 다 찍어도 CPU는 거의 붙잡히지 않는다.
 * 그래도 한 줄씩 나누는 이유: 작업이 많아지면 표 전체가 송신 링(1 KB)을 넘을 수 있고, 그러면
 * cli_putc가 빈자리를 기다리느라 결국 차단된다. 한 줄씩이면 링 사용량이 한 줄 크기로 묶인다. */
static uint32_t s_rep_t0;      /* 직전 자동 보고 시각 */
static uint32_t s_rep_step;    /* 0 대기, 1 머리글, 2.. 작업 (step-2) */
static uint8_t  s_rep_req;     /* stat 명령이 세운다 */

static void task_report(void)
{
    if (s_rep_step == 0)
    {
        uint8_t due = (s_report_s != 0U) && (HAL_GetTick() - s_rep_t0 >= s_report_s * 1000U);
        if (!due && !s_rep_req) return;
        if (due) s_rep_t0 += s_report_s * 1000U;
        s_rep_req = 0;
        printf("[report] uptime %lu s\n", (unsigned long)(HAL_GetTick() / 1000U));
        s_rep_step = 1;
    }
    else if (s_rep_step == 1)
    {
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
    { "led",      500,   task_led    },   /* 주기는 set blink로 바뀐다 */
    { "button",    10,   task_button },
    { "cli",        5,   cli_poll    },   /* app_cli.c */
    { "report",    20,   task_report },
};

/* ---- 변수가 바뀌었을 때 할 일 ---------------------------------------------- */
static void on_blink(void)
{
    s_led_manual = 0;
    sched_set_period((uint32_t)sched_find("led"), s_blink_ms);
}
static void on_report(void) { s_rep_t0 = HAL_GetTick(); }

static const cli_var_t s_vars[] = {
    /* name       pointer      min   max   changed     help */
    { "blink",   &s_blink_ms,  50, 5000, on_blink,  "LED toggle period [ms]" },
    { "report",  &s_report_s,   0, 3600, on_report, "auto report period [s], 0 = off" },
    { "verbose", &s_verbose,    0,    1, NULL,      "1 = print button events" },
};

/* ---- 명령 핸들러 (main 루프에서 실행, 짧게 끝낸다) -------------------------- */
static void cmd_led(int argc, char **argv)
{
    if (argc < 2) { printf("usage: led on|off|blink\n"); return; }
    if      (!strcmp(argv[1], "on"))    { s_led_manual = 1; HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_SET); }
    else if (!strcmp(argv[1], "off"))   { s_led_manual = 1; HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_RESET); }
    else if (!strcmp(argv[1], "blink")) { s_led_manual = 0; }
    else { printf("usage: led on|off|blink\n"); return; }
    printf("ok\n");
}

static void cmd_uptime(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint32_t t = HAL_GetTick();
    printf("%lu.%03lu s\n", (unsigned long)(t / 1000U), (unsigned long)(t % 1000U));
}

static void cmd_stat(int argc, char **argv)
{
    (void)argc; (void)argv;
    const cli_stats_t *st = cli_get_stats();
    printf("  uart rx %lu B (drop %lu, err %lu)  tx %lu B (wait %lu, drop %lu, peak %lu/%u B)\n",
           (unsigned long)st->rx_bytes, (unsigned long)st->rx_drop, (unsigned long)st->rx_err,
           (unsigned long)st->tx_bytes, (unsigned long)st->tx_wait, (unsigned long)st->tx_drop,
           (unsigned long)st->tx_peak, (unsigned)CLI_TX_SIZE);
    s_rep_req = 1;   /* 작업 통계 표는 report 작업이 다음 호출부터 한 줄씩 출력한다 */
}

static void cmd_reset(int argc, char **argv)
{
    (void)argc; (void)argv;
    printf("resetting...\n");
    cli_flush();          /* 송신 링이 빌 때까지 기다린다. HAL_Delay(20)으로는 남은 양을 보장할 수 없다 */
    NVIC_SystemReset();   /* SCB->AIRCR = VECTKEY | SYSRESETREQ */
}

static const cli_cmd_t s_cmds[] = {
    { "led",    cmd_led,    "led on|off|blink" },
    { "uptime", cmd_uptime, "time since boot" },
    { "stat",   cmd_stat,   "uart counters + task statistics" },
    { "reset",  cmd_reset,  "software reset" },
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
  /* USER CODE BEGIN 2 */
  /* stdout 버퍼 없음: printf가 줄바꿈을 기다리지 않고 바로 __io_putchar를 부르게 한다 (첫 printf보다 먼저) */
  setvbuf(stdout, NULL, _IONBF, 0);
  /* 셸 시작: USART2 수신 인터럽트를 건다 (USART2->CR1.RXNEIE = 1). 이후 printf는 송신 링으로 간다 */
  cli_init(&huart2, s_cmds, sizeof s_cmds / sizeof s_cmds[0], s_vars, sizeof s_vars / sizeof s_vars[0]);

  /* 리셋 원인 (RCC->CSR). IWDG는 MX_IWDG_Init()에서 이미 시작됐다(타임아웃 ~1 s). */
  printf("\n[boot] 02_UART_CLI_Shell  SYSCLK=%lu Hz  reset cause:%s%s%s%s%s\n",
         (unsigned long)SystemCoreClock,
         __HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) ? " IWDG" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_WWDGRST) ? " WWDG" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST)  ? " SOFTWARE" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PORRST)  ? " POWER-ON" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PINRST)  ? " NRST-PIN" : "");
  if (__HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST))
    printf("*** the previous run was reset by the independent watchdog ***\n");
  __HAL_RCC_CLEAR_RESET_FLAGS();                       /* RCC->CSR.RMVF = 1: 리셋 원인 플래그 지움 */

  sched_init(s_tasks, sizeof s_tasks / sizeof s_tasks[0]);
  s_rep_t0 = HAL_GetTick();
  printf("type 'help'. Hold B1 for 3 s to simulate a hang.\n");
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
