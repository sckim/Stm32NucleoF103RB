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
 * 09_BLE_Biosignal_Stream_c / stm32  —  [계층: HAL (+ CMSIS DWT·PRIMASK), 분석부 순수 C]  06 샘플러 + Feather BLE 중계
 *
 * 하는 일
 *   06과 같이 A0·A1을 250 Hz로 재고 분석한다. 다른 점은 이진 프레임을 USART1로 Feather nRF52840 Express에 넘기면
 *   Feather가 BLE(Nordic UART Service)로 PC·스마트폰에 보낸다는 것이다. BLE로 받은 셸 명령도 같은 파서로 실행한다.
 *   AD2_extension 실드 v1.0을 코프로세서 모드(JP1·JP2·JP3 2-3, JP4·JP5 개방)로 쓰는 것이 전제이다.
 *
 * 06에서 달라진 점
 *   1) USART1(PA9 TX = D8, PA10 RX = D2) 링크: app_link.c. 프레임 출력 대상을 frame_set_sink()로 바꾼다.
 *   2) out 변수: 0 = 텍스트(USART2), 1 = 프레임을 USART2로(06 뷰어), 2 = 프레임을 USART1로(BLE, 기본).
 *   3) PC7(D9) = Feather의 BLE 연결 상태. 연결되는 순간 META 프레임을 다시 보내 새 수신기가 설정을 알게 한다.
 *   4) PD2(CN7.4) = Feather 리셋(오픈 드레인). 셸 ble_reset.
 *   5) BLE로 온 명령(start, stop, algo hr_ecg, set ...)은 cli_exec_line()으로 실행한다. 응답 텍스트는 USART2로 나간다.
 *
 * 작업 표: led, button, cli(USART2 셸), link(5 ms, USART1 명령·BLE 상태), proc(5 ms, 블록 분석·출력), report
 *
 * 전원 순서: 코프로세서 모드에서 Feather는 자체 USB 전원이다. 한쪽 보드만 켜지면 신호선을 통한 역급전이 생기므로
 *   두 보드를 함께 켜고 끈다(실드 README).
 *
 * ISR vs 콜백
 *   ISR  : SysTick, DMA1_Channel1, USART1, USART2 (stm32f1xx_it.c)
 *   콜백 : ADC 반/끝 (app_acq.c), UART 3개 (app_cli.c, huart1이면 app_link.c의 link_uart_*로 넘김)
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
#include "app_acq.h"
#include "app_frame.h"
#include "src_synth.h"
#include "proc.h"
#include "app_link.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define PROC_DEFAULT   2U      /* 부팅 때 고를 알고리즘 번호 (proc_table.c): 0 raw, 1 stats, 2 hr_ecg */
#define FS_DEFAULT     250U    /* 기본 샘플링 주파수. hr_ecg 계수는 250 Hz에서 검증했다 */
#define BLINK_IDLE_MS  500U
#define BLINK_RUN_MS   100U
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
ADC_HandleTypeDef hadc1;
DMA_HandleTypeDef hdma_adc1;

IWDG_HandleTypeDef hiwdg;

TIM_HandleTypeDef htim3;

UART_HandleTypeDef huart1;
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
static void MX_USART1_UART_Init(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
/* ---- printf 리다이렉션 (02와 같다: 송신 링에 넣고 바로 반환) ----------------
 * 텍스트(out 0)는 printf로, 이진 프레임(out 1)은 frame_send()가 cli_putc()로 직접 넣는다. */
int __io_putchar(int ch)
{
    if (ch == '\n') cli_putc('\r');
    cli_putc((char)ch);
    return ch;
}

/* ---- 설정 변수 (get/set 대상) --------------------------------------------- */
static uint32_t s_algo = PROC_DEFAULT;   /* 분석 알고리즘 번호 */
static uint32_t s_fs   = FS_DEFAULT;     /* 125, 250, 500 Hz */
static uint32_t s_src  = 0;              /* 0 = ADC, 1 = 합성 ECG */
static uint32_t s_bpm  = 72;             /* 합성 ECG 심박수 */
static uint32_t s_out  = 2;              /* 0 = 텍스트, 1 = 프레임 -> USART2, 2 = 프레임 -> USART1 -> BLE */
static uint32_t s_raw  = 1;              /* 이진 모드에서 RAW 프레임도 보낼까 */

static const proc_ops_t *s_ops;
static int16_t  s_blk[ACQ_NCH * ACQ_BLK];
static uint32_t s_cyc_last, s_cyc_max, s_text_t;

/* ---- 출력: 텍스트 --------------------------------------------------------- */
static void print_text(uint32_t t0, const proc_out_t *o)
{
    for (uint32_t i = 0; i < o->nev; i++)
        if (o->ev[i].code == PROC_EV_RPEAK)
            printf("  R t=%lu.%03lu s rr=%ld ms\n", (unsigned long)(o->ev[i].t / s_fs),
                   (unsigned long)(o->ev[i].t % s_fs * 1000U / s_fs), (long)o->ev[i].val);
    if (t0 - s_text_t < s_fs) return;                /* 결과 줄은 약 1 s마다 */
    s_text_t = t0;
    printf("[%5lu.%01lu s] %s", (unsigned long)(t0 / s_fs), (unsigned long)(t0 % s_fs * 10U / s_fs), s_ops->name);
    const char *nm = s_ops->val_names;               /* "a,b,c"를 하나씩 잘라 이름=값 */
    for (uint32_t i = 0; i < o->nval; i++)
    {
        printf(" ");
        while (*nm && *nm != ',') putchar(*nm++);
        if (*nm == ',') nm++;
        printf("=%ld", (long)o->val[i]);
    }
    printf("\n");
}

/* ---- 출력: 이진 프레임 ----------------------------------------------------- */
static void send_meta(void)
{
    uint8_t b[96], *p = b;
    p = put_u16(p, (uint16_t)s_fs); p = put_u8(p, ACQ_NCH); p = put_u8(p, s_ops->id); p = put_u8(p, ACQ_BLK);
    p += snprintf((char *)p, sizeof b - 5U, "%s;%s", s_ops->name, s_ops->val_names);
    frame_send(FRAME_META, b, (uint16_t)(p - b));
}

static void send_frames(uint32_t t0, const proc_out_t *o)
{
    uint8_t b[6 + ACQ_NCH * ACQ_BLK * 2], *p;
    if (s_raw)
    {
        p = put_u32(b, t0); p = put_u8(p, ACQ_NCH); p = put_u8(p, ACQ_BLK);
        for (uint32_t i = 0; i < ACQ_NCH * ACQ_BLK; i++) p = put_u16(p, (uint16_t)s_blk[i]);
        frame_send(FRAME_RAW, b, (uint16_t)(p - b));
    }
    p = put_u32(b, t0); p = put_u8(p, s_ops->id); p = put_u8(p, o->nval);
    for (uint32_t i = 0; i < o->nval; i++) p = put_u32(p, (uint32_t)o->val[i]);
    frame_send(FRAME_RESULT, b, (uint16_t)(p - b));
    for (uint32_t i = 0; i < o->nev; i++)
    {
        p = put_u32(b, o->ev[i].t); p = put_u8(p, o->ev[i].code); p = put_u32(p, (uint32_t)o->ev[i].val);
        frame_send(FRAME_EVENT, b, (uint16_t)(p - b));
    }
}

/* ---- 시작·정지 ------------------------------------------------------------- */
static void run_start(void)
{
    s_ops = proc_table[s_algo];
    acq_set_fs(s_fs);
    s_ops->init(s_fs, ACQ_NCH);
    synth_config(s_fs, s_bpm); synth_reset();
    s_cyc_max = 0; s_text_t = 0;
    if (s_out) send_meta();
    else printf("# start fs=%lu Hz algo=%s src=%s\n", (unsigned long)acq_fs(), s_ops->name, s_src ? "synth" : "adc");
    acq_start();
    sched_set_period((uint32_t)sched_find("led"), BLINK_RUN_MS);
}

static void run_stop(void)
{
    acq_stop();
    if (!s_out) printf("# stop\n");
    sched_set_period((uint32_t)sched_find("led"), BLINK_IDLE_MS);
}

/* ---- 작업 ------------------------------------------------------------------ */
static void task_led(void) { HAL_GPIO_TogglePin(LD2_GPIO_Port, LD2_Pin); }   /* GPIOA->ODR bit5 */

static uint8_t s_btn_hist = 0x07, s_btn_pressed;
static void task_button(void)            /* 3샘플 디바운스(01과 같다), 뗄 때 시작/정지 전환 */
{
    uint8_t raw = (HAL_GPIO_ReadPin(B1_GPIO_Port, B1_Pin) == GPIO_PIN_SET);   /* GPIOC->IDR bit13 */
    s_btn_hist = (uint8_t)(((s_btn_hist << 1) | raw) & 0x07);
    if (!s_btn_pressed && s_btn_hist == 0x00) s_btn_pressed = 1;
    else if (s_btn_pressed && s_btn_hist == 0x07) { s_btn_pressed = 0; if (acq_running()) run_stop(); else run_start(); }
}

/* 블록 하나: 받기 -> (합성 신호로 덮기) -> 분석(시간 측정) -> 출력 */
static void task_proc(void)
{
    uint32_t t0;
    if (!acq_get(s_blk, &t0)) return;
    if (s_src) synth_fill(s_blk, ACQ_BLK, ACQ_NCH);
    proc_out_t o;
    uint32_t c0 = DWT->CYCCNT;
    s_ops->process(s_blk, ACQ_BLK, t0, &o);
    s_cyc_last = DWT->CYCCNT - c0;
    if (s_cyc_last > s_cyc_max) s_cyc_max = s_cyc_last;
    if (s_out) send_frames(t0, &o); else print_text(t0, &o);
}

static uint32_t s_rep_step;
static uint8_t  s_rep_req;
static void task_report(void)            /* stat 명령 때 작업 통계 표를 한 줄씩 (02와 같다) */
{
    if (s_rep_step == 0) { if (!s_rep_req) return; s_rep_req = 0; sched_print_header(); s_rep_step = 2; }
    else { sched_print_task(s_rep_step - 2); s_rep_step = (s_rep_step - 2 + 1 < sched_count()) ? s_rep_step + 1 : 0; }
}

/* ---- BLE 링크 작업: USART1 명령 실행 + 연결 상태 가장자리 ------------------------ */
static uint8_t s_ble_prev;
static void task_link(void)
{
    link_poll();                                   /* BLE로 온 명령 한 줄 -> cli_exec_line() */
    uint8_t c = link_ble_connected();              /* PC7 */
    if (c && !s_ble_prev)
    {
        printf("[ble] connected\n");
        if (acq_running() && s_out == 2U) send_meta();   /* 새 수신기가 fs·알고리즘을 알도록 */
    }
    else if (!c && s_ble_prev) printf("[ble] disconnected\n");
    s_ble_prev = c;
}

static sched_task_t s_tasks[] = {
    /* name      period  function */
    { "led",      500,   task_led    },
    { "button",    10,   task_button },
    { "cli",        5,   cli_poll    },
    { "link",       5,   task_link   },
    { "proc",       5,   task_proc   },
    { "report",    20,   task_report },
};

/* ---- 셸 -------------------------------------------------------------------- */
static void set_sink(void) { frame_set_sink(s_out == 2U ? link_putc : cli_putc); }

static void on_restart(void)             /* 실행 중에 바뀌면 새 설정으로 다시 시작 */
{
    set_sink();
    if (s_fs < 188U) s_fs = 125U; else if (s_fs < 375U) s_fs = 250U; else s_fs = 500U;   /* 125·250·500만 */
    if (acq_running()) run_start();
}
static void on_synth(void) { synth_config(s_fs, s_bpm); }

static const cli_var_t s_vars[] = {
    /* name     pointer   min  max   changed     help */
    { "algo",  &s_algo,   0,   2,   on_restart, "analysis: 0 raw, 1 stats, 2 hr_ecg (type 'algo')" },
    { "fs",    &s_fs,   125, 500,   on_restart, "sampling rate: 125, 250, 500 Hz" },
    { "src",   &s_src,    0,   1,   NULL,       "0 = ADC A0/A1, 1 = synthetic ECG" },
    { "bpm",   &s_bpm,   30, 100,   on_synth,   "synthetic ECG heart rate" },
    { "out",   &s_out,    0,   2,   on_restart, "0 = text, 1 = frames on USART2 (06 viewer), 2 = frames to BLE" },
    { "raw",   &s_raw,    0,   1,   NULL,       "binary mode: also send RAW frames" },
};

static void cmd_start(int argc, char **argv) { (void)argc; (void)argv; run_start(); }
static void cmd_stop(int argc, char **argv)  { (void)argc; (void)argv; run_stop(); }
static void cmd_algo(int argc, char **argv)     /* "algo" = 목록, "algo hr_ecg" = 이름으로 바꾸기 */
{
    if (argc >= 2)
    {
        for (uint32_t i = 0; i < proc_count; i++)
            if (strcmp(argv[1], proc_table[i]->name) == 0)
            {
                s_algo = i;
                on_restart();                       /* 실행 중이면 새 알고리즘으로 다시 시작 */
                printf("  algo = %s\n", proc_table[i]->name);
                return;
            }
        printf("error: no algorithm '%s'\n", argv[1]);
    }
    for (uint32_t i = 0; i < proc_count; i++)
        printf("  %lu %-8s %s%s\n", (unsigned long)i, proc_table[i]->name, proc_table[i]->val_names, i == s_algo ? "  <- current" : "");
}
static void cmd_stat(int argc, char **argv)
{
    (void)argc; (void)argv;
    const acq_stats_t *a = acq_get_stats();
    uint32_t blk_cyc = SystemCoreClock / s_fs * ACQ_BLK;          /* 블록 주기 동안의 CPU 사이클 */
    printf("  %s fs %lu Hz  blocks %lu  overrun %lu  frames %lu  proc %lu cyc (max %lu) = load %lu.%02lu %%\n",
           acq_running() ? "RUN" : "stop", (unsigned long)acq_fs(), (unsigned long)a->blocks, (unsigned long)a->overrun,
           (unsigned long)frame_count(), (unsigned long)s_cyc_last, (unsigned long)s_cyc_max,
           (unsigned long)(s_cyc_max * 100U / blk_cyc), (unsigned long)((uint64_t)s_cyc_max * 10000U / blk_cyc % 100U));
    s_rep_req = 1;
}
static void cmd_reset(int argc, char **argv) { (void)argc; (void)argv; acq_stop(); printf("resetting...\n"); cli_flush(); NVIC_SystemReset(); }

static void cmd_ble(int argc, char **argv)
{
    (void)argc; (void)argv;
    const link_stats_t *l = link_get_stats();
    printf("  BLE %s (PC7)  link tx %lu B wait %lu drop %lu  rx %lu B lines %lu drop %lu err %lu  out=%lu\n",
           link_ble_connected() ? "connected" : "not connected",
           (unsigned long)l->tx_bytes, (unsigned long)l->tx_wait, (unsigned long)l->tx_drop,
           (unsigned long)l->rx_bytes, (unsigned long)l->lines, (unsigned long)l->rx_drop, (unsigned long)l->rx_err,
           (unsigned long)s_out);
}
static void cmd_ble_reset(int argc, char **argv) { (void)argc; (void)argv; printf("resetting Feather (PD2 low 10 ms)\n"); link_reset_feather(); }

static const cli_cmd_t s_cmds[] = {
    { "start", cmd_start, "start sampling (B1 short press toggles)" },
    { "stop",  cmd_stop,  "stop sampling" },
    { "algo",  cmd_algo,  "algo = list, algo <name> = switch (e.g. algo hr_ecg)" },
    { "stat",  cmd_stat,  "blocks, overrun, processing load, task statistics" },
    { "ble",   cmd_ble,   "BLE link status and counters" },
    { "ble_reset", cmd_ble_reset, "reset the Feather through PD2" },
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
  MX_USART1_UART_Init();
  /* USER CODE BEGIN 2 */
  setvbuf(stdout, NULL, _IONBF, 0);    /* printf를 바로 __io_putchar로 (02와 같다) */
  cli_init(&huart2, s_cmds, sizeof s_cmds / sizeof s_cmds[0], s_vars, sizeof s_vars / sizeof s_vars[0]);

  printf("\n[boot] 09_BLE_Biosignal_Stream  SYSCLK=%lu Hz  reset cause:%s%s%s%s\n",
         (unsigned long)SystemCoreClock,
         __HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) ? " IWDG" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_SFTRST)  ? " SOFTWARE" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PORRST)  ? " POWER-ON" : "",
         __HAL_RCC_GET_FLAG(RCC_FLAG_PINRST)  ? " NRST-PIN" : "");
  __HAL_RCC_CLEAR_RESET_FLAGS();       /* RCC->CSR.RMVF = 1 */

  link_init(&huart1);                  /* USART1 수신 인터럽트 (Feather -> STM32 명령) */
  set_sink();                          /* out = 2: 프레임은 USART1 -> Feather -> BLE */
  acq_init(&hadc1, &htim3);            /* ADC 보정 */
  s_ops = proc_table[s_algo];
  sched_init(s_tasks, sizeof s_tasks / sizeof s_tasks[0]);   /* DWT CYCCNT도 켠다 */
  printf("Frames -> USART1 -> Feather -> BLE (out 2). 'start' or B1, or send 'start' over BLE. 'ble' = link status.\n");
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
  htim3.Init.Period = 399;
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
  /* TIM3: 64MHz / (PSC+1 = 640) = 100kHz (10us 눈금), ARR = 399 -> 250Hz 업데이트 이벤트 (기본 fs).
   *   TIM3->PSC = 639, TIM3->ARR = 100000/fs - 1 (실행 중 acq_set_fs()가 바꾼다),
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
  * @brief USART1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_USART1_UART_Init(void)
{

  /* USER CODE BEGIN USART1_Init 0 */

  /* USER CODE END USART1_Init 0 */

  /* USER CODE BEGIN USART1_Init 1 */

  /* USER CODE END USART1_Init 1 */
  huart1.Instance = USART1;
  huart1.Init.BaudRate = 115200;
  huart1.Init.WordLength = UART_WORDLENGTH_8B;
  huart1.Init.StopBits = UART_STOPBITS_1;
  huart1.Init.Parity = UART_PARITY_NONE;
  huart1.Init.Mode = UART_MODE_TX_RX;
  huart1.Init.HwFlowCtl = UART_HWCONTROL_NONE;
  huart1.Init.OverSampling = UART_OVERSAMPLING_16;
  if (HAL_UART_Init(&huart1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN USART1_Init 2 */
  /* USART1 = Feather 링크: PA9(D8) TX -> 실드 JP1 2-3 -> Feather RX, PA10(D2) RX <- JP2 2-3 <- Feather TX.
   * USART1은 APB2(64 MHz)라 BRR = 64 MHz / 115200 = 555.6 -> DIV_Mantissa 34, DIV_Fraction 12 (오차 약 0.01 %) */
  /* USER CODE END USART1_Init 2 */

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

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(FTH_NRST_GPIO_Port, FTH_NRST_Pin, GPIO_PIN_SET);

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

  /*Configure GPIO pin : BLE_CONN_D9_Pin */
  GPIO_InitStruct.Pin = BLE_CONN_D9_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_PULLDOWN;
  HAL_GPIO_Init(BLE_CONN_D9_GPIO_Port, &GPIO_InitStruct);

  /*Configure GPIO pin : FTH_NRST_Pin */
  GPIO_InitStruct.Pin = FTH_NRST_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_OD;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(FTH_NRST_GPIO_Port, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */
  /* [레지스터] PC7(D9) = Feather pin 9의 BLE 연결 상태: GPIOC->CRL CNF7 = 10 + ODR7 = 0 (풀다운 입력). Feather가 없으면 0.
   * PD2(CN7.4) = Feather 리셋(실드 JP3 2-3): GPIOD->CRL CNF2 = 01 (오픈 드레인 출력), ODR2 = 1 (High-Z). 리셋 때만 Low.
   * 실드 README 규칙: PD2는 평상시 High-Z, Nucleo 리셋 중에는 입력(플로팅)이라 Feather를 리셋하지 않는다. */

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
