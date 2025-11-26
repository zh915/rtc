/* 火山RTC消息解析示例代码
   本示例代码属于公共领域（或根据CC0许可，任您选择）。
   除非适用法律要求或书面同意，本软件按"原样"分发，不提供任何明示或暗示的担保。
*/

#include "string.h"
#include "esp_log.h"       // ESP32日志库
#include "esp_err.h"       // ESP32错误码
#include "audio_mem.h"     // 音频内存管理
#include "volc_rtc_message.h"  // 自定义消息头文件

static const char* TAG = "volc_rtc_message";  // 日志标签

#define DEF_MESSAGE_SIZE (512)  // 默认消息缓冲区大小

// RTC消息结构体：存储消息内容、大小和类型
struct volc_rtc_message_s {
    uint8_t *message;   // 消息数据指针
    int      size;      // 消息缓冲区大小
    uint32_t msg_type;  // 消息类型（字幕/函数调用等）
};

static struct volc_rtc_message_s s_rtc_message = {0};  // 全局消息实例

// 函数声明：字幕消息处理和函数调用消息处理
static void on_subtitle_message_received(const cJSON* root);
static int on_function_calling_message_received(const cJSON* root, const char* json_str);

// 处理字幕消息（远程消息）
// 参考文档：https://www.volcengine.com/docs/6348/1337284
static void on_subtitle_message_received(const cJSON* root) 
{
    // JSON格式示例：
    // {
    //     "data" : [
    //         {
    //             "definite" : false,       // 是否确定的字幕
    //             "language" : "zh",        // 语言（中文）
    //             "mode" : 1,               // 模式
    //             "paragraph" : false,      // 是否段落结束
    //             "sequence" : 0,           // 序号
    //             "text" : "\\u4f60\\u597d", // 字幕文本（"你好"的Unicode编码）
    //             "userId" : "voiceChat_xxxxx"  // 用户ID
    //         }
    //     ],
    //     "type" : "subtitle"  // 消息类型：字幕
    // }
    
    // 解析"type"字段，确认是否为字幕消息
    cJSON * type_obj = cJSON_GetObjectItem(root, "type");
    if (type_obj != NULL && strcmp("subtitle", cJSON_GetStringValue(type_obj)) == 0) {
        cJSON* data_obj_arr = cJSON_GetObjectItem(root, "data");  // 获取data数组
        cJSON* obji = NULL;
        // 遍历data数组中的每个字幕对象
        cJSON_ArrayForEach(obji, data_obj_arr) {
            cJSON* user_id_obj = cJSON_GetObjectItem(obji, "userId");  // 用户ID
            cJSON* text_obj = cJSON_GetObjectItem(obji, "text");       // 字幕文本
            if (user_id_obj && text_obj) {
                // 打印字幕信息（用户ID: 文本）
                ESP_LOGI(TAG, "subtitle:%s:%s", cJSON_GetStringValue(user_id_obj), cJSON_GetStringValue(text_obj));
            }
        }
    }
}

// 处理函数调用消息
// 参考文档：https://www.volcengine.com/docs/6348/1359441
static int on_function_calling_message_received(const cJSON* root, const char* json_str) 
{
    // JSON格式示例：
    // {
    //     "subscriber_user_id": "",  // 订阅者用户ID
    //     "tool_calls": [{           // 工具调用数组
    //         "function": {          // 函数信息
    //             "arguments": "{\"命令\": \"打开\", \"亮度\": 50, \"颜色\": \"蓝色\"}",  // 函数参数
    //             "name": "led_on_off"  // 函数名（如LED开关控制）
    //         },
    //         "id": "call_3t9gonmmtx8r2s89xlrxltmb",  // 调用ID
    //         "type": "function"     // 类型：函数
    //     }]
    // }
    
    // 获取"tool_calls"数组（必须为数组类型）
    cJSON *tool_calls = cJSON_GetObjectItem(root, "tool_calls");
    if (!cJSON_IsArray(tool_calls)) {
        ESP_LOGE(TAG , "`tool_calls`不是数组");
        return -1;
    }

    // 获取数组中的第一个工具调用项
    cJSON *tool_call_item = cJSON_GetArrayItem(tool_calls, 0);
    if (!tool_call_item) {
        ESP_LOGE(TAG, "获取tool_call_item失败");
        return -1;
    }

    // 获取函数对象
    cJSON *function_obj = cJSON_GetObjectItem(tool_call_item, "function");
    if (!function_obj) {
        ESP_LOGE(TAG, "获取function_obj失败");
        return -1;
    }

    // 获取函数参数（必须为字符串类型）
    cJSON *arguments = cJSON_GetObjectItem(function_obj, "arguments");
    if (!cJSON_IsString(arguments)) {
        ESP_LOGE(TAG, "获取arguments失败");
        return -1;
    }

    // 解析参数为JSON对象
    cJSON *arguments_json = cJSON_Parse(arguments->valuestring);
    if (!arguments_json) {
        ESP_LOGE(TAG, "解析arguments_json失败");
        return -1;
    }

    // 提取参数中的"命令"、"亮度"、"颜色"字段并打印
    cJSON *cmd = cJSON_GetObjectItem(arguments_json, "命令");
    cJSON *brightness = cJSON_GetObjectItem(arguments_json, "亮度");
    cJSON *color = cJSON_GetObjectItem(arguments_json, "颜色");
    if (cmd) {
        ESP_LOGI(TAG, "命令: %s", cmd->valuestring);
    }
    if (brightness) {
        ESP_LOGI(TAG, "亮度: %d", brightness->valueint);
    }
    if (color) {
        ESP_LOGI(TAG, "颜色: %s", color->valuestring);
    }
    
    cJSON_Delete(arguments_json);  // 释放JSON对象内存
    return 0;
}

// 初始化RTC消息处理模块
// 参数：msg_type - 要处理的消息类型（字幕/函数调用等）
esp_err_t volc_rtc_message_init(uint32_t msg_type)
{
    if (msg_type == VOLC_RTC_MESSAGE_TYPE_NONE) {  // 无需处理任何消息
        return ESP_OK;
    }
    // 分配默认大小的消息缓冲区
    s_rtc_message.message = (uint8_t*)audio_malloc(DEF_MESSAGE_SIZE);
    s_rtc_message.size = DEF_MESSAGE_SIZE;
    if (s_rtc_message.message == NULL) {  // 内存分配失败
        ESP_LOGE(TAG, "内存分配失败");
        return ESP_ERR_NO_MEM;
    }
    s_rtc_message.msg_type = msg_type;  // 记录要处理的消息类型
    return ESP_OK;
}

// 处理接收到的RTC消息
// 参数：message - 消息数据；size - 消息大小
esp_err_t volc_rtc_message_process(const uint8_t* message, int size)
{
    if (s_rtc_message.msg_type == VOLC_RTC_MESSAGE_TYPE_NONE) {  // 未初始化处理类型
        return ESP_OK;
    }
    if (message == NULL || size <= 0) {  // 无效消息
        ESP_LOGE(TAG, "无效消息");
        return ESP_ERR_INVALID_ARG;
    }
    
    esp_err_t ret = ESP_OK;
    if (size > 8) {  // 消息长度需大于8（前8字节可能为头部）
        // 如果消息大小超过缓冲区，重新分配内存
        if (size > s_rtc_message.size) {
            ESP_LOGW(TAG, "消息过大（大小: %d）", size);
            s_rtc_message.message = (uint8_t*)audio_realloc(s_rtc_message.message, size);
            if (s_rtc_message.message == NULL) {
                ESP_LOGE(TAG, "重新分配消息缓冲区失败");
                return ESP_ERR_NO_MEM;
            }
            s_rtc_message.size = size;
        }
        // 复制消息数据（跳过前8字节头部）
        memset(s_rtc_message.message, 0, size);
        memcpy(s_rtc_message.message, message, size);

        // 解析JSON消息（从第8字节开始）
        cJSON *root = cJSON_Parse((char *)s_rtc_message.message + 8);
        if (root) {
            // 判断消息类型：前4字节为"subv"（字幕消息标识）
            if (message[0] == 's' && message[1] == 'u' && message[2] == 'b' && message[3] == 'v') {
                // 如果配置了处理字幕消息，则调用字幕处理函数
                if (s_rtc_message.msg_type & VOLC_RTC_MESSAGE_TYPE_SUBTITLE) {
                    on_subtitle_message_received(root);
                }
            } 
            // 前4字节为"tool"（函数调用消息标识）
            else if (message[0] == 't' && message[1] == 'o' && message[2] == 'o' && message[3] == 'l') {
                // 如果配置了处理函数调用消息，则调用函数处理函数
                if (s_rtc_message.msg_type & VOLC_RTC_MESSAGE_TYPE_FUNCTION_CALL) {
                    on_function_calling_message_received(root, (char *)s_rtc_message.message + 8);
                }
            } 
            else {  // 未知消息类型
                ESP_LOGE(TAG, "未知JSON消息: %s", (char *)s_rtc_message.message + 8);
            }
        } else {  // JSON解析失败
            ESP_LOGE(TAG, "解析JSON消息失败");
            ret = ESP_FAIL;
        }    
        cJSON_Delete(root);  // 释放JSON对象内存
    }
    return ret;
}