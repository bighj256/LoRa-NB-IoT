#include "jw01.h"

/**
 * @brief  JW01 传感器初始化与首帧握手自检
 * @retval JW01_EOK         成功
 *         JW01_ERR_TIMEOUT 超时未收到有效帧
 */
uint8_t jw01_init(void)
{
    uint16_t dummy_ppm;

    /* 1. 初始化串口波特率 (9600 8N1) 并清空后台缓存 */
    jw01_uart_init(9600);

    /* 2. 最长等待 5 秒获取首帧有效数据完成自检握手（收到即刻返回） */
    uint32_t retry = 50;
    while (retry > 0)
    {
        if (jw01_measure(&dummy_ppm) == JW01_EOK)
        {
            return JW01_EOK;
        }
        delay_ms(100);
        retry--;
    }

    return JW01_ERR_TIMEOUT;
}

/**
 * @brief  非阻塞读取后台中断缓存的最新二氧化碳浓度
 * @param  ppm: 输出浓度值 (ppm)
 * @retval JW01_EOK         成功
 *         JW01_ERR_INVALID 空指针
 *         JW01_ERR_TIMEOUT 尚未收到有效帧或超过 JW01_DATA_TIMEOUT_MS 未更新
 */
uint8_t jw01_measure(uint16_t *ppm)
{
    uint16_t latest_ppm;
    uint32_t latest_tick;

    if (ppm == NULL)
    {
        return JW01_ERR_INVALID;
    }

    if (!jw01_uart_get_latest_ppm(&latest_ppm, &latest_tick))
    {
        return JW01_ERR_TIMEOUT;
    }

    /* 超过 3 秒未收到新有效帧则判定传感器掉线/超时 */
    if ((get_ms() - latest_tick) > JW01_DATA_TIMEOUT_MS)
    {
        return JW01_ERR_TIMEOUT;
    }

    *ppm = latest_ppm;
    return JW01_EOK;
}
