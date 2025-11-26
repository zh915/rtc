#ifndef __AUDIO_HARDWARE_H__
#define __AUDIO_HARDWARE_H__

#include "es8388.h"
#include "myi2s.h"
#include "myiic.h"

/* 音频硬件初始化 */
esp_err_t audio_hardware_init(void);

/* 音频硬件反初始化 */
esp_err_t audio_hardware_deinit(void);

#endif /* __AUDIO_HARDWARE_H__ */