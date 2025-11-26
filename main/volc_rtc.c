/* 火山RTC示例代码
   本示例代码属于公共领域（或根据CC0许可，任您选择）。
   除非适用法律要求或书面同意，本软件按"原样"分发，不提供任何明示或暗示的担保。
*/

#include <string.h>

#include "led.h"

// FreeRTOS相关头文件（实时操作系统）
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"

#include "esp_log.h"       // ESP32日志
#include "sdkconfig.h"     // 配置参数

// 音频相关库
#include "esp_delegate.h"
#include "esp_dispatcher.h"
#include "audio_recorder.h"
#include "recorder_sr.h"
#include "audio_pipeline.h"
#include "audio_thread.h"
#include "raw_stream.h"
#include "audio_mem.h"
#include "esp_vfs_mem.h"

// 火山RTC相关库
#include "VolcEngineRTCLite.h"
#include "coze_http_request.h"
#include "audio_processor.h"
#include "volc_rtc_message.h"

// 任务优先级和事件标志位定义
#define STATS_TASK_PRIO                    (5)          // 统计任务优先级
#define JOIN_EVENT_BIT                     (1 << 0)     // 加入房间成功事件
#define WAIT_DESTORY_READ_TSK_BIT          (1 << 1)     // 等待销毁读任务事件
#define WAIT_DESTORY_PROC_TSK_BIT          (1 << 2)     // 等待销毁处理任务事件
#define WAKEUP_REC_READING                 (1 << 0)     // 唤醒录音读取事件
#define DEFAULT_MAX_QUEUE_NUM              (30)         // 队列最大容量
#define DEFAULT_QUEUE_CACHE_NUM            (10)         // 队列缓存数量

#define ENABLE_RTCMAIN_TASK_STACK_ON_PSRAM (1)          // 启用RTC主任务栈在PSRAM
// #define ENABLE_RTC_LICENSE_VERIFY (1)      // 启用RTC许可证验证（注释掉表示不启用）

static const char* TAG = "VOLC_RTC";  // 日志标签

// 音频帧数据包：存储帧数据和长度
typedef struct {
    char *frame_ptr;  // 帧数据指针
    int   frame_len;  // 帧长度
} frame_package_t;

// RTC加入状态枚举
typedef enum {
    RTC_JOIN_IDLE = 0,  // 未加入
    RTC_JOIN,           // 已加入
    RTC_LEAVE,          // 已离开
} rtc_join_state_t;

// 火山RTC核心结构体
struct volc_rtc_t {
    recorder_pipeline_handle_t record_pipeline;          // 录音管道句柄
    player_pipeline_handle_t   player_pipeline;          // 播放管道句柄
    void                      *recorder_engine;          // 录音引擎
    byte_rtc_engine_t          engine;                   // RTC引擎句柄
    EventGroupHandle_t         join_event;               // 加入房间事件组
    EventGroupHandle_t         wait_destory_event;       // 等待销毁事件组
    EventGroupHandle_t         wakeup_event;             // 唤醒事件组
    QueueHandle_t              frame_q;                  // 音频帧队列
    coze_http_req_result_t    *user_info;                // 用户信息（从HTTP请求获取）
    esp_dispatcher_handle_t    esp_dispatcher;           // ESP事件分发器
    rtc_join_state_t           join_state;               // 加入状态
    audio_thread_t             voice_read_task_handle;   // 语音读取任务句柄
    audio_thread_t             audio_data_process_task_handle;  // 音频处理任务句柄
    bool                       byte_rtc_running;         // RTC是否运行
    bool                       data_proc_running;        // 数据处理是否运行
#if defined(CONFIG_AUDIO_SUPPORT_OPUS_DECODER)
#define DEALULT_OPUS_DATA_CHACHE_SIZE (512)
    char                    *opus_data_cache;            // OPUS数据缓存
    int                      opus_data_cache_len;        // OPUS缓存长度
#endif  // 支持OPUS解码器
};

static struct volc_rtc_t s_volc_rtc;  // 全局RTC实例

// 音频数据处理函数声明
static void audio_pull_data_process(char *ptr, int len);

// 火山RTC回调函数（事件处理）
// 加入房间成功回调
static void byte_rtc_on_join_room_success(byte_rtc_engine_t engine, const char* channel, int elapsed_ms, bool ms)
{
    ESP_LOGI(TAG, "加入频道成功 %s 耗时 %d ms 当前 %d ms\n", channel, elapsed_ms, elapsed_ms);
    xEventGroupSetBits(s_volc_rtc.join_event, JOIN_EVENT_BIT);  // 触发加入成功事件
};

// 重新加入房间成功回调（未使用）
static __attribute__((unused)) void byte_rtc_on_rejoin_room_success(byte_rtc_engine_t engine, const char* channel, int elapsed_ms)
{
    ESP_LOGI(TAG, "重新加入频道成功 %s\n", channel);
};

// 远程用户加入回调
static void byte_rtc_on_user_joined(byte_rtc_engine_t engine, const char* channel, const char* user_name, int elapsed_ms)
{
    ESP_LOGI(TAG, "远程用户加入  %s:%s", channel, user_name);
};

// 远程用户离开回调
static void byte_rtc_on_user_offline(byte_rtc_engine_t engine, const char* channel, const char* user_name, int reason)
{
    ESP_LOGI(TAG, "远程用户离开  %s:%s", channel, user_name);
};

// 远程用户静音音频回调
static void byte_rtc_on_user_mute_audio(byte_rtc_engine_t engine, const char* channel, const char* user_name, int muted)
{
    ESP_LOGI(TAG, "远程用户静音音频  %s:%s %d", channel, user_name, muted);
};

// 远程用户静音视频回调
static void byte_rtc_on_user_mute_video(byte_rtc_engine_t engine, const char* channel, const char* user_name, int muted)
{
    ESP_LOGI(TAG, "远程用户静音视频  %s:%s %d", channel, user_name, muted);
};

// 连接丢失回调（未使用）
static __attribute__((unused)) void byte_rtc_on_connection_lost(byte_rtc_engine_t engine, const char* channel)
{
    ESP_LOGI(TAG, "连接丢失  %s", channel);
};

// 房间错误回调
static void byte_rtc_on_room_error(byte_rtc_engine_t engine, const char* channel, int code, const char* msg)
{
    ESP_LOGE(TAG, "发生错误 %s %d %s", channel, code, msg ? msg : "未知");
};

// 远程音频数据回调：接收远程用户的音频数据
static void byte_rtc_on_audio_data(byte_rtc_engine_t engine, const char* room, const char*  uid , uint16_t sent_ts,
                                   audio_data_type_e codec, const void* data_ptr, size_t data_len)
{
    ESP_LOGD(TAG, "远程音频数据 %s %s %d %d %p %zu", room, uid, sent_ts, codec, data_ptr, data_len);

    // 检查播放器状态，若未运行则不处理
    pipe_player_state_e state;
    player_pipeline_get_state(s_volc_rtc.player_pipeline, &state);
    if (state == PIPE_STATE_IDLE) {
        return;
    }
    
    // 封装音频帧并放入队列
    frame_package_t frame = { 0 };
    frame.frame_ptr = audio_calloc(1, data_len);  // 分配内存
    memcpy(frame.frame_ptr, data_ptr, data_len);  // 复制数据
    frame.frame_len = data_len;
    // 发送到队列，超时10ms
    if (xQueueSend(s_volc_rtc.frame_q, &frame, pdMS_TO_TICKS(10)) != pdPASS) {
        ESP_LOGW(TAG, "音频帧队列满");
    }
}

// 远程视频数据回调（空实现，未处理视频）
static void byte_rtc_on_video_data(byte_rtc_engine_t engine, const char*  channel, const char* uid, uint16_t sent_ts,
                                    video_data_type_e codec, int is_key_frame,
                                    const void * data_ptr, size_t data_len){ }

// 远程消息回调：转发消息到消息处理模块
void on_message_received(byte_rtc_engine_t engine, const char*  room, const char* uid, const uint8_t* message, int size, bool binary)
{
    ESP_LOGD(TAG, "收到消息 uid: %s, 消息: %s, 消息大小: %d", uid, message, size);
    volc_rtc_message_process(message, size);  // 调用消息处理函数
}

// 关键帧生成请求回调（空实现）
static void on_key_frame_gen_req(byte_rtc_engine_t engine, const char*  channel, const char*  uid) {}
// 火山RTC回调函数结束

// 音频数据处理：将音频帧格式化为解码器所需格式并写入播放器
static void audio_pull_data_process(char *ptr, int len)
{
    char *data_ptr = ptr;
    int data_len = len;
    /* 由于OPUS是可变比特率（VBR），需要先打包成"长度+数据"格式再给解码器 */
#if defined (CONFIG_AUDIO_SUPPORT_OPUS_DECODER)

#define frame_length_prefix (2)  // 2字节长度前缀
    // 确保缓存足够大
    if (s_volc_rtc.opus_data_cache_len + frame_length_prefix < len) {
        s_volc_rtc.opus_data_cache = audio_realloc(s_volc_rtc.opus_data_cache, len + frame_length_prefix);
        s_volc_rtc.opus_data_cache_len = len;
    }
    // 写入长度前缀（大端模式）
    s_volc_rtc.opus_data_cache[0] = (len >> 8) & 0xFF;  // 高8位
    s_volc_rtc.opus_data_cache[1] = len & 0xFF;         // 低8位
    memcpy(s_volc_rtc.opus_data_cache + frame_length_prefix, ptr, len);  // 复制数据
    data_ptr = s_volc_rtc.opus_data_cache;
    data_len += frame_length_prefix;  // 总长度=前缀+数据
#else
    data_ptr = ptr;  // 非OPUS格式直接使用原始数据
    data_len = len;
#endif // 支持OPUS解码器
    
    // 将处理后的数据写入播放器
    raw_stream_write(player_pipeline_get_raw_write(s_volc_rtc.player_pipeline), data_ptr, data_len);
}

// 音频播放事件回调：播放完成后重新运行播放器
static void audio_tone_player_event_cb(audio_element_status_t evt)
{
    if (evt == AEL_STATUS_STATE_FINISHED) {
        player_pipeline_run(s_volc_rtc.player_pipeline);
    }
}

#if CONFIG_LANGUAGE_WAKEUP_MODE  // 启用语言唤醒模式
// 分发器音频播放函数：通过事件分发器播放音频
static esp_err_t dispatcher_audio_play(void *instance, action_arg_t *arg, action_result_t *result)
{
    audio_tone_play((char *)arg->data);  // 播放指定音频
    return ESP_OK;
};
#endif // 启用语言唤醒模式

// 录音引擎回调：处理录音事件（唤醒开始/结束等）
static esp_err_t rec_engine_cb(audio_rec_evt_t *event, void *user_data)
{
    if (AUDIO_REC_WAKEUP_START == event->type) {  // 唤醒开始
#if CONFIG_LANGUAGE_WAKEUP_MODE
        ESP_LOGI(TAG, "rec_engine_cb - 唤醒开始");
        player_pipeline_stop(s_volc_rtc.player_pipeline);  // 停止播放
        // 构造播放参数（播放提示音）
        action_arg_t action_arg = {0};
        action_arg.data = (void *)"spiffs://spiffs/dingding.wav";  // SPIFFS中的音频文件

        action_result_t result = {0};
        // 执行播放事件
        esp_dispatcher_execute_with_func(s_volc_rtc.esp_dispatcher, dispatcher_audio_play, NULL, &action_arg, &result);
        xEventGroupSetBits(s_volc_rtc.wakeup_event, WAKEUP_REC_READING);  // 触发唤醒录音事件
#endif // 启用语言唤醒模式
    } else if (AUDIO_REC_VAD_START == event->type) {  // 语音活动检测开始（未处理）
    } else if (AUDIO_REC_VAD_END == event->type) {    // 语音活动检测结束（未处理）
    } else if (AUDIO_REC_WAKEUP_END == event->type) { // 唤醒结束
    #if CONFIG_LANGUAGE_WAKEUP_MODE
        xEventGroupClearBits(s_volc_rtc.wakeup_event, WAKEUP_REC_READING);  // 清除唤醒标志
        player_pipeline_stop(s_volc_rtc.player_pipeline);  // 停止播放
        ESP_LOGI(TAG, "rec_engine_cb - 唤醒结束");
    #endif // 启用语言唤醒模式
    } else {
    }

    return ESP_OK;
}

// 打开音频管道：初始化录音和播放管道并运行
static esp_err_t open_audio_pipeline()
{
    s_volc_rtc.record_pipeline = recorder_pipeline_open();  // 打开录音管道
    s_volc_rtc.player_pipeline = player_pipeline_open();    // 打开播放管道
    recorder_pipeline_run(s_volc_rtc.record_pipeline);      // 启动录音
    player_pipeline_run(s_volc_rtc.player_pipeline);        // 启动播放
    return ESP_OK;
}

// 销毁RTC引擎
static void byte_rtc_engine_destroy() 
{
    if (s_volc_rtc.engine) {
        byte_rtc_fini(s_volc_rtc.engine);  // 终止RTC引擎
        vTaskDelay(pdMS_TO_TICKS(1000));   // 延迟1秒
        byte_rtc_destroy(s_volc_rtc.engine);  // 销毁RTC引擎
        s_volc_rtc.engine = NULL;
    }
}

// 创建RTC引擎：初始化配置、用户信息、回调函数等
static esp_err_t byte_rtc_engine_create()
{
#ifdef CONFIG_COZE_REQUEST  // 启用Coze HTTP请求（从服务器获取用户信息）
    #ifdef CONFIG_AUDIO_SUPPORT_OPUS_DECODER
        coze_http_req_audio_type_e audio_type = COZE_HTTP_REQ_AUDIO_TYPE_OPUS;  // OPUS音频类型
    #else
        coze_http_req_audio_type_e audio_type = COZE_HTTP_REQ_AUDIO_TYPE_G711A;  // G711A音频类型
    #endif
    // 配置Coze HTTP请求参数
    coze_http_req_config_t http_config = COZE_HTTP_DEFAULT_CONFIG();
    http_config.uri = CONFIG_COZE_URL;               // Coze服务器URL
    http_config.authorization = CONFIG_COZE_AUTHORIZATION;  // 授权信息
    http_config.bot_id = CONFIG_COZE_BOTID;          // Bot ID
    http_config.audio_type = audio_type;             // 音频类型
    // 发送请求获取用户信息（app_id, room_id, uid, token等）
    s_volc_rtc.user_info = coze_http_request(&http_config, COZE_HTTP_REQ_SVC_TYPE_RTC);
    if (s_volc_rtc.user_info == NULL) {
        ESP_LOGE(TAG, "获取用户信息失败");
        return ESP_FAIL;
    }
    
#else  // 不启用Coze请求，使用本地配置
    s_volc_rtc.user_info = audio_calloc(1, sizeof(coze_http_req_result_t));  // 分配内存
    AUDIO_MEM_CHECK(TAG, s_volc_rtc.user_info, return ESP_FAIL);  // 检查内存
    // 从配置中读取用户信息
    s_volc_rtc.user_info->app_id = CONFIG_APPID;
    s_volc_rtc.user_info->room_id = CONFIG_ROOMID;
    s_volc_rtc.user_info->uid = CONFIG_UID;
    s_volc_rtc.user_info->token = CONFIG_TOKEN;
#endif

    // 打印用户信息
    ESP_LOGI(TAG, "app_id: %s, room_id: %s, uid: %s, token: %s", 
            s_volc_rtc.user_info->app_id, s_volc_rtc.user_info->room_id, s_volc_rtc.user_info->uid, s_volc_rtc.user_info->token);
    
#if defined (CONFIG_AUDIO_SUPPORT_OPUS_DECODER)  // 初始化OPUS缓存
    s_volc_rtc.opus_data_cache_len = DEALULT_OPUS_DATA_CHACHE_SIZE;
    s_volc_rtc.opus_data_cache = audio_calloc(1, s_volc_rtc.opus_data_cache_len);
    AUDIO_MEM_CHECK(TAG, s_volc_rtc.opus_data_cache, goto cleanup);  // 内存检查失败则清理
#endif // 支持OPUS解码器

    // 注册RTC事件回调函数
    byte_rtc_event_handler_t handler = {
        .on_join_room_success       =   byte_rtc_on_join_room_success,  // 加入成功
        .on_room_error              =   byte_rtc_on_room_error,         // 房间错误
        .on_user_joined             =   byte_rtc_on_user_joined,        // 用户加入
        .on_user_offline            =   byte_rtc_on_user_offline,       // 用户离开
        .on_user_mute_audio         =   byte_rtc_on_user_mute_audio,    // 音频静音
        .on_user_mute_video         =   byte_rtc_on_user_mute_video,    // 视频静音
        .on_audio_data              =   byte_rtc_on_audio_data,         // 音频数据
        .on_video_data              =   byte_rtc_on_video_data,         // 视频数据
        .on_key_frame_gen_req       =   on_key_frame_gen_req,           // 关键帧请求
        .on_message_received        =   on_message_received,            // 消息接收
    };
    
    s_volc_rtc.join_state = RTC_JOIN_IDLE;  // 初始状态：未加入
    // 创建RTC引擎实例
    s_volc_rtc.engine = byte_rtc_create(s_volc_rtc.user_info->app_id, &handler);
    AUDIO_MEM_CHECK(TAG, s_volc_rtc.engine, goto cleanup);  // 内存检查

    // 配置RTC参数
    byte_rtc_set_log_level(s_volc_rtc.engine, BYTE_RTC_LOG_LEVEL_ERROR);  // 日志级别：错误
#ifdef RTC_TEST_ENV
    byte_rtc_set_params(s_volc_rtc.engine, "{\"env\":2}");  // 测试环境
#endif
    byte_rtc_set_params(s_volc_rtc.engine, "{\"debug\":{\"log_to_console\":1}}");  // 控制台输出日志
    byte_rtc_set_params(s_volc_rtc.engine,"{\"rtc\":{\"thread\":{\"pinned_to_core\":1}}}");  // 绑定到核心1
    byte_rtc_set_params(s_volc_rtc.engine,"{\"rtc\":{\"thread\":{\"priority\":6}}}");  // 线程优先级6

#if defined(ENABLE_RTCMAIN_TASK_STACK_ON_PSRAM)  // RTC主任务栈放在PSRAM
    byte_rtc_set_params(s_volc_rtc.engine, "{\"rtc\":{\"thread\":{\"stack_in_ext\":1}}}");
#endif

#if defined(ENABLE_RTC_LICENSE_VERIFY)  // 启用许可证验证
    byte_rtc_set_params(s_volc_rtc.engine, "{\"rtc\":{\"license\":{\"enable\":1}}}");
    // byte_rtc_set_params(s_volc_rtc.engine, "{\"rtc\":{\"license\":{\"enable\":1, \"content\":\"1234567890\"}}}");

#if defined(ENABLE_RTCMAIN_TASK_STACK_ON_PSRAM) 
    // 注册内存文件系统
    esp_err_t ret = esp_vfs_mem_register("/mem", 5);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "注册内存文件系统失败: %d", ret);
        return ESP_FAIL;
    }
    byte_rtc_set_params(s_volc_rtc.engine, "{\"rtc\":{\"root_path\":\"/mem\"}}");  // 许可证路径
    // 需要将许可证内容写入 /mem/VolcEngineRTCLite.lic
#else
    byte_rtc_set_params(s_volc_rtc.engine, "{\"rtc\":{\"root_path\":\"/spiffs\"}}");  // SPIFFS路径
#endif
#endif

    byte_rtc_init(s_volc_rtc.engine);  // 初始化RTC引擎
    
    // 设置音频编码格式
#if defined (CONFIG_AUDIO_SUPPORT_OPUS_DECODER)
    byte_rtc_set_audio_codec(s_volc_rtc.engine, AUDIO_CODEC_TYPE_OPUS);  // OPUS
#elif defined (CONFIG_AUDIO_SUPPORT_G711A_DECODER)
    byte_rtc_set_audio_codec(s_volc_rtc.engine, AUDIO_CODEC_TYPE_G711A);  // G711A
#else // AACLC编码器
    byte_rtc_set_audio_codec(s_volc_rtc.engine, AUDIO_CODEC_TYPE_AACLC);  // AACLC
#endif

    open_audio_pipeline();  // 打开音频管道

    // 加入房间
    ESP_LOGI(TAG, "开始加入房间\n");
    byte_rtc_room_options_t options = { 0 };
    options.auto_subscribe_audio    = 1;  // 自动订阅音频
    options.auto_subscribe_video    = 0;  // 不自动订阅视频
    options.auto_publish_audio      = 1;  // 自动发布音频
    options.auto_publish_video      = 0;  // 不自动发布视频
    // 调用RTC接口加入房间
    byte_rtc_join_room(s_volc_rtc.engine, s_volc_rtc.user_info->room_id, s_volc_rtc.user_info->uid, s_volc_rtc.user_info->token, &options);
    // 等待加入成功（永久等待）
    xEventGroupWaitBits(s_volc_rtc.join_event, JOIN_EVENT_BIT, pdTRUE, pdTRUE, portMAX_DELAY);
    ESP_LOGI(TAG, "加入房间成功\n");
    s_volc_rtc.join_state = RTC_JOIN;  // 更新状态为已加入
    return ESP_OK;

cleanup:  // 初始化失败时清理资源
#if defined (CONFIG_AUDIO_SUPPORT_OPUS_DECODER)
    AUDIO_SAFE_FREE(s_volc_rtc.opus_data_cache, audio_free);  // 释放OPUS缓存
#endif
    return ESP_FAIL;
}

// 音频数据处理任务：从队列读取音频帧并处理
static void audio_data_process_task(void *args)
{
    frame_package_t frame = { 0 };
    s_volc_rtc.data_proc_running = true;  // 标记任务运行中
    while (s_volc_rtc.data_proc_running) {
        // 从队列读取音频帧（阻塞等待）
        xQueueReceive(s_volc_rtc.frame_q, &frame, portMAX_DELAY);
        if (frame.frame_ptr) {
            audio_pull_data_process(frame.frame_ptr, frame.frame_len);  // 处理音频帧
            audio_free(frame.frame_ptr);  // 释放内存
        }
    }
    // 任务结束，触发销毁事件
    xEventGroupSetBits(s_volc_rtc.wait_destory_event, WAIT_DESTORY_PROC_TSK_BIT);
    vTaskDelete(NULL);  // 删除任务
}

// 语音读取任务：读取本地录音数据并发送到RTC
static void voice_read_task(void *args)
{
    // 获取录音管道默认读取大小
    const int voice_data_read_sz = recorder_pipeline_get_default_read_size(s_volc_rtc.record_pipeline);
    uint8_t *voice_data = audio_calloc(1, voice_data_read_sz);  // 分配录音数据缓冲区
    s_volc_rtc.byte_rtc_running = true;  // 标记RTC运行中

    // 设置音频帧信息（编码类型）
#if defined (CONFIG_AUDIO_SUPPORT_OPUS_DECODER)
    audio_frame_info_t audio_frame_info = {.data_type = AUDIO_DATA_TYPE_OPUS};
#elif defined (CONFIG_AUDIO_SUPPORT_G711A_DECODER)
    audio_frame_info_t audio_frame_info = {.data_type = AUDIO_DATA_TYPE_PCMA};
#else
    audio_frame_info_t audio_frame_info = {.data_type = AUDIO_DATA_TYPE_AACLC};
#endif

#if defined (CONFIG_LANGUAGE_WAKEUP_MODE)
    TickType_t wait_tm = portMAX_DELAY;
#endif

    // 循环读取并发送音频数据
    while (s_volc_rtc.byte_rtc_running) {
    #if defined (CONFIG_LANGUAGE_WAKEUP_MODE)
        // 等待唤醒事件（阻塞）
        EventBits_t bits = xEventGroupWaitBits(s_volc_rtc.wakeup_event, WAKEUP_REC_READING , false, true, wait_tm);
        if (bits & WAKEUP_REC_READING) {  // 已唤醒
            // 读取录音数据
            int ret = audio_recorder_data_read(s_volc_rtc.recorder_engine, voice_data, voice_data_read_sz, portMAX_DELAY);
            if (ret == 0 || ret == -1) {  // 读取失败或无数据
                if (ret == 0) {
                    vTaskDelay(15 / portTICK_PERIOD_MS);  // 延迟15ms重试
                    continue;
                }
                ESP_LOGE(TAG, "音频录制读取失败, ret: %d\n", ret);
                xEventGroupClearBits(s_volc_rtc.wakeup_event,  WAKEUP_REC_READING);  // 清除唤醒标志
            } else {
                // 基于声音能量的LED控制：计算音频数据的能量值
            //     long energy = 0;
            //     for (int i = 0; i < ret; i++) {
            //         energy += abs(voice_data[i]);
            //     }
            //     if (energy > 10000) {
            //       //  LED0(0);  // 当声音能量大于500时点亮LED
            //       //  ESP_LOGI(TAG, "声音能量: %ld (LED ON)", energy);
            //     } else {
            //        // LED0(1);  // 否则熄灭LED
            //        // ESP_LOGI(TAG, "声音能量: %ld (LED OFF)", energy);
            //     }
            //     // 添加声音检测打印功能
            //    // ESP_LOGI(TAG, "检测到声音，能量值: %ld", energy);
            //     vTaskDelay(15 / portTICK_PERIOD_MS);  // 发送前短暂延迟
                // 发送音频数据到RTC
                byte_rtc_send_audio_data(s_volc_rtc.engine, s_volc_rtc.user_info->room_id, voice_data, voice_data_read_sz, &audio_frame_info);
            }
        }
    #else  // 非唤醒模式：持续读取并发送
        int read_len = audio_recorder_data_read(s_volc_rtc.recorder_engine, voice_data, voice_data_read_sz, portMAX_DELAY);
        if (read_len == voice_data_read_sz) {  // 读取成功
            // 基于声音能量的LED控制：计算音频数据的能量值
            long energy = 0;
            for (int i = 0; i < read_len; i++) {
                energy += abs(voice_data[i]);
            }
            if (energy > 10000) {
               // LED0(0);  // 当声音能量大于500时点亮LED
               // ESP_LOGI(TAG, "声音能量: %ld ", energy);
            } else {
               // LED0(1);  // 否则熄灭LED
              // ESP_LOGI(TAG, "声音能量: %ld ", energy);
            }
            // 添加声音检测打印功能
         //   ESP_LOGI(TAG, "检测到声音，能量值: %ld", energy);
            
            byte_rtc_send_audio_data(s_volc_rtc.engine, s_volc_rtc.user_info->room_id, voice_data, voice_data_read_sz, &audio_frame_info);
        }
    #endif
    }
    
    // 任务结束：清理资源
    xEventGroupClearBits(s_volc_rtc.wakeup_event, WAKEUP_REC_READING);
    xEventGroupSetBits(s_volc_rtc.wait_destory_event, WAKEUP_REC_READING);  // 触发销毁事件
    audio_free(voice_data);  // 释放缓冲区
    vTaskDelete(NULL);  // 删除任务
}

// 日志过滤：降低无关模块的日志级别，减少干扰
static void log_clear(void)
{
    esp_log_level_set("*", ESP_LOG_INFO);  // 全局日志级别：INFO
    // 降低特定模块的日志级别（只显示错误）
    esp_log_level_set("AUDIO_THREAD", ESP_LOG_ERROR);
    esp_log_level_set("i2c_bus_v2", ESP_LOG_ERROR);
    esp_log_level_set("AUDIO_HAL", ESP_LOG_ERROR);
    esp_log_level_set("AUDIO_PIPELINE", ESP_LOG_ERROR);
    esp_log_level_set("AUDIO_ELEMENT", ESP_LOG_ERROR);
    esp_log_level_set("I2S_STREAM_IDF5.x", ESP_LOG_ERROR);
    esp_log_level_set("RSP_FILTER", ESP_LOG_ERROR);
    esp_log_level_set("AUDIO_EVT", ESP_LOG_ERROR);
}

// 初始化火山RTC模块
static esp_err_t volc_rtc_init(void)
{
    esp_err_t ret = ESP_OK;
    /* 注意：启用消息子类型和函数调用功能 */
    // volc_rtc_message_init(VOLC_RTC_MESSAGE_TYPE_SUBTITLE | VOLC_RTC_MESSAGE_TYPE_FUNCTION_CALL);
    ret = byte_rtc_engine_create();  // 创建RTC引擎
    AUDIO_RET_ON_FALSE(TAG, ret, goto cleanup, "创建RTC引擎失败");
    
    // 初始化录音引擎
    s_volc_rtc.recorder_engine = audio_record_engine_init(s_volc_rtc.record_pipeline, rec_engine_cb);
    AUDIO_MEM_CHECK(TAG, s_volc_rtc.recorder_engine, goto cleanup);
    
    vTaskDelay(pdMS_TO_TICKS(200));  // 延迟200ms
    
    // 创建语音读取任务
    ret = audio_thread_create(&s_volc_rtc.voice_read_task_handle, "voice_read_task", voice_read_task, 
                             (void *)NULL, 5 * 1024, 5, true, 0);
    AUDIO_RET_ON_FALSE(TAG, ret, goto cleanup, "创建语音读取任务失败");
    
    // 创建音频数据处理任务
    ret = audio_thread_create(&s_volc_rtc.audio_data_process_task_handle, "audio_data_process_task", 
                             audio_data_process_task, (void *)NULL, 5 * 1024, 10, true, 0);
    AUDIO_RET_ON_FALSE(TAG, ret, goto cleanup, "创建音频处理任务失败");
    
    return ESP_OK;

cleanup:  // 初始化失败时清理
    if (s_volc_rtc.voice_read_task_handle) {
        audio_thread_cleanup(&s_volc_rtc.voice_read_task_handle);
    }
    if (s_volc_rtc.audio_data_process_task_handle) {
        audio_thread_cleanup(&s_volc_rtc.audio_data_process_task_handle);
    }
    byte_rtc_engine_destroy();  // 销毁RTC引擎
    return ESP_FAIL;
}

// 反初始化火山RTC模块：释放资源
esp_err_t volc_rtc_deinit(void)
{
    s_volc_rtc.byte_rtc_running = false;  // 停止RTC运行
    s_volc_rtc.data_proc_running = false;  // 停止数据处理
#if defined (CONFIG_LANGUAGE_WAKEUP_MODE)
    xEventGroupSetBits(s_volc_rtc.wakeup_event, WAKEUP_REC_READING);  // 唤醒任务以便退出
#endif
    // 等待两个任务销毁完成
    xEventGroupWaitBits(s_volc_rtc.wait_destory_event, WAIT_DESTORY_READ_TSK_BIT | WAIT_DESTORY_PROC_TSK_BIT, 
                       pdTRUE, pdTRUE, portMAX_DELAY);
    
    byte_rtc_engine_destroy();  // 销毁RTC引擎
    // 释放事件组
    AUDIO_SAFE_FREE(s_volc_rtc.join_event, vEventGroupDelete);
    AUDIO_SAFE_FREE(s_volc_rtc.wait_destory_event, vEventGroupDelete);
    // 关闭录音和播放管道
    audio_record_engine_deinit(s_volc_rtc.record_pipeline);
    player_pipeline_close(s_volc_rtc.player_pipeline);
    recorder_pipeline_close(s_volc_rtc.record_pipeline);
    return ESP_OK;
}

// 火山RTC应用启动入口
void volc_rtc_app_startup(void)
{
    esp_err_t ret = ESP_OK;
    log_clear();  // 初始化日志过滤
    
    // 初始化音频播放器
    ret = audio_tone_init(audio_tone_player_event_cb);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "初始化音频播放器失败: %d", ret);
        return;
    }

    // 创建事件组和队列
    s_volc_rtc.join_event = xEventGroupCreate();
    AUDIO_MEM_CHECK(TAG, s_volc_rtc.join_event, goto cleanup);
    
    s_volc_rtc.wait_destory_event = xEventGroupCreate();
    AUDIO_MEM_CHECK(TAG, s_volc_rtc.wait_destory_event, goto cleanup);
    
    s_volc_rtc.wakeup_event = xEventGroupCreate();
    AUDIO_MEM_CHECK(TAG, s_volc_rtc.wakeup_event, goto cleanup);
    
    s_volc_rtc.frame_q = xQueueCreate(DEFAULT_MAX_QUEUE_NUM, sizeof(frame_package_t));
    AUDIO_MEM_CHECK(TAG, s_volc_rtc.frame_q, goto cleanup);
    
    // 获取事件分发器句柄
    s_volc_rtc.esp_dispatcher = esp_dispatcher_get_delegate_handle();
    AUDIO_MEM_CHECK(TAG, s_volc_rtc.esp_dispatcher, goto cleanup);

    // 初始化RTC
    ret = volc_rtc_init();
    AUDIO_RET_ON_FALSE(TAG, ret, goto cleanup, "初始化火山RTC失败");
    
    return;

cleanup:  // 启动失败时清理资源
    if (s_volc_rtc.frame_q) {
    vQueueDelete(s_volc_rtc.frame_q);
    }
    if (s_volc_rtc.wakeup_event) {
        vEventGroupDelete(s_volc_rtc.wakeup_event);
    }
    if (s_volc_rtc.wait_destory_event) {
        vEventGroupDelete(s_volc_rtc.wait_destory_event);
    }
    if (s_volc_rtc.join_event) {
        vEventGroupDelete(s_volc_rtc.join_event);
    }
    return;
}
