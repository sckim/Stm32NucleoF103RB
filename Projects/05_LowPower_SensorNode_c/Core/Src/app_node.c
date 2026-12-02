/**
 * app_node.c  —  [계층: HAL (I2C·RTC·PWR·IWDG·GPIO EXTI) + CMSIS]  저전력 센서 노드 구현
 *
 * 잠들고 깨어나는 경로 (RM0008 5.3 Stop 모드, 10장 EXTI)
 *   1) 알람 설정: HAL_RTC_SetAlarm_IT() -> RTC->ALRH/ALRL = 지금 + period_s, RTC->CRH.ALRIE = 1,
 *                 EXTI->IMR bit17 = 1, EXTI->RTSR bit17 = 1 (RTC 알람은 EXTI 라인 17에 연결)
 *   2) 잠들기 전 : 송신 링을 비운다(cli_flush), SysTick 인터럽트를 끈다(HAL_SuspendTick, ES096 2.2.3 회피책),
 *                 IWDG를 리프레시한다(IWDG는 Stop 중에도 센다)
 *   3) Stop 진입 : HAL_PWR_EnterSTOPMode(LOWPOWERREGULATOR_ON, WFI)
 *                 = PWR->CR.PDDS = 0, LPDS = 1, SCB->SCR.SLEEPDEEP = 1, WFI. 1.8 V 영역 클럭(PLL, HSI, HSE)이 멈춘다.
 *                 SRAM과 레지스터는 유지된다. LSE(RTC)와 LSI(IWDG)는 계속 돈다.
 *   4) 기상     : RTC 알람(EXTI17) 또는 B1(EXTI13) 인터럽트 -> 해당 ISR -> HAL 콜백이 원인 플래그를 세운다.
 *                 WFI 다음 줄부터 이어서 실행된다. 이때 시스템 클럭은 HSI 8 MHz이다(RM0008 5.3).
 *   5) 복구     : SystemClock_Config()로 PLL 64 MHz 복구, HAL_ResumeTick(), IWDG 리프레시
 *
 * 백업 레지스터 (BKP->DR1~DR10, 16비트, 리셋·Stop·Standby를 거쳐도 유지. VBAT이 없으면 전원 차단 시 사라진다)
 *   DR1 = 0xA55A (초기화 표시), DR2 = RTC 기상 누적 횟수, DR3 = 마지막 온도 [0.01 °C, 부호 있음], DR4 = 부팅 횟수
 *
 * ISR vs 콜백
 *   EXTI15_10_IRQHandler, RTC_Alarm_IRQHandler (stm32f1xx_it.c, 진짜 ISR)
 *   HAL_GPIO_EXTI_Callback, HAL_RTC_AlarmAEventCallback (이 파일, ISR 문맥): 원인 플래그만 세운다.
 */
#include "app_node.h"
#include "main.h"            /* LD2_Pin, LD2_GPIO_Port, B1_Pin */
#include "app_cli.h"
#include <stdio.h>

void SystemClock_Config(void);       /* main.c (CubeMX 생성). Stop에서 깨어난 뒤 다시 부른다 */

#define MPU_ADDR        (0x68U << 1)  /* AD0 = GND. HAL은 8비트(왼쪽으로 민) 주소를 받는다 */
#define MPU_WHO_AM_I    0x75U
#define MPU_PWR_MGMT_1  0x6BU         /* bit6 SLEEP */
#define MPU_PWR_MGMT_2  0x6CU         /* bit2..0 STBY_XG/YG/ZG: 자이로 대기 */
#define MPU_ACCEL_XOUT  0x3BU         /* ACCEL X,Y,Z (6) + TEMP (2) = 8바이트 연속 */
#define MPU_WAKE_MS     50U           /* 센서 기상 후 첫 측정까지 기다리는 시간. 여유를 둔 값이며 데이터시트 수치로 확인 못함 */

#define BKP_MAGIC       0xA55AU

static I2C_HandleTypeDef  *s_i2c;
static RTC_HandleTypeDef  *s_rtc;
static IWDG_HandleTypeDef *s_wdg;

static uint32_t s_period_s = 5, s_awake_s = 30;
static uint8_t  s_sensor_ok;
static uint32_t s_awake_until;              /* HAL_GetTick 기준, AWAKE 창 끝 */
static volatile uint8_t s_wake_rtc, s_wake_btn, s_btn_evt;
static node_stats_t s_st;

/* ------------------------------------------------------------------------- */
/* HAL 콜백 (ISR 문맥) — 원인 플래그만                                          */
/* ------------------------------------------------------------------------- */
/* [콜백] EXTI13 하강 에지(B1). EXTI15_10_IRQHandler -> HAL_GPIO_EXTI_IRQHandler(EXTI->PR bit13 지움) -> 여기 */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
    if (GPIO_Pin == B1_Pin) { s_wake_btn = 1; s_btn_evt = 1; }
}

/* [콜백] RTC 알람(EXTI17). RTC_Alarm_IRQHandler -> HAL_RTC_AlarmIRQHandler(ALRF, EXTI->PR bit17 지움) -> 여기 */
void HAL_RTC_AlarmAEventCallback(RTC_HandleTypeDef *hrtc)
{
    (void)hrtc;
    s_wake_rtc = 1;
}

/* ------------------------------------------------------------------------- */
/* RTC·BKP 도우미                                                              */
/* ------------------------------------------------------------------------- */
static uint32_t rtc_sec_of_day(void)
{
    RTC_TimeTypeDef t;
    HAL_RTC_GetTime(s_rtc, &t, RTC_FORMAT_BIN);   /* RTC->CNTH:CNTL을 읽어 시:분:초로 (F1은 달력 하드웨어가 없다) */
    return t.Hours * 3600U + t.Minutes * 60U + t.Seconds;
}

static void rtc_alarm_in(uint32_t sec)
{
    uint32_t s = (rtc_sec_of_day() + sec) % 86400U;
    RTC_AlarmTypeDef a = {0};
    a.Alarm = RTC_ALARM_A;                         /* F1의 알람은 하나뿐 */
    a.AlarmTime.Hours   = (uint8_t)(s / 3600U);
    a.AlarmTime.Minutes = (uint8_t)((s / 60U) % 60U);
    a.AlarmTime.Seconds = (uint8_t)(s % 60U);
    HAL_RTC_SetAlarm_IT(s_rtc, &a, RTC_FORMAT_BIN); /* RTC->ALR, CRH.ALRIE, EXTI17 상승 에지 + IMR */
}

static uint32_t bkp_rd(uint32_t r)              { return HAL_RTCEx_BKUPRead(s_rtc, r); }
static void     bkp_wr(uint32_t r, uint32_t v)  { HAL_RTCEx_BKUPWrite(s_rtc, r, v & 0xFFFFU); }   /* BKP->DRx는 16비트 */

void node_clear_bkp(void)
{
    bkp_wr(RTC_BKP_DR1, BKP_MAGIC);
    bkp_wr(RTC_BKP_DR2, 0); bkp_wr(RTC_BKP_DR3, 0); bkp_wr(RTC_BKP_DR4, 0);
}

void node_print_bkp(void)
{
    int32_t t = (int16_t)bkp_rd(RTC_BKP_DR3);              /* 16비트를 부호 있는 값으로 */
    int32_t m = t < 0 ? -t : t;
    printf("  BKP DR1=0x%04lX DR2(rtc wakes)=%lu DR3(last temp)=%s%ld.%02ld C DR4(boots)=%lu\n",
           (unsigned long)bkp_rd(RTC_BKP_DR1), (unsigned long)bkp_rd(RTC_BKP_DR2),
           t < 0 ? "-" : "", (long)(m / 100), (long)(m % 100), (unsigned long)bkp_rd(RTC_BKP_DR4));
}

/* ------------------------------------------------------------------------- */
/* MPU6050                                                                    */
/* ------------------------------------------------------------------------- */
static HAL_StatusTypeDef mpu_wr(uint8_t reg, uint8_t v)
{
    return HAL_I2C_Mem_Write(s_i2c, MPU_ADDR, reg, I2C_MEMADD_SIZE_8BIT, &v, 1, 20);
}

static void mpu_detect(void)
{
    uint8_t id = 0;
    s_sensor_ok = (HAL_I2C_Mem_Read(s_i2c, MPU_ADDR, MPU_WHO_AM_I, I2C_MEMADD_SIZE_8BIT, &id, 1, 20) == HAL_OK && id == 0x68U);
    if (s_sensor_ok)
    {
        mpu_wr(MPU_PWR_MGMT_2, 0x07);              /* 자이로 3축 대기: 가속도·온도만 쓴다 */
        mpu_wr(MPU_PWR_MGMT_1, 0x40);              /* SLEEP = 1: 측정할 때만 깨운다 */
    }
    printf("  MPU6050 at 0x68 (PB8 SCL, PB9 SDA): %s (WHO_AM_I = 0x%02X)\n", s_sensor_ok ? "found" : "NOT found", id);
}

void node_sample(void)
{
    char tm[16];                                          /* "hh:mm:ss" + 여유 */
    uint32_t sd = rtc_sec_of_day() % 86400U;
    snprintf(tm, sizeof tm, "%02lu:%02lu:%02lu", (unsigned long)(sd / 3600U), (unsigned long)(sd / 60U % 60U), (unsigned long)(sd % 60U));
    s_st.samples++;
    if (!s_sensor_ok) { printf("[%s] #%lu no sensor\n", tm, (unsigned long)s_st.samples); return; }

    uint8_t b[8];
    HAL_StatusTypeDef r = mpu_wr(MPU_PWR_MGMT_1, 0x00);   /* SLEEP = 0, 내부 8 MHz 발진기 */
    HAL_Delay(MPU_WAKE_MS);
    if (r == HAL_OK) r = HAL_I2C_Mem_Read(s_i2c, MPU_ADDR, MPU_ACCEL_XOUT, I2C_MEMADD_SIZE_8BIT, b, 8, 20);
    mpu_wr(MPU_PWR_MGMT_1, 0x40);                          /* 다시 SLEEP */
    if (r != HAL_OK) { s_st.sensor_err++; printf("[%s] #%lu i2c error\n", tm, (unsigned long)s_st.samples); return; }

    int16_t ax = (int16_t)(b[0] << 8 | b[1]), ay = (int16_t)(b[2] << 8 | b[3]), az = (int16_t)(b[4] << 8 | b[5]);
    int16_t tr = (int16_t)(b[6] << 8 | b[7]);
    int32_t t100 = (int32_t)tr * 100 / 340 + 3653;          /* T[°C] = raw/340 + 36.53 (04_I2C_MPU6050_c와 같은 식) */
    int32_t m = t100 < 0 ? -t100 : t100;                     /* -0.5 °C도 "-0.50"으로 찍히게 부호를 따로 */
    printf("[%s] #%lu ax=%ld ay=%ld az=%ld mg  T=%s%ld.%02ld C\n", tm, (unsigned long)s_st.samples,
           (long)ax * 1000 / 16384, (long)ay * 1000 / 16384, (long)az * 1000 / 16384,    /* ±2 g: 16384 LSB/g */
           t100 < 0 ? "-" : "", (long)(m / 100), (long)(m % 100));
    bkp_wr(RTC_BKP_DR3, (uint32_t)(uint16_t)(int16_t)t100);
}

/* ------------------------------------------------------------------------- */
void node_init(I2C_HandleTypeDef *hi2c, RTC_HandleTypeDef *hrtc, IWDG_HandleTypeDef *hiwdg)
{
    s_i2c = hi2c; s_rtc = hrtc; s_wdg = hiwdg;
    if (bkp_rd(RTC_BKP_DR1) != BKP_MAGIC) { printf("  BKP empty (first power-on or VBAT lost): initialised\n"); node_clear_bkp(); }
    bkp_wr(RTC_BKP_DR4, bkp_rd(RTC_BKP_DR4) + 1U);
    printf("  RTC clock: %s\n", __HAL_RCC_GET_RTC_SOURCE() == RCC_RTCCLKSOURCE_LSE ? "LSE 32.768 kHz" : "LSI ~40 kHz (inaccurate)");
    mpu_detect();
    s_awake_until = HAL_GetTick() + s_awake_s * 1000U;
}

void node_config(uint32_t period_s, uint32_t awake_s, uint8_t dbg_stop)
{
    s_period_s = period_s > NODE_PERIOD_MAX_S ? NODE_PERIOD_MAX_S : period_s;
    s_awake_s  = awake_s;
    if (dbg_stop) HAL_DBGMCU_EnableDBGStopMode();     /* DBGMCU->CR.DBG_STOP = 1: Stop 중에도 디버거 연결 유지(전류는 커진다) */
    else          HAL_DBGMCU_DisableDBGStopMode();    /* 전류 측정용 */
}

uint8_t node_sensor_ok(void) { return s_sensor_ok; }
const node_stats_t *node_get_stats(void) { return &s_st; }
void node_sleep_now(void) { s_awake_until = HAL_GetTick(); }

uint32_t node_awake_left_ms(void)
{
    int32_t d = (int32_t)(s_awake_until - HAL_GetTick());
    return d > 0 ? (uint32_t)d : 0U;
}

/* SLEEP 반복. B1로 깨어나면 돌아온다.
 * B1 플래그(s_wake_btn)는 루프 맨 앞에서 본다. 측정·출력 중(Run 상태)에 누른 것도 놓치지 않기 위해서이다. */
static void sleep_loop(void)
{
    uint32_t t_run0 = HAL_GetTick();
    s_wake_btn = 0;
    printf("[sleep] Stop mode, RTC alarm every %lu s. Press B1 to get the shell back.\n", (unsigned long)s_period_s);
    for (;;)
    {
        if (s_wake_btn)                                      /* B1: AWAKE로 돌아간다 */
        {
            s_wake_btn = 0;
            s_btn_evt = 0;
            s_st.wake_btn++;
            s_awake_until = HAL_GetTick() + s_awake_s * 1000U;
            printf("[wake] B1 -> shell for %lu s\n", (unsigned long)s_awake_s);
            cli_prompt();
            s_st.run_ms += HAL_GetTick() - t_run0;
            return;
        }
        cli_flush();                                         /* 마지막 글자(TC)까지 내보낸다. Stop 중에는 USART도 멈춘다 */
        HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_RESET);
        s_wake_rtc = 0;
        rtc_alarm_in(s_period_s);
        uint32_t sd0 = rtc_sec_of_day();
        s_st.run_ms += HAL_GetTick() - t_run0;
        HAL_IWDG_Refresh(s_wdg);                            /* IWDG->KR = 0xAAAA: Stop 중에도 카운터는 줄어든다 */

        HAL_SuspendTick();                                   /* SysTick->CTRL.TICKINT = 0 */
        HAL_PWR_EnterSTOPMode(PWR_LOWPOWERREGULATOR_ON, PWR_STOPENTRY_WFI);   /* ---- 여기서 잠든다 ---- */

        SystemClock_Config();                                /* HSI 8 MHz -> PLL 64 MHz 복구 */
        HAL_ResumeTick();
        HAL_IWDG_Refresh(s_wdg);
        t_run0 = HAL_GetTick();
        s_st.slept_s += (rtc_sec_of_day() + 86400U - sd0) % 86400U;

        if (s_wake_rtc)
        {
            s_st.wake_rtc++;
            bkp_wr(RTC_BKP_DR2, bkp_rd(RTC_BKP_DR2) + 1U);
            HAL_GPIO_WritePin(LD2_GPIO_Port, LD2_Pin, GPIO_PIN_SET);   /* 측정 중 LD2 켬 */
            node_sample();
        }
        else if (!s_wake_btn) s_st.wake_other++;
    }
}

/* 작업 함수 (AWAKE 중 main 루프) */
void node_poll(void)
{
    if (s_btn_evt)
    {
        s_btn_evt = 0;
        s_awake_until = HAL_GetTick() + s_awake_s * 1000U;
        printf("[B1] awake for %lu more s\n", (unsigned long)s_awake_s);
    }
    if ((int32_t)(HAL_GetTick() - s_awake_until) >= 0) sleep_loop();
}
