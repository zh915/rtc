/* 火山实时通信(volc rtc)示例代码

   本示例代码属于公共领域（或根据您的选择，采用CC0许可）。

   在法律要求或书面协议另有规定之前，
   本软件按"原样"分发，不提供任何形式的担保或条件，
   无论是明示的还是暗示的。
*/
 
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>

#include "freertos/idf_additions.h"  // FreeRTOS相关扩展
#include "nvs_flash.h"               // 非易失性存储闪存操作
#include "esp_event.h"               // ESP事件处理
#include "esp_netif.h"               // 网络接口
#include "esp_netif_sntp.h"          // 网络时间协议
#include "esp_log.h"                 // 日志输出
#include "esp_timer.h"               // ESP定时器

// LWIP相关头文件
#include "esp_eth.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "lwip/ip4_addr.h"

#include "audio_sys.h"               // 音频系统
#include "audio_thread.h"            // 音频线程
#include "esp_peripherals.h"         // ESP外设
#include "periph_wifi.h"             // WiFi外设
#include "periph_spiffs.h"           // SPIFFS文件系统外设
#include "periph_sdcard.h"           // SD卡外设
#include "audio_mem.h"               // 音频内存管理
#include "board.h"                   // 开发板相关

#include "volc_rtc.h"                // 火山实时通信库

#include "led.h"                     // LED驱动
#include "es8388.h"                  // ES8388音频编解码器驱动

#include "xl9555.h"                  // XL9555驱动
#include "i2c_bus_init.h"            // I2C总线初始化
#include "lwip_demo.h"

#include "spilcd.h"                  // SPI LCD驱动
#include "my_spi.h"                  // 自定义SPI操作

//#define ENABLE_TASK_MONITOR  // 启用任务监控（默认注释掉）

static char *TAG = "main";  // 日志标签

/******************************************************************************************************/
/*FreeRTOS配置*/
/* LED_TASK 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
// #define LED_TASK_PRIO           10          /* 任务优先级 */
// #define LED_STK_SIZE            2048        /* 任务堆栈大小 */
// TaskHandle_t LEDTask_Handler;               /* 任务句柄 */
// void led_task(void *pvParameters);          /* 任务函数 */

/* KEY_TASK 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define KEY_TASK_PRIO           11          /* 任务优先级 */
#define KEY_STK_SIZE            2048        /* 任务堆栈大小 */
TaskHandle_t KEYTask_Handler;               /* 任务句柄 */
void key_task(void *pvParameters);          /* 任务函数 */

/* LED_DEMO_TASK 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define LED_DEMO_TASK_PRIO      12          /* 任务优先级 */
#define LED_DEMO_STK_SIZE       2048        /* 任务堆栈大小 */
TaskHandle_t LEDDemoTask_Handler;           /* 任务句柄 */
void led_demo_task(void *pvParameters);     /* 任务函数 */

/* LWIP_DEMO_TASK 任务 配置
 * 包括: 任务句柄 任务优先级 堆栈大小 创建任务
 */
#define LWIP_DEMO_TASK_PRIO     13          /* 任务优先级 */
#define LWIP_DEMO_STK_SIZE      4096        /* 任务堆栈大小 */
TaskHandle_t LwipDemoTask_Handler;          /* 任务句柄 */
void lwip_demo_task(void *pvParameters);    /* 任务函数 */

static portMUX_TYPE my_spinlock = portMUX_INITIALIZER_UNLOCKED; /* 自旋锁 */


#if defined(ENABLE_TASK_MONITOR)
// 任务监控函数：定期打印系统状态和内存信息
static void monitor_task(void *arg)
{
    while (1) {
        audio_sys_get_real_time_stats();  // 获取音频系统实时状态
        AUDIO_MEM_SHOW(TAG);              // 显示音频内存使用情况
        vTaskDelay(10000 / portTICK_RATE_MS);  // 每10秒执行一次
    }
}
#endif

// 应用程序主函数
void app_main()
{
    
    // 初始化非易失性存储(NVS)
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // NVS分区被截断或版本不匹配，需要擦除后重新初始化
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);  // 检查初始化结果
    ESP_ERROR_CHECK(esp_netif_init());  // 初始化网络接口

    ESP_LOGI(TAG, "初始化开发板外设");
    esp_periph_config_t periph_cfg = DEFAULT_ESP_PERIPH_SET_CONFIG();  // 使用默认外设配置
    esp_periph_set_handle_t set = esp_periph_set_init(&periph_cfg);    // 初始化外设集合
    

#if CONFIG_ENABLE_RECORDER_DEBUG
    // 初始化SD卡外设（仅在启用录音调试时）
    audio_board_sdcard_init(set, SD_MODE_1_LINE);
#endif

    // 配置SPIFFS文件系统
    periph_spiffs_cfg_t spiffs_cfg = {
        .root = "/spiffs",               // 挂载点
        .partition_label = "spiffs_data",// 分区标签
        .max_files = 5,                  // 最大打开文件数
        .format_if_mount_failed = true}; // 挂载失败时格式化
    esp_periph_handle_t spiffs_handle = periph_spiffs_init(&spiffs_cfg);  // 初始化SPIFFS
    esp_periph_start(set, spiffs_handle);  // 启动SPIFFS外设

    // 等待SPIFFS挂载完成
    while (!periph_spiffs_is_mounted(spiffs_handle)) {
        vTaskDelay(500 / portTICK_PERIOD_MS);  // 每500ms检查一次
    }


    // 配置WiFi
    periph_wifi_cfg_t wifi_cfg = {
        .wifi_config.sta.ssid = CONFIG_WIFI_SSID,     // WiFi名称（从配置中获取）
        .wifi_config.sta.password = CONFIG_WIFI_PASSWORD,  // WiFi密码（从配置中获取）
    };

    esp_periph_handle_t wifi_handle = periph_wifi_init(&wifi_cfg);  // 初始化WiFi外设
    esp_periph_start(set, wifi_handle);  // 启动WiFi外设
    
 // 等待WiFi初始化完成，然后配置静态IP
    //vTaskDelay(pdMS_TO_TICKS(100));  // 给系统一些时间初始化网络接口
    
    // // 获取网络接口并配置静态IP
    // esp_netif_t *sta_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    // if (sta_netif == NULL) {
    //     // 如果第一次获取失败，尝试其他方法
    //     sta_netif = esp_netif_next(NULL);  // 获取第一个网络接口
    //     ESP_LOGI(TAG, "使用备用方法获取网络接口");
    // }
    
    // if (sta_netif) {
    //     ESP_LOGI(TAG, "成功获取网络接口");
        
    //     // 停止DHCP客户端
    //     esp_err_t ret = esp_netif_dhcpc_stop(sta_netif);
    //     if (ret == ESP_OK) {
    //         ESP_LOGI(TAG, "DHCP客户端已停止");
    //     } else {
    //         ESP_LOGW(TAG, "停止DHCP失败: %s (可能已经停止)", esp_err_to_name(ret));
    //     }
        
    //     // 设置静态IP配置
    //     esp_netif_ip_info_t ip_info;
    //     IP4_ADDR(&ip_info.ip, 192, 168, 1, 91);
    //     IP4_ADDR(&ip_info.gw, 192, 168, 1, 1);
    //     IP4_ADDR(&ip_info.netmask, 255, 255, 255, 0);
        
    //     ret = esp_netif_set_ip_info(sta_netif, &ip_info);
    //     if (ret == ESP_OK) {
    //         ESP_LOGI(TAG, "静态IP配置成功: 192.168.1.91"); 
    //     } else {
    //         ESP_LOGE(TAG, "设置静态IP失败: %s", esp_err_to_name(ret));
    //     }
    // } else {
    //     ESP_LOGE(TAG, "无法获取网络接口，将使用DHCP");
    // }
    periph_wifi_wait_for_connected(wifi_handle, portMAX_DELAY);  // 等待WiFi连接成功

//     if (sta_netif) {
//     esp_netif_ip_info_t ip_info;
//     esp_netif_get_ip_info(sta_netif, &ip_info);
//     ESP_LOGI(TAG, "当前IP: " IPSTR, IP2STR(&ip_info.ip));
//     ESP_LOGI(TAG, "当前网关: " IPSTR, IP2STR(&ip_info.gw));
//     ESP_LOGI(TAG, "当前掩码: " IPSTR, IP2STR(&ip_info.netmask));
// }

    // 配置并初始化SNTP（网络时间协议）
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");  // 使用默认NTP服务器
    esp_netif_sntp_init(&config);

    // 等待系统时间同步完成
    int retry = 0;
    const int retry_count = 5;  // 最大重试次数
    while (esp_netif_sntp_sync_wait(1000 / portTICK_PERIOD_MS) == ESP_ERR_TIMEOUT && ++retry < retry_count) {
        ESP_LOGI(TAG, "等待系统时间同步... (%d/%d)", retry, retry_count);
    }
    // 设置时区为中国标准时间
    time_t now = 0;
    struct tm timeinfo = { 0 };
    setenv("TZ", "CST-8", 1);  // 设置时区（CST-8表示UTC+8）
    tzset();  // 应用时区设置
    localtime_r(&now, &timeinfo);  // 更新本地时间

    // 初始化音频开发板
    audio_board_handle_t board_handle = audio_board_init();
    // 启动音频编解码器（同时支持输入和输出模式）
     audio_hal_ctrl_codec(board_handle->audio_hal, AUDIO_HAL_CODEC_MODE_BOTH, AUDIO_HAL_CTRL_START);
    // es8388_set_voice_volume(100);
    audio_hal_set_volume(board_handle->audio_hal, 20);  // 设置音量为80（0-100）
    //      int current_volume;
    //  audio_hal_get_volume(board_handle->audio_hal, &current_volume);
#if defined(ENABLE_TASK_MONITOR)
    // 创建任务监控线程
    audio_thread_create(NULL, "monitor_task", monitor_task, NULL, 5 * 1024, 13, true, 0);
#endif
    spilcd_clear(WHITE);   
    spilcd_show_string(10, 10, 200, 30, 16, "Hello ESP32-S3", RED);
    led_init();  /* 初始化LED */

    taskENTER_CRITICAL(&my_spinlock);
    /* key任务 */
    xTaskCreate((TaskFunction_t )key_task,
                (const char *   )"key_task",
                (uint16_t       )KEY_STK_SIZE,
                (void *         )NULL,
                (UBaseType_t    )KEY_TASK_PRIO,
                (TaskHandle_t * )&KEYTask_Handler);

    // /* LED测试任务 */
    // xTaskCreate((TaskFunction_t )led_task,
    //             (const char*    )"led_task",
    //             (uint16_t       )LED_STK_SIZE,
    //             (void*          )NULL,
    //             (UBaseType_t    )LED_TASK_PRIO,
    //             (TaskHandle_t*  )&LEDTask_Handler);
                
    /* LED Demo任务 */
    xTaskCreate((TaskFunction_t )led_demo_task,
                (const char*    )"led_demo_task",
                (uint16_t       )LED_DEMO_STK_SIZE,
                (void*          )NULL,
                (UBaseType_t    )LED_DEMO_TASK_PRIO,
                (TaskHandle_t*  )&LEDDemoTask_Handler);
                
    /* LWIP Demo任务 */
    xTaskCreate((TaskFunction_t )lwip_demo_task,
                (const char*    )"lwip_demo_task",
                (uint16_t       )LWIP_DEMO_STK_SIZE,
                (void*          )NULL,
                (UBaseType_t    )LWIP_DEMO_TASK_PRIO,
                (TaskHandle_t*  )&LwipDemoTask_Handler);
    taskEXIT_CRITICAL(&my_spinlock);

    //     // 1. 初始化I2C和ES8388
    // esp_err_t ret = es8388_init(NULL);  // 假设已实现初始化函数
    // if (ret != ESP_OK) {
    //     ESP_LOGE("ES8388", "初始化失败");
    //     return;
    // }

    // 2. 调用es8388_read_all()读取所有寄存器
    ESP_LOGI("ES8388", "开始读取所有寄存器...");
  //  es8388_read_all();  // 直接调用，日志会通过ESP_LOGI输出


    // 启动火山实时通信应用
    volc_rtc_app_startup();
}


/**
 * @brief       key_task
 * @param       pvParameters : 传入参数(未用到)
 * @retval      无
 */
void key_task(void *pvParameters)
{
    pvParameters = pvParameters;
    
    uint8_t key;
  
    while (1)
    {
        key = xl9555_key_scan(0);

        if (KEY0_PRES == key)
        {
            g_lwip_send_flag |= LWIP_SEND_DATA; /* 标记LWIP有数据要发送 */
        }
        
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

// /**
//  * @brief       系统再运行
//  * @param       pvParameters : 传入参数(未用到)
//  * @retval      无
//  */
// void led_task(void *pvParameters)
// {
//     pvParameters = pvParameters;

//     while (1)
//     {
//         LED0_TOGGLE();
//         vTaskDelay(pdMS_TO_TICKS(500));
//     }
// }

/**
 * @brief       LED Demo任务
 * @param       pvParameters : 传入参数(未用到)
 * @retval      无
 */
void led_demo_task(void *pvParameters)
{
    pvParameters = pvParameters;

    while (1)
    {
        led_demo();  /* 调用lwip_demo中的LED控制函数 */
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

/**
 * @brief       LWIP Demo任务
 * @param       pvParameters : 传入参数(未用到)
 * @retval      无
 */
void lwip_demo_task(void *pvParameters)
{
    pvParameters = pvParameters;

    lwip_demo();  /* 调用lwip_demo函数 */
}
