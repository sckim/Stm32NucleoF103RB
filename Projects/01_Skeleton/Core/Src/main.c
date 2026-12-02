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
 * 01_Skeleton  —  [계층: HAL (+ CMSIS DWT)]  모든 프로젝트의 출발점이 되는 뼈대
 *
 * 이 템플릿이 주는 것
 *   1) printf 출력: printf -> newlib _write(syscalls.c) -> __io_putchar()(이 파일) -> USART2 -> ST-Link 가상 COM
 *   2) 비차단 주기 스케줄러(app_sched.c): 작업마다 주기를 정해 두고 main 루프가 sched_run()을 계속 부른다.
 *      HAL_Delay()로 CPU를 붙잡지 않으므로 작업을 추가해도 서로의 주기를 깨지 않는다.
 *   3) 독립 워치독(IWDG): main 루프가 한 바퀴 돌 때마다 리프레시한다. 어떤 작업이 멈추면 루프가 돌지 않아
 *      약 1 s 뒤 리셋된다. 부팅 시 리셋 원인(RCC->CSR)을 출력해 "왜 다시 켜졌는지"를 남긴다.
 *   4) 버튼 디바운스: 10 ms마다 B1을 샘플링해 3번 연속 같은 값일 때만 상태를 바꾼다(시프트 레지스터 등가).
 *
 * 작업 표 (s_tasks[], USER CODE 0)
 *   led      500 ms : LD2(PA5) 토글 — 살아 있음 표시
 *   button    10 ms : B1(PC13) 디바운스, 짧게 누름 -> 메시지, 3 s 누름 -> 멈춤 흉내(워치독 리셋 시연)
 *   report    20 ms : 5 s마다 가동 시간과 작업별 통계(실행 횟수, 지연, 최대 실행 시간)를
 *                     한 호출에 한 줄씩 출력 (긴 출력을 쪼개 다른 작업의 주기를 지키는 상태기계)
 *   새 작업은 함수 하나를 만들고 s_tasks[]에 한 줄을 추가하면 된다.
 *   규칙: 작업 한 번의 실행 시간 < 가장 짧은 주기(10 ms). printf 한 줄(약 48글자)도 약 4.2 ms 걸린다.
 *
 * 사용 레지스터 (RM0008 / PM0056)
 *   IWDG->KR(0xCCCC 시작, 0x5555 설정 허용, 0xAAAA 리프레시), IWDG->PR = /64, IWDG->RLR = 624
 *     -> t = (RLR+1) x 64 / f_LSI = 625 x 64 / 40 kHz = 1.0 s (공칭, LSI 30~60 kHz 편차로 0.67~1.33 s)
 *   RCC->CSR: IWDGRSTF(bit29), WWDGRSTF(bit30), SFTRSTF(bit28), PORRSTF(bit27), PINRSTF(bit26), RMVF(bit24)로 지움
 *   DBGMCU->CR.DBG_IWDG_STOP: 디버거로 멈춘 동안 IWDG 카운터 정지
 *   GPIOA->ODR bit5 (LD2), GPIOC->IDR bit13 (B1, 누르면 Low)
 *   DWT->CYCCNT: 작업 실행 시간 측정 (app_sched.c)
 *
 * ISR vs 콜백
 *   진짜 ISR은 SysTick_Handler(stm32f1xx_it.c) 하나뿐이다. HAL_IncTick()으로 1 ms 시간 기준(uwTick)을 올린다.
 *   이 템플릿은 HAL 콜백을 쓰지 않는다. 모든 작업은 main 루프(스레드 모드)에서 실행된다.
 */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>
#include "app_sched.h"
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
/* ---- printf 리다이렉션 ----------------------------------------------------
 * newlib의 _write()(syscalls.c)가 글자마다 __io_putchar()를 부른다.
 * '\n' 앞에 '\r'을 붙여 터미널에서 줄이 바뀌게 한다. 폴링 송신(USART2->SR.TXE 대기)이므로
 * 한 글자에 약 87 us(115200 bps, 10비트) 걸린다. 긴 출력은 작업 실행 시간을 늘린다는 점에 주의한다. */
int __io_putchar(int ch)
{
    if (ch == '\n') { uint8_t cr = '\r'; HAL_UART_Transmit(&huart2, &cr, 1, 10); }
    uint8_t c = (uint8_t)ch;
    HAL_UART_Transmit(&huart2, &c, 1, 10);
    return ch;
}

/* ---- 작업 1: LED ---------------------------------------------------------- */
static void task_led(void)
{
    HAL_GPIO_TogglePin(LD2_GPIO_Port, LD2_Pin); /* GPIOA->ODR bit5 반전 (HAL은 BSRR로 쓴다) */
}

/* ---- 작업 2: 버튼 디바운스 -------------------------------------------------
 * 10 ms마다 B1을 읽어 3비트 시프트 레지스터(hist)에 넣는다.
 * hist가 000(3번 연속 Low)이면 눌림, 111이면 떼어짐으로 확정한다. 그 사이 값(튐)은 무시한다.
 * 기계식 스위치의 채터링(수 ms)을 20~30 ms 지연으로 걸러 내는 디지털 필터이다. */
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
        printf("[button] short press (%lu ms)\n", (unsigned long)(HAL_GetTick() - s_btn_t0));
    }
    else if (s_btn_pressed && (HAL_GetTick() - s_btn_t0) >= LONG_PRESS_MS)
    {
        printf("[button] long press: simulating a hang -> IWDG reset in ~1 s\n");
        while (1) { }   /* 멈춘 작업 흉내: main 루프가 돌지 않으므로 IWDG 리프레시도 멈춘다 */
    }
}

/* ---- 작업 3: 상태 보고 (긴 일을 쪼개는 상태기계) ---------------------------
 * 보고 전체(uptime + 머리글 + 작업마다 한 줄)를 한 번에 printf하면 폴링 송신 때문에
 * 약 20 ms 이상 걸려 10 ms 주기 button 작업이 주기를 놓친다(late 증가).
 * 그래서 이 작업은 20 ms마다 불리면서, 5 s가 찼을 때만 "한 호출에 한 줄"씩 내보낸다.
 *   s_rep_step = 0     : 대기. 5 s가 지나면 uptime 줄 출력 후 1로
 *   s_rep_step = 1     : 머리글 줄
 *   s_rep_step = 2..   : 작업 (step-2)번 한 줄. 마지막 작업 뒤 0으로
 * 한 호출의 최대 실행 시간 = 가장 긴 한 줄(약 48글자 x 87 us = 4.2 ms) < button 주기 10 ms. */
#define REPORT_INTERVAL_MS  5000U
static uint32_t s_rep_t0;      /* 직전 보고 시작 시각 */
static uint32_t s_rep_step;    /* 상태 */

static void task_report(void)
{
    if (s_rep_step == 0)
    {
        if (HAL_GetTick() - s_rep_t0 < REPORT_INTERVAL_MS) return;  /* 아직 5 s가 안 됨: 바로 반환 */
        s_rep_t0 += REPORT_INTERVAL_MS;                            /* 예정 시각 기준 (오차 누적 없음) */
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

/* ---- 작업 표: 새 작업은 여기에 한 줄 추가한다 ------------------------------ */
static sched_task_t s_tasks[] = {
    /* name      period  function */
    { "led",      500,   task_led    },
    { "button",    10,   task_button },
    { "report",    20,   task_report },   /* 5 s마다 보고, 20 ms마다 한 줄씩 */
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
  /* 리셋 원인 (RCC->CSR). IWDG는 CubeMX 구조상 MX_IWDG_Init()에서 이미 시작됐다(타임아웃 ~1 s).
   * 여기서 1 s 넘게 머무르면 안 된다. 아래 출력은 수 ms면 끝난다. */
  printf("\n[boot] 01_Skeleton  SYSCLK=%lu Hz  reset cause:%s%s%s%s%s\n",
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
  printf("tasks: led 500 ms, button 10 ms, report every 5 s (one line per 20 ms). Hold B1 for 3 s to simulate a hang.\n");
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
