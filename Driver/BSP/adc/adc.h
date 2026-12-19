#ifndef _ADCX_H_
#define _ADCX_H_

#include <stddef.h>
#include "stm32f10x.h"                  // Device header
#include "stm32f10x_dma.h"
#include "delay.h"

/* ────────── ADC1 DMA 采样配置（CH0: PA0/PH4052, CH1: PA1/SH393）────────── */
#define ADC1_DMA_CH_NUM       2       // DMA 扫描通道数
#define ADC1_DMA_SAMPLE_NUM   16      // 每通道环形缓存样本数（兼容 n = 4 ~ 16）

/* ────────── ADC 超时宏（单位：循环次数，每循环 delay_us(10)）────────── */
#define ADC_CALIB_TIMEOUT     10000   // 校准超时（约 100ms）
#define ADC_SAMPLE_TIMEOUT    1000    // 单次采样超时（约 10ms，保留兼容）

/* ────────── 错误码 ────────── */
#define ADC_EOK                0
#define ADC_ERROR              1

uint8_t adcx_init(ADC_TypeDef* ADCx);
uint8_t adcx_get_value(ADC_TypeDef* ADCx, uint8_t ADC_Channel, uint8_t ADC_SampleTime, uint16_t *value);
uint8_t adcx_get_value_filter(ADC_TypeDef* ADCx, uint8_t ADC_Channel, uint8_t ADC_SampleTime, uint8_t n, uint16_t *value);

#endif
