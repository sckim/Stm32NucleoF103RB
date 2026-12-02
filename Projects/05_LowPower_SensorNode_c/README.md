# 05_LowPower_SensorNode_c

> 계층: **HAL** (+ CMSIS DWT·PRIMASK) — 검토 전 (PlatformIO 빌드만 확인, 실보드 확인 못함)

> CubeMX(`LowPower_SensorNode.ioc`) 생성 코드 기반. 사용자 코드는 `/* USER CODE BEGIN ... */` 영역 안과 CubeMX가 만들지 않는 `app_sched`·`app_cli`·`app_node`(.c/.h)에만 있다. `.ioc`는 02 템플릿에 `09_WatchDog_Sleep/04_Stop_Mode_EXTI_c`(B1 EXTI), `05_Standby_RTC_Wakeup_c`(RTC, LSE→LSI 대체 MspInit), `04_I2C_Communication/02_PCF8574_Output`(I2C1 PB8/PB9)의 설정을 합치고 IWDG를 PR 256·RLR 4095로 바꿔 직접 편집했다. RTC 알람 인터럽트(`NVIC.RTC_Alarm_IRQn`)도 더했다. CubeMX에서 열어 한 번 Generate 해 확인할 것.

예제설명: [LowPower_SensorNode 예제설명.html](LowPower_SensorNode%20예제설명.html)

배터리로 오래 동작하는 측정 노드의 뼈대이다. 대부분의 시간은 Stop 모드로 자고, RTC 알람으로 `period_s`(기본 5 s)마다 깨어나 MPU6050의 가속도와 온도를 한 번 읽어 출력한 뒤 다시 잔다. 기상 횟수와 마지막 온도는 백업 레지스터에 남는다. 부팅 직후와 B1을 누른 뒤 `awake_s`(기본 30 s) 동안은 깨어 있어 셸을 쓸 수 있다.

## 동작 모드

```
부팅 ─▶ AWAKE (awake_s, 셸 사용 가능, period_s마다 측정)
           │ awake_s 경과 또는 sleep 명령
           ▼
        SLEEP 반복: [알람 설정 → IWDG 리프레시 → Stop] ─RTC 알람─▶ [클럭 복구 → 측정 → BKP 기록] ─┐
           ▲                                                                                     │
           └─────────────────────────────────────────────────────────────────────────────────────┘
        SLEEP 중 B1(EXTI13) ─▶ AWAKE로 복귀
```

## 02에서 달라진 점

| 항목 | 02 | 05 |
|---|---|---|
| 새 주변장치 | — | I2C1(리맵 PB8/PB9), RTC(LSE, 알람 인터럽트), EXTI13(B1), PWR Stop 모드, BKP |
| B1 | 10 ms 폴링 디바운스 | EXTI13 하강 에지 인터럽트. Stop 중에는 SysTick이 멈춰 폴링으로는 깨어날 수 없다 |
| IWDG | PR 64, RLR 624 → 약 1 s | PR 256, RLR 4095 → 17.5~35 s. Stop 중에도 세기 때문 |
| 새 모듈 | — | `app_node.c/.h`: 센서, 알람, Stop 진입·복구, 기상 원인, BKP |
| 셸 | led, uptime, stat | sample, sleep, stat, bkp, bkpclr / 변수 `period_s`, `awake_s`, `dbg` |

## 핵심 학습 내용

- **Stop 모드**: `HAL_PWR_EnterSTOPMode(PWR_LOWPOWERREGULATOR_ON, PWR_STOPENTRY_WFI)` = PWR->CR.PDDS 0, LPDS 1, SCB->SCR.SLEEPDEEP 1, WFI. 1.8 V 영역의 클럭(PLL·HSI·HSE)이 멈추고 SRAM과 레지스터는 유지된다. 깨어나면 WFI 다음 줄부터 이어서 실행한다.
- **깨어난 뒤 클럭은 HSI 8 MHz이다**(RM0008 Rev 21 p75). `SystemClock_Config()`를 다시 불러 PLL 64 MHz로 되돌린 뒤 `HAL_ResumeTick()`을 부른다. 안 하면 UART 보레이트가 8배 어긋난다.
- **RTC 알람으로 Stop에서 깨어나려면 EXTI 라인 17을 상승 에지로 설정해야 한다**(RM0008 p77). `HAL_RTC_SetAlarm_IT()`가 RTC->CRH.ALRIE와 EXTI17 IMR·RTSR을 함께 켠다.
- **IWDG는 Stop 중에도 센다**(RM0008 p75, 19.2절 p494). 한 번 켜면 리셋 외에는 멈출 수 없다. 그래서 IWDG를 최대 타임아웃 4096 × 256 / f<sub>LSI</sub>로 늘렸다. LSI가 30~60 kHz로 흔들리므로 최단 17.5 s이다. 알람 주기는 15 s 이하로 제한하고, 잠들기 직전과 깨어난 직후에 리프레시한다.
- **SysTick을 멈춘다**: `HAL_SuspendTick()`. DBG_STOP = 1 상태에서 SysTick 인터럽트가 켜져 있으면 SysTick이 Stop을 깨운다(ES096 2.2.3). 정오표의 회피책이다.
- **잠들기 전에 송신을 끝낸다**: Stop 중에는 USART도 멈춘다. `cli_flush()`로 송신 링을 비우고 마지막 바이트의 TC까지 기다린다.
- **백업 레지스터**: BKP->DR1~DR10(16비트)은 리셋·Stop·Standby를 거쳐도 남는다. VBAT이 없으면 전원을 완전히 끌 때 사라진다. DR1 = 0xA55A(초기화 표시), DR2 = RTC 기상 누적, DR3 = 마지막 온도(0.01 °C), DR4 = 부팅 횟수.
- **평균 전류는 깨어 있는 시간이 정한다**: Stop 전류는 저전력 레귤레이터 3.3 V에서 전형값 14 µA(DS5319 Rev 19 Table 16 p44, IWDG를 끈 조건)이고, Run 전류는 HSI 64 MHz에서 23.9~31.4 mA(Table 17 p47)이다. 깨어 있는 시간의 대부분은 센서 기상 대기 50 ms이다. 5 s 주기라면 약 25 mA × 56 ms / 5 s ≈ 0.28 mA로, Stop 전류의 약 20배가 깨어 있는 시간에서 나온다(추정, 측정 안 함). `stat`이 같은 식으로 추정값을 보여 준다.

## 셸

| 명령 | 하는 일 |
|---|---|
| `sample` | 지금 한 번 측정 |
| `sleep` | AWAKE 창을 바로 끝내고 SLEEP 반복으로 |
| `stat` | 측정·기상 횟수, SLEEP 반복의 Run 비율, 평균 전류 추정, 작업 통계 |
| `bkp` / `bkpclr` | 백업 레지스터 보기 / 카운터 지우기 |
| `help`, `get`, `set`, `reset` | 02와 같다. `reset` 뒤에도 BKP 값은 남는다 |

| 변수 | 범위 | 기본 | 뜻 |
|---|---|---|---|
| `period_s` | 2~15 s | 5 | 측정·RTC 기상 주기. 15 s 상한은 IWDG 최단 타임아웃 17.5 s 때문 |
| `awake_s` | 5~600 s | 30 | 부팅·B1 뒤 깨어 있는 창 |
| `dbg` | 0~1 | 1 | 1 = DBGMCU_CR.DBG_STOP(Stop 중 디버거 유지, 전류 큼), 0 = 전류 측정용 |

## 배선

| MPU6050(GY-521 등) | Nucleo | 실드 |
|---|---|---|
| VCC | 3.3 V | J1 3V3 |
| GND | GND | J1 GND |
| SCL | PB8 (Arduino D15) | J1 SCL |
| SDA | PB9 (Arduino D14) | J1 SDA |
| AD0 | GND (주소 0x68) | — |

- I2C1을 PB8/PB9로 쓰려면 AFIO->MAPR.I2C1_REMAP = 1이 필요하다(RM0008 Table 55). CubeMX가 PB8/PB9를 고르면 `HAL_I2C_MspInit()`에 `__HAL_AFIO_REMAP_I2C1_ENABLE()`이 생성된다.
- 센서가 없어도 동작한다. 부팅 때 `NOT found`가 나오고 측정 줄에 `no sensor`가 찍힌다.
- [AD2_extension 실드](../README.md#하드웨어)의 J1은 3.3 V I2C 헤더이다.

## 전류 측정

- Nucleo의 JP6(IDD) 점퍼를 빼고 그 자리에 전류계를 직렬로 연결하면 MCU 전류만 잰다(UM1724 7.8절 p24). 보드 전체 USB 전류에는 ST-Link 회로가 포함되어 Stop 전류를 볼 수 없다.
- `set dbg 0`으로 DBG_STOP을 끄고 잰다. DBG_STOP = 1이면 Stop 중에도 디버그용 클럭이 살아 있어 전류가 크다.
- DBG_STOP = 0 상태로 잠든 보드에 업로드가 실패하면, B1로 깨운 상태에서 올리거나 RESET 버튼을 누른 채 업로드를 시작한다.
- 센서 모듈(전원 LED, 레귤레이터)의 전류는 JP6에 포함되지 않는다. 노드 전체의 배터리 수명을 보려면 센서 모듈 쪽도 따로 잰다.

## ISR vs 콜백

- 진짜 ISR: `SysTick_Handler`, `USART2_IRQHandler`, `EXTI15_10_IRQHandler`(B1), `RTC_Alarm_IRQHandler`(EXTI17).
- HAL 콜백(ISR 문맥, app_node.c): `HAL_GPIO_EXTI_Callback`(B1 기상·연장 플래그), `HAL_RTC_AlarmAEventCallback`(RTC 기상 플래그). 플래그만 세운다. UART 콜백 3개는 app_cli.c.
- 측정·출력·BKP 기록은 깨어난 뒤 main 문맥에서 한다.

## 설계상 한계

- SLEEP 반복은 `node` 작업 안에서 도는 루프이다. 그동안 스케줄러가 돌지 않으므로, AWAKE로 돌아온 직후 작업들의 `late`가 한 번 늘 수 있다.
- RTC 알람은 초 단위이고 현재 초의 남은 부분을 모르므로, 실제 잠자는 시간은 `period_s − 1`~`period_s` 초 사이이다.
- LSE가 없거나 시작하지 못하면 RTC가 LSI(30~60 kHz)로 돌아 시각과 주기가 크게 틀린다. 부팅 때 `RTC clock:`으로 확인한다.
- **CubeMX Generate 뒤 확인할 것**: 지금 `SystemClock_Config()`는 HSI·PLL만 설정하고, RTC 클럭 선택(LSE, LSI 대체)은 `HAL_RTC_MspInit()`의 USER CODE가 한다(`09_WatchDog_Sleep/05_Standby_RTC_Wakeup_c`와 같은 방식). CubeMX가 `SystemClock_Config()`에 LSE 켜기와 RTC 클럭 선택(`HAL_RCCEx_PeriphCLKConfig`)을 생성한다면, 그 함수는 Stop에서 깨어날 때마다 다시 불리므로 문제가 된다. LSI로 대체된 보드에서는 백업 도메인이 리셋되어 BKP·RTC 값이 지워지거나, LSE 시작 시간 초과로 `Error_Handler()`에 빠질 수 있다. Generate 뒤 `SystemClock_Config()`에 LSE·RTC 관련 줄이 생겼는지 보고, 생겼다면 RTC 부분을 지우거나 기상 때는 PLL만 다시 켜는 함수를 따로 둔다. 실제 생성 결과는 확인 못함.

## Proteus

`STM32F103R_ArduinoPinmap.pdsprj`는 `09_WatchDog_Sleep/04_Stop_Mode_EXTI_c`의 회로를 가져왔다. Proteus에는 저전력(PWR)·BKP 모델이 없는 것으로 보이므로(프로젝트 CLAUDE.md) Stop 진입·기상과 BKP는 시뮬레이션할 수 없다. 실보드 전용으로 본다.

## 관련 예제

`Examples/09_WatchDog_Sleep/04_Stop_Mode_EXTI_c`·`05_Standby_RTC_Wakeup_c`·`06_BKP_Tamper_c`·`07_IWDG_c`, `Examples/06_Timers_RTC/13_RTC_Calendar_c`, `Examples/04_I2C_Communication/04_I2C_MPU6050_c`.
