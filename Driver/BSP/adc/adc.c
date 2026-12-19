#include "adc.h"

/* DMA1_Channel1 循环写入缓冲区：[样本序号 0~15][通道列 0:CH0(PA0), 1:CH1(PA1)] */
static volatile uint16_t g_adc1_dma_buf[ADC1_DMA_SAMPLE_NUM][ADC1_DMA_CH_NUM];
static uint8_t g_adc1_inited = 0;

/**
 * @brief  将 ADC 通道号映射为 DMA 缓冲区列索引
 * @param  ADC_Channel : ADC 通道号（支持 ADC_Channel_0 / ADC_Channel_1）
 * @retval >=0         : 对应缓冲区列号
 * @retval -1          : 不支持的通道
 */
static int8_t adc1_channel_to_col(uint8_t ADC_Channel)
{
    if (ADC_Channel == ADC_Channel_0) return 0; /* PA0: PH4052 */
    if (ADC_Channel == ADC_Channel_1) return 1; /* PA1: SH393  */
    return -1;
}

/**
 * @brief  初始化 ADC1 + DMA1_Channel1 双通道连续扫描模式（带校准超时保护）
 * @param  ADCx       : ADC 外设（当前 DMA 方案固定支持 ADC1）
 * @retval ADC_EOK    : 初始化成功
 * @retval ADC_ERROR  : 参数错误或校准超时
 */
uint8_t adcx_init(ADC_TypeDef* ADCx)
{
    ADC_InitTypeDef adc;
    DMA_InitTypeDef dma;
    uint32_t timeout;

    /* 1. 参数检查（STM32F103C8T6 仅 ADC1 连接至 DMA1_Channel1） */
    if (ADCx != ADC1) return ADC_ERROR;

    /* 若已完成初始化，等待至少 1 轮 DMA 刷新以覆盖新配置为 AIN 的引脚后直接返回 */
    if (g_adc1_inited)
    {
        delay_ms(1);
        return ADC_EOK;
    }

    /* 2. 使能 DMA1 与 ADC1 时钟，配置 ADC 时钟分频（72MHz / 6 = 12MHz） */
    RCC_AHBPeriphClockCmd(RCC_AHBPeriph_DMA1, ENABLE);
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_ADC1, ENABLE);
    RCC_ADCCLKConfig(RCC_PCLK2_Div6);

    /* 3. 配置 DMA1_Channel1：外设 ADC1->DR -> 内存 g_adc1_dma_buf 循环搬运 */
    DMA_DeInit(DMA1_Channel1);
    dma.DMA_PeripheralBaseAddr = (uint32_t)&(ADC1->DR);
    dma.DMA_MemoryBaseAddr     = (uint32_t)g_adc1_dma_buf;
    dma.DMA_DIR                = DMA_DIR_PeripheralSRC;
    dma.DMA_BufferSize         = (uint32_t)(ADC1_DMA_SAMPLE_NUM * ADC1_DMA_CH_NUM);
    dma.DMA_PeripheralInc      = DMA_PeripheralInc_Disable;
    dma.DMA_MemoryInc          = DMA_MemoryInc_Enable;
    dma.DMA_PeripheralDataSize = DMA_PeripheralDataSize_HalfWord;
    dma.DMA_MemoryDataSize     = DMA_MemoryDataSize_HalfWord;
    dma.DMA_Mode               = DMA_Mode_Circular;
    dma.DMA_Priority           = DMA_Priority_Medium;
    dma.DMA_M2M                = DMA_M2M_Disable;
    DMA_Init(DMA1_Channel1, &dma);
    DMA_Cmd(DMA1_Channel1, ENABLE);

    /* 4. 配置 ADC1：独立模式 + 双通道扫描 + 连续转换 */
    ADC_DeInit(ADC1);
    adc.ADC_Mode               = ADC_Mode_Independent;
    adc.ADC_DataAlign          = ADC_DataAlign_Right;
    adc.ADC_ExternalTrigConv   = ADC_ExternalTrigConv_None;
    adc.ADC_ContinuousConvMode = ENABLE;
    adc.ADC_ScanConvMode       = ENABLE;
    adc.ADC_NbrOfChannel       = ADC1_DMA_CH_NUM;
    ADC_Init(ADC1, &adc);

    /* 5. 配置规则通道扫描顺序（Rank 与缓冲区列号一致，采样周期 239.5） */
    ADC_RegularChannelConfig(ADC1, ADC_Channel_0, 1, ADC_SampleTime_239Cycles5);
    ADC_RegularChannelConfig(ADC1, ADC_Channel_1, 2, ADC_SampleTime_239Cycles5);

    /* 6. 使能 ADC1 DMA 请求与 ADC1 外设，并执行上电校准 */
    ADC_DMACmd(ADC1, ENABLE);
    ADC_Cmd(ADC1, ENABLE);
    delay_us(20);   /* 等待 ADC 内部稳定 */

    /* ADC 复位校准 */
    ADC_ResetCalibration(ADC1);
    timeout = ADC_CALIB_TIMEOUT;
    while (ADC_GetResetCalibrationStatus(ADC1) == SET)
    {
        if (--timeout == 0) return ADC_ERROR;
        delay_us(10);
    }

    /* ADC 开始校准 */
    ADC_StartCalibration(ADC1);
    timeout = ADC_CALIB_TIMEOUT;
    while (ADC_GetCalibrationStatus(ADC1) == SET)
    {
        if (--timeout == 0) return ADC_ERROR;
        delay_us(10);
    }

    /* 7. 软件触发一次，此后硬件持续自动扫描并由 DMA 循环更新缓冲区 */
    ADC_SoftwareStartConvCmd(ADC1, ENABLE);
    delay_ms(1);    /* 16 轮双通道采样约 672us，等待首轮缓冲区填满 */

    g_adc1_inited = 1;
    return ADC_EOK;
}

/**
 * @brief  从 ADC1 DMA 缓冲区直接读取单次样本（非阻塞）
 * @param  ADCx           ADC 外设（固定 ADC1）
 * @param  ADC_Channel    通道号（ADC_Channel_0 / ADC_Channel_1）
 * @param  ADC_SampleTime 采样周期（初始化时已统一配置为 239.5，保留参数兼容）
 * @param  value          出参，存放 12 位转换结果
 * @retval ADC_EOK        成功
 * @retval ADC_ERROR      参数错误或未初始化
 */
uint8_t adcx_get_value(ADC_TypeDef* ADCx, uint8_t ADC_Channel, uint8_t ADC_SampleTime, uint16_t *value)
{
    int8_t col = adc1_channel_to_col(ADC_Channel);
    (void)ADC_SampleTime;

    if (ADCx != ADC1 || value == NULL || !g_adc1_inited || col < 0)
        return ADC_ERROR;

    *value = g_adc1_dma_buf[0][col];
    return ADC_EOK;
}

/**
 * @brief  从 ADC1 DMA 环形缓冲区读取 n 个样本并执行去极值平均滤波（非阻塞）
 * @note   滤波逻辑会自动剔除排序后的一个最大值和一个最小值，再对剩余的 (n-2) 个样本取平均
 * @param  ADCx           ADC 外设（固定 ADC1）
 * @param  ADC_Channel    通道号（ADC_Channel_0 / ADC_Channel_1）
 * @param  ADC_SampleTime 采样周期（初始化时已统一配置为 239.5，保留参数兼容）
 * @param  n              采样次数，有效范围为 4 ~ 16 次
 * @param  value          出参，存放 12 位滤波后的转换结果
 * @retval ADC_EOK        成功
 * @retval ADC_ERROR      参数越界、未初始化或空指针
 */
uint8_t adcx_get_value_filter(ADC_TypeDef* ADCx, uint8_t ADC_Channel, uint8_t ADC_SampleTime, uint8_t n, uint16_t *value)
{
    uint16_t buf[ADC1_DMA_SAMPLE_NUM];
    uint16_t tmp;
    uint8_t  round, cmp;
    int8_t   col = adc1_channel_to_col(ADC_Channel);
    (void)ADC_SampleTime;

    if (ADCx != ADC1 || value == NULL || !g_adc1_inited || col < 0)
        return ADC_ERROR;
    if (n > ADC1_DMA_SAMPLE_NUM || n < 4)
        return ADC_ERROR;

    /* 从 DMA 缓冲区抓取对应通道的 n 个最新样本 */
    for (round = 0; round < n; round++)
    {
        buf[round] = g_adc1_dma_buf[round][col];
    }

    /* 排序 */
    for (round = 0; round < n - 1; round++)
    {
        for (cmp = round + 1; cmp < n; cmp++)
        {
            if (buf[round] > buf[cmp])
            {
                tmp        = buf[round];
                buf[round] = buf[cmp];
                buf[cmp]   = tmp;
            }
        }
    }

    /* 去掉一个最大值与一个最小值，中间 n-2 个样本取平均 */
    uint32_t sum = 0;
    for (round = 1; round < n - 1; round++)
    {
        sum += buf[round];
    }
    *value = (uint16_t)(sum / (n - 2));

    return ADC_EOK;
}
