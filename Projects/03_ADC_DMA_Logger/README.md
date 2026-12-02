# 03_ADC_DMA_Logger

> 계층: **HAL** (+ CMSIS DWT·PRIMASK) — 검토 완료 (PlatformIO 빌드만 확인, 실보드 확인 못함)

> CubeMX(`ADC_DMA_Logger.ioc`) 생성 코드 기반. 사용자 코드는 `/* USER CODE BEGIN ... */` 영역 안과 CubeMX가 만들지 않는 `app_sched`·`app_cli`·`app_adclog`(.c/.h)에만 있다. `.ioc`는 `Examples/03_ADC/04_ADC_DMA_TimTrigger`에 02 템플릿의 IWDG·B1·USART2 인터럽트를 더하고 TIM3 PSC를 639로 바꿔 직접 편집했으므로 CubeMX에서 열어 한 번 Generate 해 확인할 것.

예제설명: [ADC_DMA_Logger 예제설명.html](ADC_DMA_Logger%20예제설명.html)

A0(PA0)과 A1(PA1)을 정해진 샘플링 주파수 fs로 동시에 측정해 `t_ms,a0,a1` 형식의 CSV 줄로 PC에 보낸다. 샘플 간격은 TIM3가 하드웨어로 정하므로 출력이나 다른 작업이 늦어도 흔들리지 않는다. SerialPlot, Arduino IDE 시리얼 플로터, 터미널 로그 → 엑셀로 바로 볼 수 있는 학습용 텍스트 형식이다. 연구용 이진 프레임과 실시간 분석은 06 템플릿에서 다룬다.

## 02에서 달라진 점

| 항목 | 02 | 03 |
|---|---|---|
| 신호 입력 | 없음 | TIM3 TRGO → ADC1 2채널 스캔 → DMA1 CH1 원형 버퍼(앞·뒤 절반 각 32스캔) |
| 작업 | led, button, cli, report | + `log`(5 ms): 준비된 절반을 복사해 CSV 32줄 출력 |
| 셸 | led, uptime, stat, reset | start, stop, stat, reset / 변수 `fs`, `unit`, `tcol` |
| B1 | 짧게 누름 메시지, 3 s 멈춤 흉내 | 짧게 누름 = 기록 시작/정지 |
| TIM3 | — | PSC 639 → 100 kHz 눈금, ARR = 100000/fs − 1 |

## 구성

| 파일 | 역할 |
|---|---|
| `Core/Src/app_adclog.c`, `Core/Inc/app_adclog.h` | 시작·정지, fs 변경(ARR), HT/TC 콜백(플래그만), `adclog_poll()`(복사 + CSV) |
| `Core/Src/app_cli.c`, `app_sched.c` | 02와 같다 |
| `Core/Src/main.c` | 작업 표, 셸 명령·변수 표, `MX_ADC1_Init`·`MX_TIM3_Init`·`MX_DMA_Init`(CubeMX 생성) |
| `Core/Src/stm32f1xx_it.c` | `DMA1_Channel1_IRQHandler`, `USART2_IRQHandler` |
| `ADC_DMA_Logger.ioc` | ADC1(IN0·IN1, 스캔, T3_TRGO, 55.5 사이클), DMA1 CH1 원형, TIM3(PSC 639, ARR 999, TRGO 업데이트), IWDG, USART2 인터럽트 |

## 명령과 변수

| 명령 | 하는 일 |
|---|---|
| `start` / `stop` | 기록 시작(DMA를 처음부터 다시 걸고 `# fs=...`와 머리글 출력) / 정지 |
| `stat` | fs, 처리한 절반 수, overrun, 최대 처리 시간, 선로 사용률, 작업 통계 |
| `help`, `get`, `set`, `reset` | 02와 같다 |

| 변수 | 범위 | 기본 | 뜻 |
|---|---|---|---|
| `fs` | 2~500 Hz | 100 | 샘플링 주파수. TIM3 ARR = 100000/fs − 1, 실제 fs = 100000/(ARR+1) |
| `unit` | 0~1 | 0 | 0 = ADC 값(0~4095), 1 = mV(VDDA 3.3 V 가정) |
| `tcol` | 0~1 | 1 | 1 = 첫 열에 시각[ms, 0.01 ms 단위] |

## 핵심 학습 내용

- **샘플 간격은 타이머가 정한다**: TIM3 업데이트 → TRGO → ADC 외부 트리거. CPU가 변환을 시작하지 않으므로 지터가 타이머 클럭 수준이다. 소프트웨어 시작(`HAL_ADC_Start` 반복)은 작업 지연만큼 간격이 흔들린다.
- **fs와 ARR**: 카운터 클럭 100 kHz에서 fs = 100000/(ARR+1). 100000이 fs로 나누어떨어지지 않으면 실제 fs가 다르다. 예: `set fs 300` → ARR 332 → 실제 300.30 Hz. 셸이 실제 값을 알려 준다. 16비트 ARR 때문에 최저 fs는 2 Hz이다.
- **절반 버퍼(ping-pong)**: HT 콜백 때 앞 절반, TC 콜백 때 뒤 절반이 준비된다. 콜백은 플래그만 세우고, `log` 작업이 그 절반을 지역 배열에 복사한 뒤 출력한다. 처리 마감은 다음 절반이 차는 시간 32/fs이다(100 Hz에서 320 ms, 500 Hz에서 64 ms). 늦으면 `overrun`이 는다.
- **ADC 변환 시간**: ADC 클럭 10.67 MHz, 채널당 (55.5 + 12.5) 사이클 = 6.4 us, 2채널 스캔 12.75 us. fs 500 Hz의 간격 2 ms보다 훨씬 짧다.
- **텍스트 출력의 대역폭 한계**: 115200 bps는 초당 11520 B이다. CSV 한 줄은 시각 열을 켜면 약 15~21 B(기록 시간이 길수록 시각 자릿수가 는다), 끄면 약 11 B이다. 시각 열을 켜고 fs 500 Hz로 오래 기록하면 선로 사용률이 90 %를 넘어 송신 링이 차고 `log` 작업이 기다리게 된다. 시각 열을 켤 때는 fs 250 Hz 이하를 권한다. `stat`의 `line load`로 확인한다. 이 한계 때문에 06은 이진 프레임을 쓴다.
- **시작할 때 DMA를 다시 건다**: 정지 후 다시 시작하면 `HAL_ADC_Stop_DMA` → `Start_DMA`로 CNDTR을 처음부터 채운다. 그러지 않으면 반쯤 찬 이전 절반이 첫 블록에 섞여 시각이 어긋난다.

## 배선

| 신호 | 핀 | 연결 |
|---|---|---|
| A0 | PA0 (CN8 A0) | 가변저항 가운데 단자, 또는 AD2 W1 등 0~3.3 V 신호 |
| A1 | PA1 (CN8 A1) | 두 번째 신호 |
| GND | CN8 GND | 신호원의 GND |

입력이 비어 있으면 떠 있는 값이 나온다. 3.3 V를 넘는 신호를 직접 넣지 않는다.

## 동작

```
[boot] 03_ADC_DMA_Logger  SYSCLK=64000000 Hz  reset cause: POWER-ON NRST-PIN
A0=PA0, A1=PA1. 'start' or B1 to log CSV, 'stop' to end, 'help' for more.
> start
# fs=100.00 Hz unit=count
t_ms,a0,a1
0.00,2047,1023
10.00,2051,1020
...
```

(수치는 예시이고 실보드에서 확인 못함.) 첫 샘플은 시작 후 1/fs 뒤에 변환되지만, 시각 열은 첫 샘플을 0으로 센다. 기록 중에 친 명령의 에코와 응답은 CSV 줄 사이에 섞인다. 플로터는 숫자가 아닌 줄을 무시하거나 오류로 표시한다.

## ISR vs 콜백

- 진짜 ISR: `SysTick_Handler`, `DMA1_Channel1_IRQHandler`(→ `HAL_DMA_IRQHandler`), `USART2_IRQHandler`.
- HAL 콜백(ISR 문맥): `HAL_ADC_ConvHalfCpltCallback`·`HAL_ADC_ConvCpltCallback`(app_adclog.c, 해당 절반의 준비 플래그만 세움, 이미 서 있으면 `overrun`), UART 콜백 3개(app_cli.c).
- 작업: 복사·서식·출력은 `adclog_poll()`이 main 루프에서 한다.

## 이 템플릿을 복사해 쓰는 법

1. 채널을 늘리려면 CubeMX에서 ADC1 Rank를 추가하고 `ADCLOG_NCH`를 맞춘다. DMA 길이는 `ADCLOG_BUFLEN`이 따라간다.
2. 블록 처리(평균, 필터)를 넣으려면 `adclog_poll()`에서 `blk[]`를 복사한 직후에 넣는다. 처리 시간 + 출력 시간 < 32/fs 이어야 한다.
3. 더 높은 fs나 오래 걸리는 분석이 필요하면 06 템플릿(이진 프레임, 교체형 분석)으로 간다.

## Proteus

`STM32F103R_ArduinoPinmap.pdsprj`는 `04_ADC_DMA_TimTrigger`의 회로를 가져왔다. PA0·PA1은 STM32F103C8(48핀)에도 있다. B1(PC13)도 C8에 있으나 보드 배치가 다를 수 있다. 시뮬레이션 확인 못함.

## 관련 예제

`Examples/03_ADC/04_ADC_DMA_TimTrigger`(같은 신호 경로), `Examples/03_ADC` 개념설명, 02 템플릿(`../02_UART_CLI_Shell`).
