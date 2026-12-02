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
 * 06_SPI_MAX7219  —  [계층: HAL]  MAX7219 로 8자리 7세그먼트 구동 (SPI 단방향 16비트 프레임)
 *
 * 배선 (Proteus 회로 기준)
 *   PA7 (SPI1_MOSI) -> DIN,  PA5 (SPI1_SCK) -> CLK,  PA4 (GPIO) -> CS(LOAD)
 *   세 신호는 74HCT244 (3.3V -> 5V 레벨 변환) 를 거쳐 MAX7219 로 간다. MAX7219 VCC = 5V.
 *   ISET 저항 R1 = 33k (세그먼트 전류 설정),  DOUT 은 사용하지 않는다(캐스케이드 없음).
 *   표시기는 공통 캐소드 8자리 7세그먼트이다(MAX7219 는 공통 캐소드 전용).
 *   주의: PA4(LOAD) = Arduino A2 이므로 이 핀에 가변저항 등 다른 회로를 연결하면 LOAD 신호가 눌려 동작하지 않는다.
 *
 * MAX7219 규칙
 *   16비트 프레임 [레지스터 주소 8비트][데이터 8비트] 를 MSB 먼저 보내고, **CS(LOAD)를 High 로 올리는 순간** 반영된다.
 *   레지스터: 0x01~0x08 = Digit0~7 데이터,  0x09 Decode(0xFF = 8자리 모두 Code B),
 *            0x0A 밝기(0~15),  0x0B Scan limit(7 = 8자리 전부),  0x0C Shutdown(1=동작),  0x0F Display test(1=전체 점등)
 *   Code B 데이터(비트3~0): 0~9 = 숫자, 0x0A = '-', 0x0B = E, 0x0C = H, 0x0D = L, 0x0E = P, 0x0F = 공백. 비트7 = 소수점(DP).
 *   SPI: 모드 0, 최대 약 10MHz. 이 예제는 1MHz(64MHz/64)로도 충분하다.
 *
 * 동작 (일정 시간마다 전환)
 *   1) 전체 점등 테스트 0.5초  2) 12345678 표시  3) 0~9999 카운트업  4) 소수점 1234.5678
 *   5) 문자 "HELP" 와 "--------"  6) 밝기가 숨쉬듯 변화
 *   SEG_DIG0_LEFT 로 Digit0 이 왼쪽 끝/오른쪽 끝 자리 중 어느 쪽에 배선됐는지 맞춘다.
 *
 * 인터럽트를 사용하지 않는다 (블로킹 SPI).
 */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include <stdio.h>
#include <string.h>
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define CS_LOW()   HAL_GPIO_WritePin(MAX_CS_GPIO_Port, MAX_CS_Pin, GPIO_PIN_RESET)
#define CS_HIGH()  HAL_GPIO_WritePin(MAX_CS_GPIO_Port, MAX_CS_Pin, GPIO_PIN_SET)

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
SPI_HandleTypeDef hspi1;
UART_HandleTypeDef huart2;

/* USER CODE BEGIN PV */
/* (프레임버퍼 없음: 7세그는 Code B 디코드로 숫자·문자를 직접 쓴다) */
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_SPI1_Init(void);
static void MX_USART2_UART_Init(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
/* MAX7219 1개(U1)로 8자리 7세그먼트를 구동한다. 회로: PA7/PA4/PA5 -> 74HCT244(3.3V->5V 레벨 변환) -> DIN/LOAD/CLK.
 * 74HCT244 는 입력 문턱이 TTL(약 2V)이라 3.3V 를 받아 5V 로 내보낸다. */

/* Proteus 회로에서 DIG0 이 화면 맨 왼쪽 자리에 연결되어 있다(그림에서 읽음). 반대 배선이면 0 으로 바꾼다. */
#define SEG_DIG0_LEFT  1

/* MAX7219 에 16비트 프레임 [reg][val] 을 보낸다. */
static void seg_write(uint8_t reg, uint8_t val)
{
    uint8_t frame[2] = { reg, val };
    CS_LOW();
    HAL_SPI_Transmit(&hspi1, frame, 2, 10);
    CS_HIGH();                                  /* 이 상승 에지에서 레지스터에 반영 */
}

/* 논리 위치 pos(0 = 오른쪽 끝 자리, 7 = 왼쪽 끝 자리)에 Code B 값 code 를 쓴다. dp=1 이면 소수점 점등(비트7). */
static void seg_put(uint8_t pos, uint8_t code, uint8_t dp)
{
    uint8_t reg = SEG_DIG0_LEFT ? (uint8_t)(8 - pos) : (uint8_t)(pos + 1);   /* 0x01~0x08 = Digit0~7 */
    seg_write(reg, (uint8_t)((code & 0x0F) | (dp ? 0x80 : 0x00)));
}

/* 8자리에 숫자를 표시한다. 선행 0 은 공백(0x0F)으로 지운다. dp_pos >= 0 이면 그 자리에 소수점을 켠다(0 = 오른쪽 끝). */
static void seg_show(uint32_t value, int dp_pos)
{
    for (uint8_t p = 0; p < 8; p++) {
        uint8_t digit = (uint8_t)(value % 10u);
        value /= 10u;
        if (digit == 0 && value == 0 && p > 0 && p > dp_pos) digit = 0x0F;   /* 최상위 이후 빈 자리(소수점 자리까지는 0 유지) */
        seg_put(p, digit, (uint8_t)(p == dp_pos));
    }
}

/* 8글자 문자열을 표시한다(왼쪽 -> 오른쪽). Code B 가 표현하는 문자만 지원: 0-9, '-', 'E', 'H', 'L', 'P', ' '. 그 밖은 공백. */
static void seg_text(const char *s)
{
    for (uint8_t i = 0; i < 8; i++) {
        char c = s[i];
        uint8_t code;
        if (c >= '0' && c <= '9') code = (uint8_t)(c - '0');
        else if (c == '-') code = 0x0A;
        else if (c == 'E') code = 0x0B;
        else if (c == 'H') code = 0x0C;
        else if (c == 'L') code = 0x0D;
        else if (c == 'P') code = 0x0E;
        else               code = 0x0F;                  /* 공백 */
        seg_put((uint8_t)(7 - i), code, 0);
    }
}

static void max_init(void)
{
    seg_write(0x0F, 0x00);                      /* 디스플레이 테스트 끔 */
    seg_write(0x0C, 0x00);                      /* 초기 셧다운 */
    seg_write(0x09, 0xFF);                      /* Decode: Digit0~7 모두 Code B (0~9, -, E, H, L, P, 공백) */
    seg_write(0x0B, 0x07);                      /* Scan limit: 8자리 전부 */
    seg_write(0x0A, 0x04);                      /* 밝기 4/15 */
    seg_text("        ");                       /* 전부 지움 */
    seg_write(0x0C, 0x01);                      /* 동작 시작 */
}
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

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_SPI1_Init();
  MX_USART2_UART_Init();
  /* USER CODE BEGIN 2 */
  max_init();

  /* 1) 디스플레이 테스트: 전 세그먼트 점등 0.5초 (연결 확인) */
  seg_write(0x0F, 0x01);  HAL_Delay(500);  seg_write(0x0F, 0x00);
  seg_show(12345678u, -1);  HAL_Delay(1000);
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
    /* 2) 숫자 카운트업: 0 -> 9999 (자리 수가 늘면 앞자리는 공백으로 지워진다) */
    for (uint32_t n = 0; n <= 9999u; n += 111u) { seg_show(n, -1); HAL_Delay(100); }

    /* 3) 소수점: 1234.5678 (소수점은 Digit 데이터의 비트7 = 1 로 켠다) */
    seg_show(12345678u, 4);  HAL_Delay(1200);

    /* 4) 문자 표시: Code B 의 - E H L P 로 "HELP" (그 밖의 자리는 공백) */
    seg_text("  HELP  ");  HAL_Delay(1200);
    seg_text("--------");  HAL_Delay(600);

    /* 5) 밝기 페이드: 88888888 상태에서 0 -> 15 -> 0 */
    seg_show(88888888u, -1);
    for (int b = 0; b <= 15; b++)  { seg_write(0x0A, (uint8_t)b); HAL_Delay(60); }
    for (int b = 15; b >= 0; b--)  { seg_write(0x0A, (uint8_t)b); HAL_Delay(60); }
    seg_write(0x0A, 0x04);

    HAL_UART_Transmit(&huart2, (uint8_t *)"animation cycle done\r\n", 22, 100);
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
  HAL_GPIO_WritePin(MAX_CS_GPIO_Port, MAX_CS_Pin, GPIO_PIN_SET);

  /*Configure GPIO pin : MAX_CS_Pin */
  GPIO_InitStruct.Pin = MAX_CS_Pin;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_HIGH;
  HAL_GPIO_Init(MAX_CS_GPIO_Port, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/**
  * @brief SPI1 Initialization Function
  * @param None
  * @retval None
  */
static void MX_SPI1_Init(void)
{

  /* USER CODE BEGIN SPI1_Init 0 */

  /* USER CODE END SPI1_Init 0 */

  /* USER CODE BEGIN SPI1_Init 1 */

  /* USER CODE END SPI1_Init 1 */
  /* SPI1 parameter configuration*/
  hspi1.Instance = SPI1;
  hspi1.Init.Mode = SPI_MODE_MASTER;
  hspi1.Init.Direction = SPI_DIRECTION_1LINE;
  hspi1.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi1.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi1.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi1.Init.NSS = SPI_NSS_SOFT;
  hspi1.Init.BaudRatePrescaler = SPI_BAUDRATEPRESCALER_64;
  hspi1.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi1.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi1.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi1.Init.CRCPolynomial = 10;
  if (HAL_SPI_Init(&hspi1) != HAL_OK)
  {
    Error_Handler();
  }
  /* USER CODE BEGIN SPI1_Init 2 */

  /* USER CODE END SPI1_Init 2 */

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

  /* USER CODE END USART2_Init 2 */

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
