# 02_UART_CLI_Shell

> 계층: **HAL** (+ CMSIS DWT·PRIMASK) — 검토 완료 (PlatformIO 빌드만 확인, 실보드 확인 못함)

> CubeMX(`UART_CLI_Shell.ioc`) 생성 코드 기반. 사용자 코드는 `/* USER CODE BEGIN ... */` 영역 안과 CubeMX가 만들지 않는 `app_sched.c/.h`·`app_cli.c/.h`에만 있다. `.ioc`는 01 템플릿에 USART2 인터럽트(`NVIC.USART2_IRQn`, 우선순위 1)를 더해 직접 편집했으므로 CubeMX에서 열어 한 번 Generate 해 확인할 것.

예제설명: [UART_CLI_Shell 예제설명.html](UART_CLI_Shell%20예제설명.html)

01 뼈대에 UART 명령줄 셸을 얹었다. PC 터미널에서 명령을 입력해 상태를 보고, `set`으로 실행 중 설정(LED 주기, 자동 보고 간격)을 바꾼다. 송신과 수신을 모두 인터럽트 + 링 버퍼로 바꿔 printf가 CPU를 붙잡지 않는다.

## 01에서 달라진 점

| 항목 | 01 | 02 |
|---|---|---|
| printf 송신 | 폴링, 글자당 약 87 us 차단 | 송신 링(1 KB)에 넣고 즉시 반환, TXE/TC 인터럽트가 전송 |
| 수신 | 없음 | 1바이트 `HAL_UART_Receive_IT` + 수신 링(256 B) |
| 기능 추가 | 작업 표 | 작업 표 + 명령 표 `s_cmds[]` + 변수 표 `s_vars[]` |
| report | 5 s마다 자동 | `stat` 명령 때, 또는 `set report <s>`로 자동 |
| 스케줄러 | 고정 주기 | `sched_set_period()`로 실행 중 주기 변경 |

## 구성

| 파일 | 역할 |
|---|---|
| `Core/Src/main.c` | 작업(`task_led`, `task_button`, `task_report`), 작업 표, 명령 핸들러(`cmd_led`, `cmd_uptime`, `cmd_stat`, `cmd_reset`)와 명령 표, 변수 표, `__io_putchar` |
| `Core/Src/app_cli.c`, `Core/Inc/app_cli.h` | 수신·송신 링 버퍼, HAL UART 콜백 3개, 줄 편집기, 파서, 내장 명령 `help`·`get`·`set` |
| `Core/Src/app_sched.c`, `Core/Inc/app_sched.h` | 01의 스케줄러 + `sched_find()`, `sched_set_period()` |
| `Core/Src/stm32f1xx_it.c` | `USART2_IRQHandler` (CubeMX 생성) |
| `UART_CLI_Shell.ioc` | 01 설정 + USART2 global interrupt 우선순위 1 |

## 명령

터미널 115200 8N1. Enter는 CR, LF, CR+LF 모두 된다. Backspace로 지우고 Ctrl-C로 줄을 버린다. 화살표 키(ESC 시퀀스)는 무시한다.

| 명령 | 하는 일 |
|---|---|
| `help` | 명령과 변수 목록 |
| `get [name]` | 변수 값과 범위. 이름을 빼면 전체 |
| `set <name> <value>` | 범위를 검사한 뒤 값을 바꾼다. `0x` 접두어면 16진 |
| `led on\|off\|blink` | LD2 고정 켜기·끄기, 또는 깜빡임으로 복귀 |
| `uptime` | 부팅 후 시간 |
| `stat` | UART 통계 한 줄 + 작업 통계 표 |
| `reset` | 송신 링을 비운 뒤 소프트웨어 리셋 |

| 변수 | 범위 | 기본 | 바뀌면 |
|---|---|---|---|
| `blink` | 50~5000 ms | 500 | `led` 작업 주기 변경 (`sched_set_period`) |
| `report` | 0~3600 s | 0 (끔) | 자동 보고 간격, 기준 시각 초기화 |
| `verbose` | 0~1 | 1 | 버튼 메시지 출력 여부 |

## 작업 표

| 작업 | 주기 | 하는 일 |
|---|---|---|
| `led` | `blink` ms | LD2(PA5) 토글 |
| `button` | 10 ms | B1(PC13) 3샘플 디바운스. 3 s 누름 → 멈춤 흉내(워치독 리셋) |
| `cli` | 5 ms | 수신 링에서 최대 64글자를 꺼내 줄 편집, Enter에서 명령 실행 |
| `report` | 20 ms | `stat` 요청이나 자동 보고 시각에 작업 통계를 한 줄씩 출력 |

## 핵심 학습 내용

- **송신 링 + `Transmit_IT` 연쇄**: `cli_putc()`는 링에 넣기만 한다. 송신 중이 아니면 `tx_kick()`이 꼬리부터 연속 구간을 `HAL_UART_Transmit_IT()`로 넘기고, 구간이 끝나면 `HAL_UART_TxCpltCallback()`이 꼬리를 옮기고 다음 구간을 시작한다. 링이 감긴 경우 버퍼 끝까지 한 번, 앞부분을 한 번 더 보낸다.
- **콜백 안에서 다음 전송을 시작해도 되는 근거**: 이 프로젝트가 빌드되는 STM32Cube F1 HAL(PlatformIO `framework-stm32cubef1` 1.8.6)의 `UART_EndTransmit_IT()`는 `gState = READY`로 바꾼 **뒤** `HAL_UART_TxCpltCallback()`을 부른다. 또 `HAL_UART_Transmit_IT()`·`Receive_IT()`는 `__HAL_LOCK`을 쓰지 않는다. 다른 HAL 버전으로 옮기면 이 두 가지를 다시 확인한다.
- **임계 구역은 하나뿐**: 링의 머리와 꼬리는 각각 한쪽만 쓰므로 잠금이 필요 없다. "송신 중인가 확인 → 전송 시작"만 main과 ISR이 함께 하므로 `tx_kick()` 안에서 PRIMASK로 묶는다.
- **링이 가득 차면**: 스레드 모드에서는 빈자리가 날 때까지 기다리고 `tx_wait`를 센다. ISR 안이나 인터럽트가 막힌 상태에서는 기다려도 비워지지 않으므로 버리고 `tx_drop`을 센다. 최악의 대기는 1023 B × 86.8 us ≈ 89 ms로, IWDG 최단 타임아웃 0.67 s보다 짧다.
- **수신 링 여유**: 115200 bps는 약 11.5 B/ms이다. 256 B 링은 약 22 ms 분량이다. 어떤 작업이 22 ms 넘게 루프를 붙잡은 채로 PC가 긴 줄을 보내면 `rx_drop`이 는다.
- **report의 실행 시간**: printf가 링에 넣기만 하므로 report 한 줄의 실행 시간은 01의 약 4200 us에서 서식 처리 시간만 남아 수십 us 수준으로 줄어든다(추정, 실보드 확인 못함). `stat`의 `max[us]`로 확인한다.
- **stdout 버퍼 끄기**: newlib의 stdout은 줄 단위 버퍼라 줄바꿈 없는 `> ` 프롬프트가 나가지 않는다. 첫 printf보다 먼저 `setvbuf(stdout, NULL, _IONBF, 0)`을 부른다.
- **리셋 전 비우기**: `reset`과 3 s 누름은 `cli_flush()`로 송신 링이 비고 마지막 바이트가 나갈 때까지 기다린 뒤 리셋하거나 멈춘다.

## 배선

없음. ST-Link 가상 COM(USART2, PA2/PA3), LD2(PA5), B1(PC13)만 쓴다.

## 동작

```
[boot] 02_UART_CLI_Shell  SYSCLK=64000000 Hz  reset cause: POWER-ON NRST-PIN
type 'help'. Hold B1 for 3 s to simulate a hang.
> set blink 100
  blink    = 100  [50..5000]  LED toggle period [ms]
> set blink 9
error: blink must be 50..5000
> stat
  uart rx 32 B (drop 0, err 0)  tx 412 B (wait 0, drop 0, peak 110/1024 B)
> [report] uptime 21 s
  task         period     runs   late  max[us]
  led           100ms      ...
```

(위 출력의 수치는 예시이고 실보드에서 확인 못함.) 작업 통계 표는 `report` 작업이 20 ms마다 한 줄씩 찍으므로 프롬프트 뒤에 이어서 나온다.

## ISR vs 콜백

- 진짜 ISR: `SysTick_Handler`(1 ms 시간 기준), `USART2_IRQHandler`(stm32f1xx_it.c) → `HAL_UART_IRQHandler()`.
- HAL 콜백(ISR 문맥, app_cli.c): `HAL_UART_RxCpltCallback`(수신 링에 넣고 재무장), `HAL_UART_TxCpltCallback`(꼬리 전진, 다음 구간 시작), `HAL_UART_ErrorCallback`(오류 수 세고, ORE로 수신이 멈췄으면 재무장).
- 명령 핸들러와 작업: main 루프(스레드 모드). printf를 써도 된다.

## 이 템플릿을 복사해 쓰는 법

1. 폴더를 복사하고 `.ioc` 이름과 그 안의 `ProjectManager.ProjectName`·`ProjectFileName`을 맞춘다.
2. 명령 추가: `static void cmd_xxx(int argc, char **argv)`를 쓰고 `s_cmds[]`에 한 줄 넣는다.
3. 설정값 추가: `uint32_t` 변수를 만들고 `s_vars[]`에 이름·범위·변경 함수를 한 줄 넣는다. `get`·`set`이 바로 다룬다.
4. 핸들러는 짧게 끝낸다. 출력이 1 KB를 넘을 만큼 길면 `task_report`처럼 여러 호출로 나눈다.
5. 다른 UART를 추가하면 app_cli.c의 콜백 세 개 맨 앞 `huart` 검사에 분기를 더한다.

## Proteus

`STM32F103R_ArduinoPinmap.pdsprj`는 `Examples/02_USART/05_UART_CLI_c`의 회로를 가져왔다. Proteus는 STM32F103C8(48핀)을 쓰므로 B1(PC13)은 있으나 보드 배치가 다를 수 있다. 시뮬레이션 확인 못함.

## 관련 예제

`Examples/02_USART/02_USART_Interrupt`·`03_USART_RingBuffer`·`05_UART_CLI_c`, `Examples/08_Clock_System/10_DWT_Profiling_Reg_c`. 01 템플릿(`../01_Skeleton`)을 먼저 본다.
