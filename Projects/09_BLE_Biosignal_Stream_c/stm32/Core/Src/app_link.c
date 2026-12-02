/**
 * app_link.c  —  [계층: HAL (UART 인터럽트 API) + CMSIS(PRIMASK, IPSR)]  USART1 Feather 링크 구현
 *
 * 구조는 02의 app_cli.c 송수신부와 같다.
 *   송신: link_putc() -> 송신 링 -> tx_kick()이 연속 구간을 HAL_UART_Transmit_IT(huart1) -> TxCplt에서 다음 구간
 *   수신: HAL_UART_Receive_IT(1바이트) -> RxCplt에서 수신 링 -> link_poll()이 줄로 모아 cli_exec_line()
 *
 * ISR vs 콜백
 *   USART1_IRQHandler (stm32f1xx_it.c, 진짜 ISR) -> HAL_UART_IRQHandler -> HAL_UART_*Callback (app_cli.c)
 *   -> huart1이면 link_uart_rx_cplt / link_uart_tx_cplt / link_uart_error (이 파일, ISR 문맥).
 *   HAL 콜백은 모든 UART가 공유하는 함수 하나뿐이라 app_cli.c에 두고, 거기서 UART별로 나눈다.
 */
#include "app_link.h"
#include "app_cli.h"
#include "main.h"

#define TXM (LINK_TX_SIZE - 1U)
#define RXM (LINK_RX_SIZE - 1U)

static UART_HandleTypeDef *s_h;
static uint8_t            s_tx[LINK_TX_SIZE];
static volatile uint32_t  s_txh, s_txt, s_inflight;
static volatile uint8_t   s_busy;
static uint8_t            s_rx[LINK_RX_SIZE];
static volatile uint32_t  s_rxh, s_rxt;
static uint8_t            s_rxb;
static char               s_line[LINK_LINE_MAX];
static uint32_t           s_len;
static volatile link_stats_t s_st;

static void tx_kick(void)
{
    uint32_t pm = __get_PRIMASK();
    __disable_irq();                                   /* "송신 중인가 -> 시작"을 묶는다 (02와 같다) */
    if (!s_busy && s_txh != s_txt)
    {
        uint32_t t = s_txt, h = s_txh;
        uint32_t n = (h > t) ? (h - t) : (LINK_TX_SIZE - t);
        s_inflight = n;
        s_busy = 1;
        if (HAL_UART_Transmit_IT(s_h, &s_tx[t], (uint16_t)n) != HAL_OK) s_busy = 0;
    }
    __set_PRIMASK(pm);
}

void link_putc(char c)
{
    if (!s_h) return;
    uint32_t next = (s_txh + 1U) & TXM;
    if (next == s_txt)
    {
        if (__get_IPSR() != 0U || __get_PRIMASK() != 0U) { s_st.tx_drop++; return; }
        s_st.tx_wait++;
        tx_kick();
        while (next == s_txt) { }                      /* 최대 약 178 ms (IWDG 최단 0.67 s보다 짧다) */
    }
    s_tx[s_txh] = (uint8_t)c;
    s_txh = next;
    if (!s_busy) tx_kick();
}

/* [콜백 연장] app_cli.c의 HAL_UART_TxCpltCallback이 huart1일 때 부른다 (ISR 문맥) */
void link_uart_tx_cplt(UART_HandleTypeDef *huart)
{
    if (huart != s_h) return;
    s_txt = (s_txt + s_inflight) & TXM;
    s_st.tx_bytes += s_inflight;
    s_busy = 0;
    tx_kick();
}

/* [콜백 연장] 1바이트 수신 (ISR 문맥) */
void link_uart_rx_cplt(UART_HandleTypeDef *huart)
{
    if (huart != s_h) return;
    uint32_t next = (s_rxh + 1U) & RXM;
    if (next != s_rxt) { s_rx[s_rxh] = s_rxb; s_rxh = next; } else s_st.rx_drop++;
    s_st.rx_bytes++;
    HAL_UART_Receive_IT(huart, &s_rxb, 1);
}

/* [콜백 연장] 수신 오류. ORE면 HAL이 수신을 멈추므로 다시 건다 (02와 같다) */
void link_uart_error(UART_HandleTypeDef *huart)
{
    if (huart != s_h) return;
    s_st.rx_err++;
    if (huart->RxState == HAL_UART_STATE_READY) HAL_UART_Receive_IT(huart, &s_rxb, 1);
}

void link_init(UART_HandleTypeDef *huart)
{
    s_h = huart;
    HAL_UART_Receive_IT(huart, &s_rxb, 1);             /* USART1->CR1.RXNEIE = 1 */
}

/* 작업 함수 (main 문맥). 명령 한 줄을 받으면 셸과 같은 파서로 실행한다 */
void link_poll(void)
{
    for (uint32_t k = 0; k < 32U && s_rxt != s_rxh; k++)
    {
        uint8_t c = s_rx[s_rxt];
        s_rxt = (s_rxt + 1U) & RXM;
        if (c == '\r' || c == '\n')
        {
            if (s_len) { s_line[s_len] = '\0'; s_st.lines++; cli_exec_line(s_line); s_len = 0; }
        }
        else if (c >= 0x20 && c < 0x7F && s_len < LINK_LINE_MAX - 1U) s_line[s_len++] = (char)c;
    }
}

uint8_t link_ble_connected(void)
{
    return HAL_GPIO_ReadPin(BLE_CONN_D9_GPIO_Port, BLE_CONN_D9_Pin) == GPIO_PIN_SET;   /* GPIOC->IDR bit7 */
}

void link_reset_feather(void)
{
    HAL_GPIO_WritePin(FTH_NRST_GPIO_Port, FTH_NRST_Pin, GPIO_PIN_RESET);   /* GPIOD->BRR bit2: 오픈 드레인 Low */
    HAL_Delay(10);                                                         /* 짧은 정지라 작업 지연은 무시할 만하다 */
    HAL_GPIO_WritePin(FTH_NRST_GPIO_Port, FTH_NRST_Pin, GPIO_PIN_SET);     /* GPIOD->BSRR bit2: High-Z */
}

const link_stats_t *link_get_stats(void) { return (const link_stats_t *)&s_st; }
