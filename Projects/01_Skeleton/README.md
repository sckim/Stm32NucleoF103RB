# 01_Skeleton

> 계층: **HAL** (+ CMSIS DWT) — 검토 완료 (PlatformIO 빌드만 확인, 실보드 확인 못함)

> CubeMX(`Skeleton.ioc`) 생성 코드 기반. 사용자 코드는 `/* USER CODE BEGIN ... */` 영역 안과 CubeMX가 만들지 않는 `app_sched.c/.h`에만 있다. `.ioc`는 `Examples/09_WatchDog_Sleep/07_IWDG_c`를 바탕으로 직접 편집했으므로 CubeMX에서 열어 한 번 Generate 해 확인할 것.

예제설명: [Skeleton 예제설명.html](Skeleton%20예제설명.html)

모든 프로젝트의 출발점이 되는 뼈대이다. printf 출력, 비차단 주기 스케줄러, 독립 워치독, 버튼 디바운스를 갖추고, 새 기능은 "작업 함수 하나 + 작업 표 한 줄"로 붙인다.

## 구성

| 파일 | 역할 |
|---|---|
| `Core/Src/main.c` | 초기화, 리셋 원인 출력, 작업 함수(`task_led`, `task_button`, `task_report`)와 작업 표 `s_tasks[]`, `__io_putchar` |
| `Core/Src/app_sched.c`, `Core/Inc/app_sched.h` | 협조형 주기 스케줄러. `sched_init`, `sched_run`, 통계 한 줄 출력 `sched_print_header`·`sched_print_task` |
| `Skeleton.ioc` | USART2(115200), IWDG(/64, RLR 624), PA5 LD2 출력, PC13 B1 입력 |

## 작업 표

| 작업 | 주기 | 하는 일 |
|---|---|---|
| `led` | 500 ms | LD2(PA5) 토글 |
| `button` | 10 ms | B1(PC13) 3샘플 디바운스. 짧게 누름 → 메시지, 3 s 누름 → 멈춤 흉내 |
| `report` | 20 ms | 5 s마다 가동 시간, 작업별 실행 횟수·지연·최대 실행 시간. 한 호출에 한 줄씩 출력 |

## 핵심 학습 내용

- **비차단 구조**: 작업 안에서 `HAL_Delay()`를 쓰지 않는다. 시각 비교는 `(int32_t)(now - next) >= 0`으로 해서 `HAL_GetTick()` 넘침(약 49.7일)에도 맞게 동작한다.
- **오차 누적 없는 주기**: 다음 시각을 "실행한 시각 + 주기"가 아니라 "예정 시각 + 주기"로 잡는다. 한 주기 이상 밀리면 몰아서 실행하지 않고 다시 맞추며 `late`를 센다.
- **실행 시간 측정**: `DWT->CYCCNT`(64 MHz)로 작업마다 최대 실행 시간[us]을 기록한다. 협조형 스케줄러에서는 가장 긴 작업이 다른 작업의 지연 상한을 정한다. 조건: 작업 한 번의 실행 시간 < 가장 짧은 주기(10 ms).
- **긴 일은 쪼갠다**: printf는 폴링 송신이라 한 줄(48글자)에 약 4.2 ms 걸린다. 통계 전체(약 210글자)를 한 번에 찍으면 약 18 ms가 걸려 `button`(10 ms)이 주기를 놓친다. 그래서 `report`는 20 ms마다 불리면서 5 s가 찼을 때만 한 호출에 한 줄씩 출력하는 상태기계로 만들었다. 작업이 늘어도 한 호출은 한 줄(약 4.2 ms)을 넘지 않는다.
- **워치독 위치**: `HAL_IWDG_Refresh()`는 작업 안이 아니라 main 루프 끝에 둔다. 어느 작업이 멈춰도 루프가 돌지 않으므로 리셋된다. 타임아웃 = (624+1)×64/40 kHz = 1.0 s(공칭, LSI 편차로 0.67~1.33 s).
- **리셋 원인**: 부팅 때 `RCC->CSR`의 IWDGRSTF·PORRSTF·PINRSTF 등을 출력하고 RMVF로 지운다.
- **디바운스**: 10 ms 샘플 3개를 시프트 레지스터에 넣고 000/111일 때만 상태를 확정한다.

## 배선

없음. Nucleo 보드의 LD2(PA5), B1(PC13), ST-Link 가상 COM(USART2, PA2/PA3)만 쓴다. 터미널은 115200 8N1.

## 동작

```
[boot] 01_Skeleton  SYSCLK=64000000 Hz  reset cause: POWER-ON NRST-PIN
tasks: led 500 ms, button 10 ms, report every 5 s (one line per 20 ms). Hold B1 for 3 s to simulate a hang.
[button] short press (180 ms)
...
[report] uptime 10 s
  task         period     runs   late  max[us]
  led           500ms       20      0        3
  button         10ms     1003      0     2700
  report         20ms      501      0     4200
```

(위 수치는 계산으로 만든 예시이고 실보드에서 확인 못함.)
- `button`의 최대 실행 시간은 printf가 있는 회차에 커진다. `[button] short press (180 ms)` 29글자 + `\r\n` = 31글자 × 87 us ≈ 2.7 ms.
- `report`의 최대 실행 시간은 가장 긴 한 줄(46글자 + `\r\n` = 48글자 × 87 us ≈ 4.2 ms)이다. 10 ms보다 짧으므로 `button`의 `late`는 0으로 유지된다.
- 표의 각 줄은 20 ms 간격으로 찍히므로 줄마다 시각이 조금씩 다르다(마지막 줄은 보고 시작 후 약 60 ms).

B1을 3 s 누르고 있으면 약 1 s 뒤 리셋되고 `reset cause: IWDG`가 출력된다.

## ISR vs 콜백

- 진짜 ISR: `SysTick_Handler`(stm32f1xx_it.c) → `HAL_IncTick()`. 1 ms 시간 기준만 올린다.
- HAL 콜백: 쓰지 않는다. 모든 작업은 main 루프(스레드 모드)에서 실행된다.

## 이 템플릿을 복사해 쓰는 법

1. 폴더를 복사하고 이름을 바꾼다. `.ioc` 파일명과 그 안의 `ProjectManager.ProjectName`·`ProjectFileName`도 맞춘다.
2. CubeMX에서 주변장치를 추가하고 Generate 한다. `app_sched.c/.h`와 USER CODE 영역은 유지된다.
3. 기능마다 `task_xxx()`를 만들고 `s_tasks[]`에 한 줄 추가한다. 오래 걸리는 일은 `task_report`처럼 상태기계로 쪼갠다(04 템플릿 참고).
4. `report` 출력에서 `late`가 늘거나 `max[us]`가 주기보다 크면 작업을 더 쪼갠다.

## Proteus

`STM32F103R_ArduinoPinmap.pdsprj`는 `07_IWDG_c`의 회로를 그대로 가져왔다. Proteus는 STM32F103C8(48핀)을 쓰므로 B1(PC13)은 C8에도 있으나 보드 배치가 다를 수 있다. 시뮬레이션 확인 못함.

## 관련 예제

`Examples/02_USART/01_USART_printf`(printf), `Examples/08_Clock_System/05_SysTick_Reg_c`·`10_DWT_Profiling_Reg_c`·`11_NonBlocking_StateMachine_c`, `Examples/09_WatchDog_Sleep/07_IWDG_c`.
