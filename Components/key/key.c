#include "key.h"

#define KEY_EVENT_QUEUE_SIZE 8U

static key_state_t ks_state = KS_IDLE;
static uint32_t ks_tick;
static uint8_t ks_last_raw;
static uint8_t ks_pending_val;
static volatile uint8_t ks_inited = 0;

/* 1ms 中断写、主循环读的单生产者单消费者环形队列 */
static volatile uint8_t ks_evt_buf[KEY_EVENT_QUEUE_SIZE];
static volatile uint8_t ks_evt_head = 0;
static volatile uint8_t ks_evt_tail = 0;

/**
 * @brief       按键初始化函数
 * @param       无
 * @retval      无
 */
static void key_hw_init(void)
{
    GPIO_InitTypeDef gpio_init_struct;
    KEY0_GPIO_CLK_ENABLE();                                 /* KEY0时钟使能 */
    KEY1_GPIO_CLK_ENABLE();                                 /* KEY1时钟使能 */

    gpio_init_struct.GPIO_Pin = KEY0_GPIO_PIN;              /* KEY0引脚 */
    gpio_init_struct.GPIO_Mode = GPIO_Mode_IPD;             /* 输入下拉 */
    gpio_init_struct.GPIO_Speed = GPIO_Speed_50MHz;         /* 可调高速 */
    GPIO_Init(KEY0_GPIO_PORT, &gpio_init_struct);           /* KEY0引脚模式设置,下拉输入 */

    gpio_init_struct.GPIO_Pin = KEY1_GPIO_PIN;              /* KEY1引脚 */
    gpio_init_struct.GPIO_Mode = GPIO_Mode_IPD;             /* 输入下拉 */
    gpio_init_struct.GPIO_Speed = GPIO_Speed_50MHz;         /* 可调高速 */
    GPIO_Init(KEY1_GPIO_PORT, &gpio_init_struct);           /* KEY1引脚模式设置,下拉输入 */
}

void key_init(void)
{
    key_hw_init();
    ks_state = KS_IDLE;
    ks_evt_head = 0;
    ks_evt_tail = 0;
    ks_inited = 1;
}

/**
 * @brief   1ms 定时中断入口：持续采样按键并将有效事件锁存入队列
 * @param   now_ms : 当前系统毫秒计数
 * @retval  无
 */
void key_tick_1ms(uint32_t now_ms)
{
    uint8_t key_val;

    if (!ks_inited)
        return;

    key_val = key_scan_noblock(now_ms);
    if (key_val != 0)
    {
        uint8_t next = (uint8_t)((ks_evt_head + 1U) % KEY_EVENT_QUEUE_SIZE);
        if (next != ks_evt_tail)
        {
            ks_evt_buf[ks_evt_head] = key_val;
            ks_evt_head = next;
        }
    }
}

/**
 * @brief   从中断锁存队列中取出一个按键事件（主循环调用）
 * @retval  有效键值（KEY0_PRES / KEY1_PRES），无事件返回 0
 */
uint8_t key_pop_event(void)
{
    uint8_t val;

    if (ks_evt_head == ks_evt_tail)
        return 0;

    val = ks_evt_buf[ks_evt_tail];
    ks_evt_tail = (uint8_t)((ks_evt_tail + 1U) % KEY_EVENT_QUEUE_SIZE);
    return val;
}

/**
 * @brief   非阻塞按键扫描，无任何 delay，需传入系统毫秒时间
 * @param   now_ms : 当前系统运行毫秒数（如 get_ms() 返回值）
 * @retval  返回有效键值（按一次返回一次），无按键返回 0
 */
uint8_t key_scan_noblock(uint32_t now_ms)
{
    uint8_t raw = 0;
    if (KEY0 == Bit_SET)      raw = KEY0_PRES;
    else if (KEY1 == Bit_SET) raw = KEY1_PRES;

    switch (ks_state) {
        case KS_IDLE:
            if (raw) {
                ks_last_raw = raw;
                ks_tick = now_ms;
                ks_state = KS_PRESS_DEBOUNCE;
            }
            break;

        case KS_PRESS_DEBOUNCE:
            if (now_ms - ks_tick >= 20) {   // 20ms 消抖
                if (raw == ks_last_raw) {
                    ks_pending_val = ks_last_raw;
                    ks_state = KS_PRESSED;
                } else {
                    ks_state = KS_IDLE;
                }
            }
            break;

        case KS_PRESSED:
            if (!raw) {
                ks_tick = now_ms;
                ks_state = KS_RELEASE_DEBOUNCE;
            }
            break;

        case KS_RELEASE_DEBOUNCE:
            if (now_ms - ks_tick >= 20) {
                if (!raw) {
                    // 释放稳定，返回锁存的键值
                    uint8_t ret = ks_pending_val;
                    ks_pending_val = 0;
                    ks_state = KS_IDLE;
                    return ret;
                } else {
                    ks_state = KS_PRESSED;
                }
            }
            break;
    }
    return 0;
}

/**
 * @brief       按键扫描函数
 * @note        该函数有响应优先级(同时按下多个按键): WK_UP > KEY1 > KEY0!!
 * @param       mode:0 / 1, 具体含义如下:
 *   @arg       0,  不支持连续按(当按键按下不放时, 只有第一次调用会返回键值,
 *                  必须松开以后, 再次按下才会返回其他键值)
 *   @arg       1,  支持连续按(当按键按下不放时, 每次调用该函数都会返回键值)
 * @retval      键值, 定义如下:
 *              KEY0_PRES, 1, KEY0按下
 *              KEY1_PRES, 2, KEY1按下
 *              WKUP_PRES, 3, WKUP按下
 */
uint8_t key_scan(key_mode mode)
{
    static uint8_t key_up = 1;  /* 按键按松开标志 */
    uint8_t keyval = 0;

    //if(mode) key_up = 1;       /* 支持连按 */
    switch (mode)
    {
    case PRESS_REPEATEDLY_ENAVLE:
        key_up = 1;
        break;
    default:
        break;
    }

    if(key_up && (KEY0 == Bit_SET || KEY1 == Bit_SET ))  /* 按键松开标志为1, 且有任意一个按键按下了 */
    {
        delay_ms(10);           /* 去抖动 */
        key_up = 0;

        if(KEY0 == Bit_SET)  keyval = KEY0_PRES;

        if(KEY1 == Bit_SET)  keyval = KEY1_PRES;

    }
    else if(KEY0 == Bit_RESET && KEY1 == Bit_RESET) /* 没有任何按键按下, 标记按键松开 */
    {
        key_up = 1;
    }

    return keyval;              /* 返回键值 */
}


