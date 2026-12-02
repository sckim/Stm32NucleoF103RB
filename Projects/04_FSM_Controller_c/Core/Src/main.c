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
 * 04_FSM_Controller_c  —  [계층: HAL (+ CMSIS DWT·PRIMASK)]  02 셸 + 표 기반 상태기계(FSM) 제어기
 *
 * 하는 일 (예: 측정 장치 운전 순서)
 *   IDLE --(B1 짧게 / start)--> ARMED(준비 3 s) --(시간)--> RUN(측정 10 s) --(시간)--> DONE(2 s) --> IDLE
 *   RUN 중 B1 짧게 -> PAUSE(남은 시간 보존), 다시 짧게 -> RUN(이어서). B1 길게 / stop -> IDLE(중단)
 *   어느 상태에서든 fault -> FAULT. FAULT는 2 s가 지난 뒤에만 clear / B1 길게로 IDLE로 돌아간다(guard).
 *   상태는 LD2 깜빡임 패턴으로 보인다: IDLE 꺼짐, ARMED 100 ms, RUN 켜짐, PAUSE 500 ms, DONE 250 ms, FAULT 50 ms.
 *
 * 02에서 달라진 점
 *   1) app_fsm.c: 상태 표(s_states[]) + 전이 표(s_trans[]) + 이벤트 큐 + 상태 시간 제한을 처리하는 엔진.
 *      이 파일은 표와 동작 함수만 가진다. 동작을 바꾸려면 if-else가 아니라 표의 행을 고친다.
 *   2) 버튼 작업이 디바운스 뒤 "짧게"(뗄 때)와 "길게"(누른 채 long_ms 경과 순간) 두 이벤트를 만든다.
 *   3) 셸 명령 start/stop/fault/clear도 같은 이벤트 큐로 들어간다. 입력원이 달라도 처리 경로는 하나이다.
 *
 * 작업 표 (s_tasks[], USER CODE 0)
 *   led      10 ms : 현재 상태의 깜빡임 패턴으로 LD2 출력
 *   button   10 ms : B1 디바운스 -> EV_BTN_SHORT / EV_BTN_LONG
 *   cli       5 ms : 셸 (app_cli.c)
 *   fsm       5 ms : 시간 제한 확인 + 이벤트 큐 처리 (app_fsm.c)
 *   report   20 ms : stat 명령 때 작업 통계를 한 줄씩
 *
 * 사용 레지스터
 *   GPIOA->BSRR(LD2 PA5 켬/끔), GPIOC->IDR bit13(B1), PRIMASK(이벤트 큐), 나머지는 02와 같다
 *
 * ISR vs 콜백
 *   ISR  : SysTick_Handler, USART2_IRQHandler.  콜백: UART 3개(app_cli.c)
 *   상태기계는 ISR이 아니라 main 루프의 fsm 작업에서만 돈다. ISR이 이벤트를 만들고 싶으면 fsm_post()만 부른다.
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
#include "app_fsm.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define DONE_HOLD_MS     2000U   /* DONE 상태 표시 시간 */
#define FAULT_MIN_MS     2000U   /* FAULT에서 최소 머물 시간 (guard) */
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
/* ---- printf 리다이렉션 (02와 같다: 송신 링에 넣고 바로 반환) ---------------- */
int __io_putchar(int ch)
{
    if (ch == '\n') cli_putc('\r');
    cli_putc((char)ch);
    return ch;
}

/* ---- 설정 변수 (get/set 대상) --------------------------------------------- */
static uint32_t s_arm_ms   = 3000;   /* ARMED 대기 시간 [ms] */
static uint32_t s_run_s    = 10;     /* RUN 시간 [s] */
static uint32_t s_pause_s  = 30;     /* PAUSE 최대 시간 [s], 넘으면 중단 */
static uint32_t s_long_ms  = 1000;   /* 길게 누름 기준 [ms] */
static uint32_t s_trace    = 1;      /* 1 = 전이마다 한 줄 출력 */

/* ===========================================================================
 * 상태기계 정의: 이벤트 번호, 상태 번호, 동작 함수, 상태 표, 전이 표
 * =========================================================================== */
enum { EV_TIMEOUT = FSM_EV_TIMEOUT, EV_BTN_SHORT, EV_BTN_LONG, EV_START, EV_STOP, EV_FAULT, EV_CLEAR, EV_COUNT };
static const char *const s_ev_names[EV_COUNT] = { "TIMEOUT", "BTN_SHORT", "BTN_LONG", "START", "STOP", "FAULT", "CLEAR" };

enum { ST_IDLE, ST_ARMED, ST_RUN, ST_PAUSE, ST_DONE, ST_FAULT, ST_COUNT };

static uint32_t s_led_half;      /* LED 패턴: 0 꺼짐, 1 켜짐, 그 밖 = 반주기[ms] 깜빡임 (무어형 출력) */
static uint32_t s_left_ms;       /* RUN에 남은 시간 (PAUSE에서 보존) */
static uint32_t s_runs_done, s_runs_abort, s_faults;

/* ---- 진입 동작 (entry): 상태에만 의존하는 출력과 시간 제한 ---------------------- */
static void en_idle(void)  { s_led_half = 0; }
static void en_armed(void) { s_led_half = 100; fsm_set_timeout(s_arm_ms); }
static void en_run(void)   { s_led_half = 1;   fsm_set_timeout(s_left_ms ? s_left_ms : 1U); }  /* 0이면 "제한 없음"이 되므로 최소 1 ms */
static void en_pause(void) { s_led_half = 500; fsm_set_timeout(s_pause_s * 1000U); }
static void en_done(void)  { s_led_half = 250; fsm_set_timeout(DONE_HOLD_MS); }
static void en_fault(void) { s_led_half = 50;  s_faults++; }

/* ---- 전이 동작 (action): 어느 전이로 들어왔는지에 의존하는 일 --------------------- */
static void act_run_begin(void) { s_left_ms = s_run_s * 1000U; printf("  run %lu s\n", (unsigned long)s_run_s); }
static void act_save_left(void) { s_left_ms = fsm_time_left(); printf("  paused, %lu ms left\n", (unsigned long)s_left_ms); }
static void act_done(void)      { s_runs_done++; }
static void act_abort(void)     { s_runs_abort++; printf("  aborted\n"); }
static void act_info(void)      { printf("  already running, %lu ms left\n", (unsigned long)fsm_time_left()); }

/* ---- 조건 (guard) ---------------------------------------------------------- */
static uint8_t g_not_fault(void)   { return fsm_state() != ST_FAULT; }
static uint8_t g_fault_aged(void)  { return fsm_time_in_state() >= FAULT_MIN_MS; }

static const fsm_state_t s_states[ST_COUNT] = {
    /* name     entry      exit */
    { "IDLE",  en_idle,  NULL },
    { "ARMED", en_armed, NULL },
    { "RUN",   en_run,   NULL },
    { "PAUSE", en_pause, NULL },
    { "DONE",  en_done,  NULL },
    { "FAULT", en_fault, NULL },
};

/* 위쪽 행이 먼저 검사된다. FAULT를 맨 위에 두어 어느 상태에서든 가장 먼저 처리한다. */
static const fsm_trans_t s_trans[] = {
    /* from      event          guard          to         action */
    { FSM_ANY,  EV_FAULT,      g_not_fault,   ST_FAULT,  NULL          },
    { ST_IDLE,  EV_BTN_SHORT,  NULL,          ST_ARMED,  NULL          },
    { ST_IDLE,  EV_START,      NULL,          ST_ARMED,  NULL          },
    { ST_ARMED, EV_TIMEOUT,    NULL,          ST_RUN,    act_run_begin },
    { ST_ARMED, EV_BTN_SHORT,  NULL,          ST_IDLE,   NULL          },
    { ST_ARMED, EV_STOP,       NULL,          ST_IDLE,   NULL          },
    { ST_RUN,   EV_TIMEOUT,    NULL,          ST_DONE,   act_done      },
    { ST_RUN,   EV_BTN_SHORT,  NULL,          ST_PAUSE,  act_save_left },
    { ST_RUN,   EV_START,      NULL,          FSM_SAME,  act_info      },   /* 내부 전이 */
    { ST_RUN,   EV_BTN_LONG,   NULL,          ST_IDLE,   act_abort     },
    { ST_RUN,   EV_STOP,       NULL,          ST_IDLE,   act_abort     },
    { ST_PAUSE, EV_BTN_SHORT,  NULL,          ST_RUN,    NULL          },
    { ST_PAUSE, EV_START,      NULL,          ST_RUN,    NULL          },
    { ST_PAUSE, EV_TIMEOUT,    NULL,          ST_IDLE,   act_abort     },
    { ST_PAUSE, EV_BTN_LONG,   NULL,          ST_IDLE,   act_abort     },
    { ST_PAUSE, EV_STOP,       NULL,          ST_IDLE,   act_abort     },
    { ST_DONE,  EV_TIMEOUT,    NULL,          ST_IDLE,   NULL          },
    { ST_DONE,  EV_BTN_SHORT,  NULL,          ST_IDLE,   NULL          },
    { ST_FAULT, EV_CLEAR,      g_fault_aged,  ST_IDLE,   NULL          },
    { ST_FAULT, EV_BTN_LONG,   g_fault_aged,  ST_IDLE,   NULL          },
};

/* ---- 작업 1: LED 패턴 (상태의 출력) ------------------------------------------ */
static void task_led(void)
{
    GPIO_PinState on;
    if (s_led_half <= 1U) on = s_led_half ? GPIO_PIN_SET : GPIO_PIN_RESET;
    else                  on = ((HAL_GetTick() / s_led_half) & 1U) ? GPIO_PIN_SET : GPIO_PIN_RESET;
    HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, on);   /* GPIOA->BSRR: bit5 켬 또는 bit21 끔 */
}

/* ---- 작업 2: 버튼 -> 짧게/길게 이벤트 ---------------------------------------
 * 디바운스는 01과 같은 3샘플 시프트 레지스터. 확정된 눌림/뗌에서
 *   눌림 확정: t0 기록, long_sent = 0
 *   누른 채 long_ms 경과: EV_BTN_LONG 한 번 (뗄 때를 기다리지 않아 반응이 빠르다)
 *   뗌 확정: long을 보내지 않았으면 EV_BTN_SHORT */
static uint8_t  s_btn_hist = 0x07, s_btn_pressed, s_long_sent;
static uint32_t s_btn_t0;

static void task_button(void)
{
    uint8_t raw = (HAL_GPIO_ReadPin(B1_GPIO_Port, B1_Pin) == GPIO_PIN_SET);  /* GPIOC->IDR bit13, 누르면 0 */
    s_btn_hist = (uint8_t)(((s_btn_hist << 1) | raw) & 0x07);
    if (!s_btn_pressed && s_btn_hist == 0x00)
    {
        s_btn_pressed = 1; s_long_sent = 0; s_btn_t0 = HAL_GetTick();
    }
    else if (s_btn_pressed && s_btn_hist == 0x07)
    {
        s_btn_pressed = 0;
        if (!s_long_sent) fsm_post(EV_BTN_SHORT);
    }
    else if (s_btn_pressed && !s_long_sent && (HAL_GetTick() - s_btn_t0) >= s_long_ms)
    {
        s_long_sent = 1;
        fsm_post(EV_BTN_LONG);
    }
}

/* ---- 작업 3: 상태 보고 (stat 명령 때 작업 통계를 한 줄씩) ------------------------ */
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
    { "led",       10,   task_led    },
    { "button",    10,   task_button },
    { "cli",        5,   cli_poll    },   /* app_cli.c */
    { "fsm",        5,   fsm_poll    },   /* app_fsm.c */
    { "report",    20,   task_report },
};

/* ---- 셸: 변수 표 ----------------------------------------------------------- */
static void on_trace(void) { fsm_set_trace((uint8_t)s_trace); }

static const cli_var_t s_vars[] = {
    /* name       pointer      min    max    changed   help */
    { "arm_ms",  &s_arm_ms,    500, 10000, NULL,     "ARMED wait [ms]" },
    { "run_s",   &s_run_s,       1,  3600, NULL,     "RUN duration [s]" },
    { "pause_s", &s_pause_s,     1,   600, NULL,     "PAUSE limit [s]" },
    { "long_ms", &s_long_ms,   300,  5000, NULL,     "long press threshold [ms]" },
    { "trace",   &s_trace,       0,     1, on_trace, "1 = print every transition" },
};

/* ---- 셸: 명령 표 (명령은 이벤트를 넣기만 한다. 판단은 전이 표가 한다) ------------- */
static void cmd_start(int argc, char **argv) { (void)argc; (void)argv; fsm_post(EV_START); }
static void cmd_stop(int argc, char **argv)  { (void)argc; (void)argv; fsm_post(EV_STOP); }
static void cmd_fault(int argc, char **argv) { (void)argc; (void)argv; fsm_post(EV_FAULT); }
static void cmd_clear(int argc, char **argv) { (void)argc; (void)argv; fsm_post(EV_CLEAR); }

static void cmd_state(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint8_t s = fsm_state();
    printf("  state %s  in %lu ms  left %lu ms  done %lu  aborted %lu  faults %lu\n",
           fsm_state_name(s), (unsigned long)fsm_time_in_state(), (unsigned long)fsm_time_left(),
           (unsigned long)s_runs_done, (unsigned long)s_runs_abort, (unsigned long)s_faults);
}

static void cmd_stat(int argc, char **argv)
{
    (void)argc; (void)argv;
    const fsm_stats_t *f = fsm_get_stats();
    printf("  fsm events %lu  transitions %lu  ignored %lu  queue peak %lu/%u  full %lu\n",
           (unsigned long)f->events, (unsigned long)f->transitions, (unsigned long)f->ignored,
           (unsigned long)f->qpeak, (unsigned)(FSM_QSIZE - 1U), (unsigned long)f->qfull);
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
    { "start", cmd_start, "post START (same as B1 short in IDLE/PAUSE)" },
    { "stop",  cmd_stop,  "post STOP" },
    { "fault", cmd_fault, "post FAULT (simulated error)" },
    { "clear", cmd_clear, "post CLEAR (leaves FAULT after 2 s)" },
    { "state", cmd_state, "current state, time in state, time left" },
    { "stat",  cmd_stat,  "fsm counters + task statistics" },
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
  /* USER CODE BEGIN 2 */
  setvbuf(stdout, NULL, _IONBF, 0);    /* printf를 바로 __io_putchar로 (02와 같다) */
  cli_init(&huart2, s_cmds, sizeof s_cmds / sizeof s_cmds[0], s_vars, sizeof s_vars / sizeof s_vars[0]);

  printf("\n[boot] 04_FSM_Controller  SYSCLK=%lu Hz  reset cause:%s%s%s%s\n",
         (unsigned long)SystemCoreClock,
         __HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) ? " IWDG" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST)  ? " SOFTWARE" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PORRST)  ? " POWER-ON" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PINRST)  ? " NRST-PIN" : "");
  __HAL_RCC_CLEAR_RESET_FLAGS();       /* RCC->CSR.RMVF = 1 */

  fsm_init(s_states, ST_COUNT, s_trans, (uint8_t)(sizeof s_trans / sizeof s_trans[0]),
           s_ev_names, EV_COUNT, ST_IDLE);
  fsm_set_trace((uint8_t)s_trace);
  sched_init(s_tasks, sizeof s_tasks / sizeof s_tasks[0]);
  printf("B1 short: start/pause/resume, B1 long: abort. Shell: start stop fault clear state.\n");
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
