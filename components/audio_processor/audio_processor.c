/* 音频处理器示例代码

   本示例代码属于公共领域（或根据您的选择，采用CC0许可）。

   在法律要求或书面协议另有规定的情况下，本软件按"原样"分发，
   不提供任何明示或暗示的担保或条件。
*/
 
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "sdkconfig.h"

#include "audio_recorder.h"
#include "recorder_sr.h"
#include "recorder_encoder.h"
#include "audio_element.h"
#include "raw_stream.h"
#include "filter_resample.h"
#include "audio_mem.h"
#include "audio_thread.h"
#include "board.h"
#include "es7210.h"
#include "es8388.h"
// 根据配置选择对应的编解码器头文件
#if defined (CONFIG_AUDIO_SUPPORT_OPUS_DECODER)
#include "raw_opus_encoder.h"
#include "raw_opus_decoder.h"
#elif defined (CONFIG_AUDIO_SUPPORT_AAC_DECODER)
#include "aac_encoder.h"
#include "aac_decoder.h"
#elif defined (CONFIG_AUDIO_SUPPORT_G711A_DECODER)
#include "g711_encoder.h"
#include "g711_decoder.h"
#endif
#include "audio_stream.h"
#include "audio_processor.h"

static const char *TAG = "AUDIO_PROCESSOR";  // 日志标签

// 根据不同开发板配置录音设备
#if (defined CONFIG_ESP32_S3_KORVO2_V3_BOARD || defined CONFIG_ESP32_S3_BOX_3_BOARD)
#define USE_ES7210_AS_RECORD_DEVICE   (1)  // 使用ES7210作为录音设备
#define USE_ES8311_AS_RECORD_DEVICE   (0)  // 不使用ES8311作为录音设备
#elif defined CONFIG_ESP32_S3_KORVO2L_V1_BOARD
#define USE_ES7210_AS_RECORD_DEVICE   (0)  // 不使用ES7210作为录音设备
#define USE_ES8311_AS_RECORD_DEVICE   (1)  // 使用ES8311作为录音设备
#else
#warning "Please according your board to config"  // 警告：请根据您的开发板进行配置
#define USE_ES7210_AS_RECORD_DEVICE   (0)  // 默认不使用ES7210
#define USE_ES8311_AS_RECORD_DEVICE   (0)  // 默认不使用ES8311
#define USE_ES8388_AS_RECORD_DEVICE   (1)  // 使用ES8388作为录音设备
#endif

// AEC（声学回声消除）调试相关定义
// #if CONFIG_ENABLE_  RECORDER_DEBUG
// #include <stdio.h>
// #include <errno.h>
// #include "esp_timer.h"

// static bool    record_flag = true;       // 录音标志
// static FILE   *sfp         = NULL;       // 文件指针
// static int64_t start_tm    = 0;          // 开始时间
// #define AEC_DEBUDG_FILE_NAME "/sdcard/rec.pcm"  // AEC调试文件路径
// #define AEC_RECORD_TIME       (30)  // 录音时长（秒）
// #endif  // ENABLE_AEC_DEBUG

// 安全释放音频管道资源的宏定义
#define audio_pipe_safe_free(x, fn) do { \
    if (x) {                             \
        fn(x);                           \
        x = NULL;                        \
    }                                    \
} while (0)

// 录音管道结构体
struct recorder_pipeline_t {
    audio_pipeline_handle_t audio_pipeline;      // 音频管道句柄
    audio_element_handle_t  i2s_stream_reader;   // I2S流读取器
    audio_element_handle_t  audio_encoder;       // 音频编码器
    audio_element_handle_t  raw_reader;          // 原始流读取器
    audio_rec_handle_t      recorder_engine;     // 录音引擎句柄
    void                    *recorder_encoder;   // 录音编码器
    pipe_player_state_e     record_state;        // 录音状态
};

// 播放管道结构体
struct player_pipeline_t {
    audio_pipeline_handle_t audio_pipeline;      // 音频管道句柄
    audio_element_handle_t  raw_writer;          // 原始流写入器
    audio_element_handle_t  audio_decoder;       // 音频解码器
    audio_element_handle_t  i2s_stream_writer;   // I2S流写入器
    audio_element_handle_t  player_rsp;          // 播放器响应器
    pipe_player_state_e     player_state;        // 播放状态
};

// 音频播放器结构体
typedef struct {
    audio_pipeline_handle_t    pipeline;             // 音频管道句柄
    audio_element_handle_t     spiffs_stream;        // SPIFFS文件流
    audio_element_handle_t     audio_decoder;        // 音频解码器（仅支持WAV格式：16kHz，16位，立体声）
    audio_element_handle_t     i2s_stream_writer;    // I2S流写入器
    audio_event_iface_handle_t evt;                 // 事件接口句柄
    pipe_player_state_e        player_state;         // 播放器状态
    bool                       running;              // 运行标志
    tone_play_callback_t       tone_cb;              // 音调播放回调函数
} audio_player_t;

// 全局变量声明
static audio_player_t             *s_audio_player      = NULL;       // 音频播放器实例
static struct recorder_pipeline_t *s_recorder_pipeline = NULL;       // 录音管道实例
static struct player_pipeline_t   *s_player_pipeline   = NULL;       // 播放管道实例

// AEC调试数据写入函数
#if CONFIG_ENABLE_RECORDER_DEBUG
void aec_debug_data_write(char *data, int len)
{
    if (record_flag) {  // 如果录音标志为真
        if (sfp == NULL) {  // 如果文件未打开
            sfp = fopen(AEC_DEBUDG_FILE_NAME, "wb+");  // 打开文件
            if (sfp == NULL) {  // 打开失败
                ESP_LOGI(TAG, "Cannot open file, reason: %s\n", strerror(errno));
                return;
            }
        }
        fwrite(data, 1, len, sfp);  // 写入数据

        // 如果超过录音时长，停止录音并关闭文件
        if ((esp_timer_get_time() - start_tm) / 1000000 > AEC_RECORD_TIME) {
            record_flag = false;
            fclose(sfp);
            sfp = NULL;
            ESP_LOGI(TAG, "AEC debug data write done");
        }
    }
}
#endif // ENABLE_AEC_DEBUG

// 打开录音管道
recorder_pipeline_handle_t recorder_pipeline_open(void)
{
    ESP_LOGI(TAG, "%s", __func__);
    // 分配录音管道内存
    recorder_pipeline_handle_t pipeline = audio_calloc(1, sizeof(struct recorder_pipeline_t));
    pipeline->record_state = PIPE_STATE_IDLE;  // 初始状态为空闲
    s_recorder_pipeline = pipeline;
    
    ESP_LOGI(TAG, "Create audio pipeline for recording");
    audio_pipeline_cfg_t pipeline_cfg = DEFAULT_AUDIO_PIPELINE_CONFIG();  // 默认管道配置
    pipeline->audio_pipeline = audio_pipeline_init(&pipeline_cfg);  // 初始化音频管道
    mem_assert(pipeline->audio_pipeline);  // 内存检查

    ESP_LOGI(TAG, "Create player audio stream");
    pipeline->i2s_stream_reader = create_record_i2s_stream();  // 创建I2S录音流
    pipeline->raw_reader = create_record_raw_stream();  // 创建原始录音流

    ESP_LOGI(TAG, " Register all player elements to audio pipeline");
    // 注册元素到音频管道
    audio_pipeline_register(pipeline->audio_pipeline, pipeline->i2s_stream_reader, "record_i2s");
    audio_pipeline_register(pipeline->audio_pipeline, pipeline->raw_reader, "record_raw");

    ESP_LOGI(TAG, " Link all player elements to audio pipeline");
    const char *link_tag[2] = {"record_i2s", "record_raw"};  // 元素链接标签
    audio_pipeline_link(pipeline->audio_pipeline, &link_tag[0], 2);  // 链接元素
    return pipeline;
}

// 运行录音管道
esp_err_t recorder_pipeline_run(recorder_pipeline_handle_t pipeline)
{
    // 检查管道是否初始化
    ESP_RETURN_ON_FALSE(pipeline != NULL, ESP_FAIL, TAG, "recorder pipeline not initialized");
    audio_pipeline_run(pipeline->audio_pipeline);  // 运行音频管道
    pipeline->record_state = PIPE_STATE_RUNNING;  // 更新状态为运行中
    return ESP_OK;
};

// 停止录音管道
esp_err_t recorder_pipeline_stop(recorder_pipeline_handle_t pipeline)
{
    // 检查管道是否初始化
    ESP_RETURN_ON_FALSE(pipeline != NULL, ESP_FAIL, TAG, "recorder pipeline not initialized");
    audio_pipeline_stop(pipeline->audio_pipeline);  // 停止音频管道
    audio_pipeline_wait_for_stop(pipeline->audio_pipeline);  // 等待停止完成
    pipeline->record_state = PIPE_STATE_IDLE;  // 更新状态为空闲
    return ESP_OK;
};

// 关闭录音管道
esp_err_t recorder_pipeline_close(recorder_pipeline_handle_t pipeline)
{
    // 检查管道是否初始化
    ESP_RETURN_ON_FALSE(pipeline != NULL, ESP_FAIL, TAG, "recorder pipeline not initialized");
    audio_pipeline_terminate(pipeline->audio_pipeline);  // 终止音频管道
    // 注销元素
    audio_pipeline_unregister(pipeline->audio_pipeline, pipeline->i2s_stream_reader);
    audio_pipeline_unregister(pipeline->audio_pipeline, pipeline->raw_reader);

    /* 释放所有资源 */
    audio_pipe_safe_free(pipeline->audio_pipeline, audio_pipeline_deinit);
    audio_pipe_safe_free(pipeline->raw_reader, audio_element_deinit);
    audio_pipe_safe_free(pipeline->i2s_stream_reader, audio_element_deinit);
    audio_pipe_safe_free(pipeline, audio_free);
    return ESP_OK;
};

// 获取录音管道默认读取大小
int recorder_pipeline_get_default_read_size(recorder_pipeline_handle_t pipeline)
{
    #if defined (CONFIG_AUDIO_SUPPORT_OPUS_DECODER)
        return 80;  // OPUS解码器默认读取大小
    #elif defined (CONFIG_AUDIO_SUPPORT_AAC_DECODER)
        return 512;  // AAC解码器默认读取大小
    #elif defined (CONFIG_AUDIO_SUPPORT_G711A_DECODER)
        return 160;  // G711A解码器默认读取大小
    #endif
    return -1;  // 未定义解码器
};

// 获取录音管道的原始读取器
audio_element_handle_t recorder_pipeline_get_raw_reader(recorder_pipeline_handle_t pipeline)
{
    return pipeline->raw_reader;
}

// 获取录音管道句柄
audio_pipeline_handle_t recorder_pipeline_get_pipeline(recorder_pipeline_handle_t pipeline)
{
    return pipeline->audio_pipeline;
};

// 从录音管道读取数据
int recorder_pipeline_read(recorder_pipeline_handle_t pipeline,char *buffer, int buf_size)
{
    return raw_stream_read(pipeline->raw_reader, buffer,buf_size);  // 从原始流读取数据
}

// 播放器I2S写入回调函数
static esp_err_t _player_i2s_write_cb(audio_element_handle_t self, char *buffer, int len, TickType_t ticks_to_wait, void *context)
{    
    // 输出数据到I2S流写入器
    return audio_element_output(s_player_pipeline->i2s_stream_writer, buffer, len);
}

// 播放器空写入回调函数（不做实际写入）
static esp_err_t _player_write_nop_cb(audio_element_handle_t self, char *buffer, int len, TickType_t ticks_to_wait, void *context)
{
    return len;  // 直接返回长度，不做处理
}

// 打开播放管道
player_pipeline_handle_t player_pipeline_open(void) 
{
    ESP_LOGI(TAG, "%s", __func__);
    // 分配播放管道内存
    player_pipeline_handle_t player_pipeline = audio_calloc(1, sizeof(struct player_pipeline_t));
    AUDIO_MEM_CHECK(TAG, player_pipeline, goto _exit_open);  // 内存检查
    player_pipeline->player_state = PIPE_STATE_IDLE;  // 初始状态为空闲
    s_player_pipeline = player_pipeline;

    ESP_LOGI(TAG, "Create audio pipeline for playback");
    audio_pipeline_cfg_t pipeline_cfg = DEFAULT_AUDIO_PIPELINE_CONFIG();  // 默认管道配置
    player_pipeline->audio_pipeline = audio_pipeline_init(&pipeline_cfg);  // 初始化音频管道
    AUDIO_MEM_CHECK(TAG, player_pipeline, goto _exit_open);  // 内存检查

    ESP_LOGI(TAG, "Create playback audio stream");
    player_pipeline->raw_writer = create_player_raw_stream();  // 创建原始播放流
    AUDIO_MEM_CHECK(TAG, player_pipeline->raw_writer, goto _exit_open);  // 内存检查
    player_pipeline->audio_decoder = create_player_decoder_stream();  // 创建音频解码器流
    AUDIO_MEM_CHECK(TAG, player_pipeline->audio_decoder, goto _exit_open);  // 内存检查
    player_pipeline->i2s_stream_writer = create_player_i2s_stream(false);  // 创建I2S播放流
    AUDIO_MEM_CHECK(TAG, player_pipeline->i2s_stream_writer, goto _exit_open);  // 内存检查

    ESP_LOGI(TAG, "Register all elements to playback pipeline");
    // 注册元素到播放管道
    audio_pipeline_register(player_pipeline->audio_pipeline, player_pipeline->raw_writer, "player_raw");
    audio_pipeline_register(player_pipeline->audio_pipeline, player_pipeline->audio_decoder, "player_dec");

// 根据麦克风配置创建响应流
#if (defined ENBALE_AUDIO_STREAM_DUAL_MIC)
    ESP_LOGI(TAG, "ENBALE_AUDIO_STREAM_DUAL_MIC");  // 启用双麦克风音频流
#if CONFIG_AUDIO_SUPPORT_G711A_DECODER
    player_pipeline->player_rsp = create_8k_ch1_to_16k_ch2_rsp_stream();  // 创建8k单声道转16k立体声响应流
#else
    player_pipeline->player_rsp = create_ch1_to_ch2_rsp_stream();  // 创建单声道转立体声响应流
#endif
#elif (defined ENABLE_AUDIO_STREAM_SINGLE_MIC)
    ESP_LOGI(TAG, "ENBALE_AUDIO_STREAM_SINGLE_MIC");  // 启用单麦克风音频流
#if CONFIG_AUDIO_SUPPORT_G711A_DECODER
    player_pipeline->player_rsp = create_8k_ch1_to_16k_ch2_rsp_stream();  // 创建8k单声道转16k立体声响应流
#else
    player_pipeline->player_rsp = create_ch1_to_ch2_rsp_stream();  // 创建单声道转立体声响应流
#endif 
#else
    ESP_LOGE(TAG, "Invalid record device");  // 无效的录音设备
#endif // USE_ES8311_AS_RECORD_DEVICE
    AUDIO_MEM_CHECK(TAG, player_pipeline->player_rsp, goto _exit_open);  // 内存检查

    ESP_LOGI(TAG, "Link playback element together raw-->audio_decoder-->rsp-->i2s_stream-->[codec_chip]");

    // 设置响应流的写入回调为无操作
    audio_element_set_write_cb(player_pipeline->player_rsp, _player_write_nop_cb, NULL);
    // 注册响应流到管道
    audio_pipeline_register(player_pipeline->audio_pipeline, player_pipeline->player_rsp, "player_rsp");
    const char *link_tag[3] = {"player_raw", "player_dec", "player_rsp"};  // 元素链接标签
    audio_pipeline_link(player_pipeline->audio_pipeline, &link_tag[0], 3);  // 链接元素

    audio_pipeline_run(player_pipeline->audio_pipeline);  // 运行播放管道
    return player_pipeline;

// 打开失败时释放资源
_exit_open:
    audio_pipe_safe_free(player_pipeline->player_rsp, audio_element_deinit);
    audio_pipe_safe_free(player_pipeline->raw_writer, audio_element_deinit);
    audio_pipe_safe_free(player_pipeline->audio_decoder, audio_element_deinit);
    audio_pipe_safe_free(player_pipeline->i2s_stream_writer, audio_element_deinit);
    audio_pipe_safe_free(player_pipeline->audio_pipeline, audio_pipeline_deinit);
    audio_pipe_safe_free(player_pipeline, audio_free);
    return NULL;
}

// 运行播放管道
esp_err_t player_pipeline_run(player_pipeline_handle_t player_pipeline)
{
    // 检查管道是否初始化
    ESP_RETURN_ON_FALSE(player_pipeline != NULL, ESP_FAIL, TAG, "player pipeline not initialized");
    if (player_pipeline->player_state == PIPE_STATE_RUNNING) {  // 如果已在运行
        ESP_LOGW(TAG, "player pipe is already running state");
        return ESP_OK;
    }
    ESP_LOGI(TAG, "player pipe start running");
    // 设置响应流的写入回调为I2S写入
    audio_element_set_write_cb(player_pipeline->player_rsp, _player_i2s_write_cb, NULL);
    player_pipeline->player_state = PIPE_STATE_RUNNING;  // 更新状态为运行中
    return ESP_OK;
};

// 停止播放管道
esp_err_t player_pipeline_stop(player_pipeline_handle_t player_pipeline)
{
    // 检查管道是否初始化
    ESP_RETURN_ON_FALSE(player_pipeline != NULL, ESP_FAIL, TAG, "player pipeline not initialized");
    if (player_pipeline->player_state == PIPE_STATE_IDLE) {  // 如果已空闲
        ESP_LOGW(TAG, "player pipe is idle state");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "player pipe stop running");
    // 设置响应流的写入回调为无操作
    audio_element_set_write_cb(player_pipeline->player_rsp, _player_write_nop_cb, NULL);
    player_pipeline->player_state = PIPE_STATE_IDLE;  // 更新状态为空闲
    return ESP_OK;
}

// 获取播放管道状态
esp_err_t player_pipeline_get_state(player_pipeline_handle_t player_pipeline, pipe_player_state_e *state)
{
    // 检查管道是否初始化
    ESP_RETURN_ON_FALSE(player_pipeline != NULL, ESP_FAIL, TAG, "player pipeline not initialized");
    *state = player_pipeline->player_state;  // 获取状态
    return ESP_OK;
}

// 关闭播放管道
esp_err_t player_pipeline_close(player_pipeline_handle_t player_pipeline)
{
    // 检查管道是否初始化
    ESP_RETURN_ON_FALSE(player_pipeline != NULL, ESP_FAIL, TAG, "player pipeline not initialized");
    if (player_pipeline->player_state == PIPE_STATE_RUNNING) {  // 如果正在运行
        ESP_LOGW(TAG, "Please stop player pipe first");
        return ESP_FAIL;
    }
    audio_pipeline_terminate(player_pipeline->audio_pipeline);  // 终止管道
    audio_pipeline_deinit(player_pipeline->audio_pipeline);  // 释放管道
    audio_pipe_safe_free(player_pipeline, audio_free);  // 释放管道内存
    return ESP_OK;
};

// 获取播放管道默认读取大小（占位函数）
int player_pipeline_get_default_read_size(player_pipeline_handle_t player_pipeline)
{
    return 0;
};

// 获取播放管道的原始写入器
audio_element_handle_t player_pipeline_get_raw_write(player_pipeline_handle_t player_pipeline)
{
    return player_pipeline->raw_writer; 
}

// AFE（音频前端）的输入回调函数
static int input_cb_for_afe(int16_t *buffer, int buf_sz, void *user_ctx, TickType_t ticks)
{
#if CONFIG_ENABLE_RECORDER_DEBUG
    aec_debug_data_write((char *)buffer, buf_sz);  // 写入调试数据
#endif // ENABLE_AEC_DEBUG
    // 从原始读取器读取数据
    return raw_stream_read(s_recorder_pipeline->raw_reader, (char *)buffer, buf_sz);
}

// 初始化音频录音引擎
void *audio_record_engine_init(recorder_pipeline_handle_t pipeline, rec_event_cb_t cb)
{
    recorder_sr_cfg_t recorder_sr_cfg = get_default_audio_record_config();  // 获取默认录音配置
#if defined (CONFIG_CONTINUOUS_CONVERSATION_MODE)
    // 连续对话模式下禁用唤醒网络、语音增强和 vad（语音活动检测）
    recorder_sr_cfg.afe_cfg->wakenet_init = false;
    recorder_sr_cfg.afe_cfg->se_init = false;
    recorder_sr_cfg.afe_cfg->vad_init = false;
#endif // CONFIG_CONTINUOUS_CONVERSATION_MODE

    recorder_encoder_cfg_t recorder_encoder_cfg = { 0 };  // 录音编码器配置

#if defined (CONFIG_AUDIO_SUPPORT_G711A_DECODER)
    // G711A解码器的重采样配置
    rsp_filter_cfg_t filter_cfg = DEFAULT_RESAMPLE_FILTER_CONFIG();
    filter_cfg.src_ch = 1;  // 源声道数
    filter_cfg.src_rate = 16000;  // 源采样率
    filter_cfg.dest_ch = 1;  // 目标声道数
    filter_cfg.dest_rate = 8000;  // 目标采样率
    filter_cfg.complexity = 0;  // 复杂度
    filter_cfg.stack_in_ext = true;  // 外部堆栈输入
    filter_cfg.max_indata_bytes = 1024;  // 最大输入数据字节数
    recorder_encoder_cfg.resample = rsp_filter_init(&filter_cfg);  // 初始化重采样过滤器
#endif // CONFIG_AUDIO_SUPPORT_G711A_DECODER

    recorder_encoder_cfg.encoder = create_record_encoder_stream();  // 创建录音编码器流

    audio_rec_cfg_t cfg = AUDIO_RECORDER_DEFAULT_CFG();  // 默认录音配置
    cfg.read = (recorder_data_read_t)&input_cb_for_afe;  // 设置读取回调
    cfg.sr_handle = recorder_sr_create(&recorder_sr_cfg, &cfg.sr_iface);  // 创建语音识别句柄
    cfg.event_cb = cb;  // 设置事件回调
    cfg.vad_off = 1000;  // vad关闭时间（毫秒）
    cfg.wakeup_end = 120000;  // 唤醒结束时间（毫秒）

#if defined (CONFIG_CONTINUOUS_CONVERSATION_MODE)
    cfg.vad_start = 0;  // 连续对话模式下vad开始时间为0
#endif // CONFIG_CONTINUOUS_CONVERSATION_MODE
    cfg.encoder_handle = recorder_encoder_create(&recorder_encoder_cfg, &cfg.encoder_iface);  // 创建编码器句柄
    pipeline->recorder_encoder = cfg.encoder_handle;  // 保存编码器句柄
    pipeline->recorder_engine = audio_recorder_create(&cfg);  // 创建录音引擎
#if defined (CONFIG_CONTINUOUS_CONVERSATION_MODE)
    vTaskDelay(pdMS_TO_TICKS(200));  // 延时200毫秒
    audio_recorder_trigger_start(pipeline->recorder_engine);  // 触发录音开始
#endif // CONFIG_CONTINUOUS_CONVERSATION_MODE
    return pipeline->recorder_engine;  // 返回录音引擎句柄
}

// 释放音频录音引擎
void audio_record_engine_deinit(recorder_pipeline_handle_t pipeline)
{
    audio_recorder_destroy(pipeline->recorder_engine);  // 销毁录音引擎
    recorder_encoder_destroy(pipeline->recorder_encoder);  // 销毁录音编码器
}

// 音频播放器状态任务
static void audio_player_state_task(void *arg)
{
    audio_event_iface_handle_t evt = (audio_event_iface_handle_t) arg;  // 事件接口句柄

    s_audio_player->running = true;  // 标记为运行中
    while (s_audio_player->running) {  // 循环处理事件
        audio_event_iface_msg_t msg;  // 事件消息
        // 等待事件
        esp_err_t ret = audio_event_iface_listen(evt, &msg, portMAX_DELAY);
        if (ret != ESP_OK) {  // 事件获取失败
            ESP_LOGE(TAG, "[ * ] Event interface error : %d", ret);
            continue;
        }
        // 处理音乐信息报告事件
        if (msg.source_type == AUDIO_ELEMENT_TYPE_ELEMENT
            && msg.source == (void *) s_audio_player->audio_decoder
            && msg.cmd == AEL_MSG_CMD_REPORT_MUSIC_INFO) {
            audio_element_info_t music_info = {0};
            audio_element_getinfo(s_audio_player->audio_decoder, &music_info);  // 获取音乐信息

            ESP_LOGI(TAG, "[ * ] Receive music info from wav decoder, sample_rates=%d, bits=%d, ch=%d",
                     music_info.sample_rates, music_info.bits, music_info.channels);
            continue;
        }
        // 处理停止事件（当最后一个管道元素收到停止事件时）
        if (msg.source_type == AUDIO_ELEMENT_TYPE_ELEMENT && msg.source == (void *) s_audio_player->i2s_stream_writer
            && msg.cmd == AEL_MSG_CMD_REPORT_STATUS
            && (((int)msg.data == AEL_STATUS_STATE_STOPPED) || ((int)msg.data == AEL_STATUS_STATE_FINISHED))) {
            ESP_LOGI(TAG, "[ * ] Stop event received");
            audio_tone_stop();  // 停止音调播放
            s_audio_player->tone_cb(AEL_STATUS_STATE_FINISHED);  // 调用回调函数
            s_audio_player->player_state = PIPE_STATE_IDLE;  // 更新状态为空闲
        }
    }
}

// 初始化音频音调播放器
esp_err_t audio_tone_init(tone_play_callback_t callback)
{
    // 分配音频播放器内存
    s_audio_player = (audio_player_t *)audio_calloc(1, sizeof(audio_player_t));
    AUDIO_MEM_CHECK(TAG, s_audio_player, goto _exit_open);  // 内存检查

    ESP_LOGI(TAG, "Create audio pipeline for audio player");
    audio_pipeline_cfg_t pipeline_cfg = DEFAULT_AUDIO_PIPELINE_CONFIG();  // 默认管道配置
    s_audio_player->pipeline = audio_pipeline_init(&pipeline_cfg);  // 初始化音频管道
    AUDIO_MEM_CHECK(TAG, s_audio_player->pipeline, goto _exit_open);  // 内存检查

    ESP_LOGI(TAG, "Create audio player audio stream");
    s_audio_player->spiffs_stream = create_audio_player_spiffs_stream();  // 创建SPIFFS流
    AUDIO_MEM_CHECK(TAG, s_audio_player->spiffs_stream, goto _exit_open);  // 内存检查
    s_audio_player->i2s_stream_writer = create_player_i2s_stream(true);  // 创建I2S流写入器
    AUDIO_MEM_CHECK(TAG, s_audio_player->i2s_stream_writer, goto _exit_open);  // 内存检查
    s_audio_player->audio_decoder = create_player_wav_decoder_stream();  // 创建WAV解码器流
    AUDIO_MEM_CHECK(TAG, s_audio_player->audio_decoder, goto _exit_open);  // 内存检查

    ESP_LOGI(TAG, "Register all elements to playback pipeline");
    // 注册元素到播放管道
    audio_pipeline_register(s_audio_player->pipeline, s_audio_player->spiffs_stream, "audio_player_spiffs");
    audio_pipeline_register(s_audio_player->pipeline, s_audio_player->audio_decoder, "audio_player_dec");
    audio_pipeline_register(s_audio_player->pipeline, s_audio_player->i2s_stream_writer, "audio_player_i2s");

    ESP_LOGI(TAG, "Link playback element together raw-->audio_decoder-->i2s_stream-->[codec_chip]");
    const char *link_tag[3] = {"audio_player_spiffs", "audio_player_dec", "audio_player_i2s"};  // 元素链接标签
    audio_pipeline_link(s_audio_player->pipeline, &link_tag[0], 3);  // 链接元素

    esp_periph_config_t periph_cfg = DEFAULT_ESP_PERIPH_SET_CONFIG();  // 默认外设配置
    esp_periph_set_handle_t set = esp_periph_set_init(&periph_cfg);  // 初始化外设集
    audio_event_iface_cfg_t evt_cfg = AUDIO_EVENT_IFACE_DEFAULT_CFG();  // 默认事件接口配置
    s_audio_player->evt = audio_event_iface_init(&evt_cfg);  // 初始化事件接口
    // 设置管道和外设集的事件监听器
    audio_pipeline_set_listener(s_audio_player->pipeline, s_audio_player->evt);
    audio_event_iface_set_listener(esp_periph_set_get_event_iface(set), s_audio_player->evt);

    s_audio_player->tone_cb = callback;  // 设置回调函数
    // 创建音频播放器状态任务
    audio_thread_create(NULL, "audio_player_state_task", audio_player_state_task, (void *)s_audio_player->evt, 5 * 1024, 15, true, 1);

    return ESP_OK;

// 初始化失败时释放资源
_exit_open:
    audio_pipe_safe_free(s_audio_player->spiffs_stream, audio_element_deinit);
    audio_pipe_safe_free(s_audio_player->i2s_stream_writer, audio_element_deinit);
    audio_pipe_safe_free(s_audio_player->audio_decoder, audio_element_deinit);
    audio_pipe_safe_free(s_audio_player->pipeline, audio_pipeline_deinit);
    audio_pipe_safe_free(s_audio_player, audio_free);
    return ESP_FAIL;
}

// 播放音频音调
esp_err_t audio_tone_play(const char *uri)
{
    // 检查播放器是否初始化
    ESP_RETURN_ON_FALSE(s_audio_player != NULL, ESP_FAIL, TAG, "audio tone not initialized");
    if (s_audio_player->player_state == PIPE_STATE_RUNNING) {  // 如果正在运行
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "audio_tone_play: %s", uri);  // 打印播放的URI
    
    audio_element_set_uri(s_audio_player->spiffs_stream, uri);  // 设置SPIFFS流的URI
    audio_pipeline_run(s_audio_player->pipeline);  // 运行音频管道
    s_audio_player->player_state = PIPE_STATE_RUNNING;  // 更新状态为运行中
    return ESP_OK;
}

// 停止音频音调播放
esp_err_t audio_tone_stop(void)
{
    // 检查播放器是否初始化
    ESP_RETURN_ON_FALSE(s_audio_player != NULL, ESP_FAIL, TAG, "audio tone not initialized");
    if (s_audio_player->player_state == PIPE_STATE_IDLE) {  // 如果已空闲
        return ESP_FAIL;
    }
    audio_pipeline_stop(s_audio_player->pipeline);  // 停止管道
    audio_pipeline_wait_for_stop(s_audio_player->pipeline);  // 等待停止完成
    audio_pipeline_terminate(s_audio_player->pipeline);  // 终止管道
    audio_pipeline_reset_ringbuffer(s_audio_player->pipeline);  // 重置环形缓冲区
    audio_pipeline_reset_elements(s_audio_player->pipeline);  // 重置元素
    s_audio_player->player_state = PIPE_STATE_IDLE;  // 更新状态为空闲
    return ESP_OK;
}

// 释放音频音调播放器
void audio_tone_deinit(void)
{
    audio_pipeline_stop(s_audio_player->pipeline);  // 停止管道
    audio_pipeline_wait_for_stop(s_audio_player->pipeline);  // 等待停止完成
    audio_pipeline_terminate(s_audio_player->pipeline);  // 终止管道
    audio_event_iface_destroy(s_audio_player->evt);  // 销毁事件接口
    audio_pipeline_deinit(s_audio_player->pipeline);  // 释放管道
}