/**
 ****************************************************************************************************
 * @file        udp.c
 * @author      正点原子团队(ALIENTEK)
 * @version     V1.0
 * @date        2023-08-26
 * @brief       LWIP实验
 * @license     Copyright (c) 2020-2032, 广州市星翼电子科技有限公司
 ****************************************************************************************************
 * @attention
 *
 * 实验平台:正点原子 ESP32-S3 开发板
 * 在线视频:www.yuanzige.com
 * 技术论坛:www.openedv.com
 * 公司网址:www.alientek.com
 * 购买地址:openedv.taobao.com
 *
 ****************************************************************************************************
 */

#include "lwip_demo.h"
#include "led.h"

/* 需要自己设置远程IP地址 */
#define IP_ADDR   "192.168.2.253"
#define LWIP_DEMO_RX_BUFSIZE         100                        /* 最大接收数据长度 */
#define LWIP_DEMO_PORT               18805                       /* 连接的本地端口号 */
#define LWIP_SEND_THREAD_PRIO       ( tskIDLE_PRIORITY + 3 )    /* 发送数据线程优先级 */
#define PROTOCOL_LEN                 9                         /* 协议帧长度 00 11 03 30 00 00 00 00 BB (9字节) */
#define CMD_POSITION                 2                          /* 命令字节位置(0索引) */
// 原有宏定义保持不变，新增以下内容
#define LWIP_DEMO_PORT_18804         18804                      /* 新增：目标端口18804 */
static struct sockaddr_in dest_addr_18804;                       /* 新增：18804端口的远端地址结构体 */
#define LWIP_AUTO_SEND_INTERVAL_MS   10000                     /* 自动发送周期：1000ms（1秒/次，可修改） */
//static const uint8_t g_auto_send_data[] = {0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}; /* 固定发送数据 */
/* 接收数据缓冲区 */
uint8_t g_lwip_demo_recvbuf[LWIP_DEMO_RX_BUFSIZE]; 

/* 发送数据内容 */
uint8_t g_lwip_demo_sendbuf[] = "ALIENTEK DATA \r\n";
/* 数据发送标志位 */
uint8_t g_lwip_send_flag;
/* 数据接收标志位 */
uint8_t g_lwip_recv_flag;
/* 命令变量，用于LED控制 */
uint8_t cmd;
/* 上次接收的命令变量，用于去重 */
uint8_t last_cmd = 0xFF;  // 初始化为无效值
int g_sock = -1;
int g_lwip_connect_state = 0;
static void lwip_send_thread(void *arg);
static struct sockaddr_in dest_addr;            /* 远端地址 */
struct sockaddr_in g_local_info;
socklen_t g_sock_fd;                            /* 定义一个Socket接口 */

/**
 * @brief       发送数据线程
 * @param       无
 * @retval      无
 */
void lwip_data_send(void)
{
    xTaskCreate(lwip_send_thread, "lwip_send_thread", 4096, NULL, LWIP_SEND_THREAD_PRIO, NULL);
}

// /**
//  * @brief       自动发送线程（向192.168.1.10:18804周期性发送数据）
//  * @param       pvParameters : 传入参数（未用到）
//  * @retval      无
//  */
// static void lwip_auto_send_thread(void *pvParameters)
// {
//     pvParameters = pvParameters; // 消除未使用参数警告

//     while (1) // 线程循环，持续自动发送
//     {
//         // 仅当socket有效时才发送（避免初始化失败时报错）
//         if (g_sock_fd >= 0)
//         {
//             // 调用sendto发送数据到18804端口
//             ssize_t send_len = sendto(
//                 g_sock_fd,                          /* 共享原UDP socket句柄 */
//                 g_auto_send_data,                   /* 要发送的固定数据 */
//                 sizeof(g_auto_send_data),           /* 数据长度：9字节 */
//                 0,                                  /* 发送标志：默认0（常规发送） */
//                 (struct sockaddr*)&dest_addr_18804, /* 目标地址：192.168.1.10:18804 */
//                 sizeof(dest_addr_18804)             /* 地址结构体长度 */
//             );

//             // 打印发送结果（调试用，可按需删除）
//             if (send_len == sizeof(g_auto_send_data))
//             {
//                 printf("自动发送成功（192.168.1.10:18804）：");
//                 for (int i = 0; i < sizeof(g_auto_send_data); i++)
//                 {
//                     printf("%02X ", g_auto_send_data[i]);
//                 }
//                 printf("\r\n");
//             }
//             else if (send_len < 0)
//             {
//                 printf("自动发送失败（192.168.1.10:18804）！错误码：%d\r\n", errno);
//             }
//         }

//         // 按设定周期延时（控制发送频率，1000ms=1秒/次）
//         vTaskDelay(pdMS_TO_TICKS(LWIP_AUTO_SEND_INTERVAL_MS));
//     }
// }


/**
 * @brief       解析十六进制字符串为字节
 * @param       hex_str: 十六进制字符串(如"0A")
 * @retval      对应的字节值
 */
static uint8_t hex_str_to_byte(const char *hex_str)
{
    uint8_t result = 0;
    for (int i = 0; i < 2; i++) {
        char c = hex_str[i];
        if (c >= '0' && c <= '9') {
            result = (result << 4) | (c - '0');
        } else if (c >= 'A' && c <= 'F') {
            result = (result << 4) | (10 + c - 'A');
        } else if (c >= 'a' && c <= 'f') {
            result = (result << 4) | (10 + c - 'a');
        } else {
            return 0xFF; // 无效字符
        }
    }
    return result;
}

/**
 * @brief       处理接收到的命令
 * @param       cmd: 命令字节
 * @retval      无
 */
static void process_command(uint8_t cmd)
{
    switch(cmd)
    {
        case 0x00:
            printf("默认不显示\r\n");
           
           
            break;
case 0x01:
            printf("请向前行驶搜索车位...\r\n");
            
            break;
        case 0x02:
            printf("已找到车位，如需泊入请踩刹车\r\n");
            break;
        case 0x03:
            printf("请踩住刹车，并点击开始泊入\r\n");
           
            break;
        case 0x04:
            printf("泊车开始，请松开刹车和方向盘\r\n");
            break;
        case 0x05:
            printf("泊车中，请注意周围环境安全\r\n");
            break;
        case 0x06:
            printf("泊车已完成\r\n");
            break;
        case 0x07:
           
            printf("车辆距离障碍物太近，请停车\r\n");
            break;
        case 0x08:
            printf("泊车中，请松开刹车和方向盘\r\n");
            break;
        case 0x09:
            printf("请选择泊出方向\r\n");
            break;
        case 0x0A:
            printf("泊车失败\r\n");
            break;
        case 0x0B:
            printf("请注意溜车\r\n");
            break;
        case 0x0C:
            printf("请关闭前舱盖\r\n");
            break;
        case 0x0D:
            printf("请关闭后备箱\r\n");
            break;
        case 0x0E:
            printf("请关闭车门\r\n");
            break;
        case 0x0F:
            printf("请打开后视镜\r\n");
            break;
        case 0x10:
            printf("安全带未系\r\n");
            break;
        case 0x11:
            printf("车辆被人为干预\r\n");
            break;
        case 0x12:
            printf("泊车暂停(检测到障碍物，移除后继续泊车)\r\n");
            break;
        case 0x13:
            printf("请系好安全带，点击开始泊车\r\n");
            break;
        case 0x14:
            printf("超声波雷达故障\r\n");
            break;
        case 0x15:
            printf("车速过快，请降低车速后再搜索车位\r\n");
            break;
        case 0x16:
            printf("泊车暂停，检测到用户踩刹车，如要完成泊车，请点击继续泊车按钮\r\n");
            break;
        case 0x17:
            printf("泊车暂停，检测到用户踩油门，如要完成泊车，请点击继续泊车按钮\r\n");
            break;
        case 0x18:
            printf("泊车暂停，检测到充电口打开，如要完成泊车，请点击继续泊车按钮\r\n");
            break;
        case 0x19:
        case 0x1A:
        case 0x1B:
            printf("预留命令 0x%02X\r\n", cmd);
            break;
        default:
            printf("未知命令 0x%02X\r\n", cmd);
            break;
    }
}

/**
 * @brief       lwip_demo实验入口
 * @param       无
 * @retval      无
 */
void lwip_demo(void)
{
    char *tbuf;
    lwip_data_send();                                           /* 创建发送数据线程 */
    /* 远端参数设置 */
    dest_addr.sin_addr.s_addr = inet_addr(IP_ADDR);             /* 目标地址 */
    dest_addr.sin_family = AF_INET;
    dest_addr.sin_port = htons(LWIP_DEMO_PORT);                 /* 目标端口 */
    /* 新增：18804端口的远端地址初始化（目标IP：192.168.1.10，端口：18804） */
    // dest_addr_18804.sin_addr.s_addr = inet_addr(IP_ADDR);        /* 目标IP不变，仍为192.168.1.10 */
    // dest_addr_18804.sin_family = AF_INET;                       /* IPv4协议 */
    // dest_addr_18804.sin_port = htons(LWIP_DEMO_PORT_18804);      /* 端口转换为网络字节序（18804） */

    g_local_info.sin_family = AF_INET;                          /* IPv4地址 */
    g_local_info.sin_port = htons(LWIP_DEMO_PORT);              /* 设置端口号 */
    g_local_info.sin_addr.s_addr = htons(INADDR_ANY);           /* 设置本地IP地址 */

    // xTaskCreate(
    //     lwip_auto_send_thread,       /* 线程函数 */
    //     "lwip_auto_send_thread",     /* 线程名称（调试用） */
    //     4096,                        /* 线程栈大小（与原线程一致） */
    //     NULL,                        /* 传入参数（无） */
    //     LWIP_SEND_THREAD_PRIO - 1,   /* 优先级：比原发送线程低1，避免资源竞争 */
    //     NULL                         /* 线程句柄（无需保存，可填NULL） */
    // );

    // 后续socket创建、绑定等原有代码（保持不变）...
    g_sock_fd = socket(AF_INET, SOCK_DGRAM, 0);                 
    if (g_sock_fd < 0) { printf("socket创建失败！\n"); return; }

    //     // 新增：设置socket为非阻塞模式
    // int flags = fcntl(g_sock_fd, F_GETFL, 0);  // 获取当前socket状态
    // if (fcntl(g_sock_fd, F_SETFL, flags | O_NONBLOCK) < 0) {    // 开启非阻塞
    //     printf("设置非阻塞模式失败！\n");
    //     close(g_sock_fd);
    //     return;
    // }


    // 新增：设置UDP接收超时（50ms），避免recv()永久阻塞
    struct timeval timeout;
    timeout.tv_sec = 0;        // 秒
    timeout.tv_usec = 50000;   // 微秒（50ms）
    if (setsockopt(g_sock_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0) {
        printf("设置recv超时失败！\n");
    }

    tbuf = malloc(200);                                         /* 申请内存 */
    sprintf((char *)tbuf, "Port:%d", LWIP_DEMO_PORT);           /* 客户端端口号 */
    free(tbuf);

    /* 建立绑定 + 错误判断 */
    if (bind(g_sock_fd, (struct sockaddr *)&g_local_info, sizeof(g_local_info)) < 0) {
        printf("端口绑定失败！\n");
        close(g_sock_fd);  // 绑定失败关闭socket
        return;
    }

while (1)
    {
        // 注意：不再在每次循环开始时重置接收标志位
        // g_lwip_recv_flag &= ~LWIP_RECV_DATA; // 清除接收标志位
        memset(g_lwip_demo_recvbuf, 0, sizeof(g_lwip_demo_recvbuf));
       // 接收UDP数据
        ssize_t len = recv(g_sock_fd, (void *)g_lwip_demo_recvbuf, sizeof(g_lwip_demo_recvbuf)-1,0);
        
        if (len > 0) {
            g_lwip_demo_recvbuf[len] = '\0'; // 添加字符串结束符
            printf("收到数据:  ");

            for(int i=0; i<len; i++) {
                printf("%02X ", g_lwip_demo_recvbuf[i]);

            }
            printf("\r\n");

        // 检查数据长度是否符合协议要求
            if (len == PROTOCOL_LEN) {
                // 检查ID是否为00
                if (g_lwip_demo_recvbuf[0] == 0x00) {
                    // 直接使用命令字节（原始字节数据）
                    uint8_t temp_cmd = g_lwip_demo_recvbuf[CMD_POSITION];
                    process_command(temp_cmd); // 处理命令
                    // 只有当命令发生变化时才设置标志位和更新命令
                    if (temp_cmd != last_cmd) {
                        g_lwip_recv_flag |= LWIP_RECV_DATA; // 设置接收标志
                        cmd = temp_cmd; // 将命令值保存到全局变量
                        last_cmd = temp_cmd; // 更新上次命令
                        printf("命令变化，设置接收标志和更新命令: 0x%02X\r\n", temp_cmd);
                    } else {
                        printf("命令未变化，忽略处理: 0x%02X\r\n", temp_cmd);
                    }
                } else {
                    printf("收到非ID 00的数据，忽略处理\r\n");
                }
            } else {
                printf("数据长度不符，期望 %d, 实际 %d\r\n", PROTOCOL_LEN, (int)len);
            }
        }
        else if (len == 0) {
            // 连接关闭
            printf("UDP连接关闭\r\n");
        }
        else {
            // 接收超时或出错，但不阻塞
            // 继续处理其他任务
        }
       // printf("%d你好请问请问123\r\n",len);
        
        // 缩短延时，提高响应速度
        vTaskDelay(1); // 从10ms缩短到2ms
    }
}

/**
 * @brief       发送数据线程函数
 * @param       pvParameters : 传入参数(未用到)
 * @retval      无
 */
void lwip_send_thread(void *pvParameters)
{
    pvParameters = pvParameters;

    while (1)
    {
        if ((g_lwip_send_flag & LWIP_SEND_DATA) == LWIP_SEND_DATA)      /* 有数据要发送 */
        {
            printf("send\r\n");
            sendto(g_sock_fd,                                           /* scoket */
                  (char *)g_lwip_demo_sendbuf,                          /* 发送的数据 */
                  sizeof(g_lwip_demo_sendbuf), 0,                       /* 发送的数据大小 */
                  (struct sockaddr *)&dest_addr,                        /* 接收端地址信息 */ 
                  sizeof(dest_addr));                                   /* 接收端地址信息大小 */

            g_lwip_send_flag &= ~LWIP_SEND_DATA;
        }
        
        vTaskDelay(100);
   }
}




// void led_demo(void)
// {
//     // // 固定发送数据：00 01 00 00 00 00 00 00 00（9字节，与PROTOCOL_LEN一致）
//     // static uint8_t send_data_key1[] = {0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
//     // static uint8_t key_state = 0; // 按键防抖状态
    
//     // // 检测按键输入（使用现有扫描函数，无需额外定义）
//     // uint8_t key = xl9555_key_scan(0);

//     // // 按键防抖处理：仅在按键首次按下时触发发送
//     // if (key == KEY1_PRES && key_state == 0) {
//     //     key_state = 1; // 标记按键已按下，防止连续触发
        
//     //     // 1. 打印发送日志（方便调试，确认目标端口和数据）
//     //     printf("KEY1按下，向 192.168.1.10:%d 发送数据：", LWIP_DEMO_PORT_18804);
//     //     for(int i=0; i<sizeof(send_data_key1); i++) {
//     //         printf("%02X ", send_data_key1[i]);
//     //     }
//     //     printf("\r\n");
        
//     //     // 2. 直接调用sendto发送（不依赖原发送标志，避免与18805端口发送冲突）
//     //     ssize_t send_len = sendto(
//     //         g_sock_fd,                          /* 现有UDP socket（复用，无需新建） */
//     //         send_data_key1,                     /* 待发送的9字节数据 */
//     //         sizeof(send_data_key1),             /* 数据长度：9字节 */
//     //         0,                                  /* 标志位：默认0 */
//     //         (struct sockaddr*)&dest_addr_18804, /* 目标地址：192.168.1.10:18804 */
//     //         sizeof(dest_addr_18804)             /* 地址结构体长度 */
//     //     );
        
//     //     // 3. 检查发送结果（调试用）
//     //     if (send_len < 0) {
//     //         printf("发送失败！错误码：%d\r\n", errno);
//     //     } else if (send_len == sizeof(send_data_key1)) {
//     //         printf("发送成功！共发送 %d 字节\r\n", send_len);
//     //     }
//     // } else if (key == 0) { // 按键释放，重置状态
//     //     key_state = 0;
//     // }
    
//     /* 检查是否有接收到的数据 */
//     if((g_lwip_recv_flag & LWIP_RECV_DATA) == LWIP_RECV_DATA)
//     {
//         /* 根据接收到的命令控制LED */
//         // 从协议中提取命令字节（位置2，即第3个字节）
//         // 假设协议格式为：00 11 03 30 00 00 00 00 BB (共10字节，每个字节用空格分隔)
//         // 命令位置为索引2（从0开始计数）
//         if(cmd == 0x01)
//         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/1.avi", (uint8_t*)"0:/MUSIC/1.wav");
//             LED(1);  // 请向前行驶搜索车位
//         }
//         else if(cmd == 0x02)
//         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/2.avi", (uint8_t*)"0:/MUSIC/2.wav");
//             LED(1);  // 已找到车位，如需泊入请踩刹车
//         }
//         else if(cmd == 0x03)
//         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/3.avi", (uint8_t*)"0:/MUSIC/3.wav");
//             LED(1);  // 请踩住刹车，并点击开始泊入
//         }
//         else if(cmd == 0x04)         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/3.avi", (uint8_t*)"0:/MUSIC/4.wav");
//             LED(1);  // 泊车开始，请松开刹车和方向盘
//         }
//         else if(cmd == 0x05)         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/3.avi", (uint8_t*)"0:/MUSIC/5.wav");
//             LED(1);  // 泊车中，请注意周围环境安全
//         }        
//         else if(cmd == 0x06)
//         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/1.avi", (uint8_t*)"0:/MUSIC/6.wav");
//             LED(1);  // 泊车已完成
//         }
//         else if(cmd == 0x07)
//         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/1.avi", (uint8_t*)"0:/MUSIC/7.wav");
//             LED(1);  // 车辆距离障碍物太近，请停车
//         } 
//         else if(cmd == 0x08)         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/3.avi", (uint8_t*)"0:/MUSIC/8.wav");
//             LED(1);  // 泊车中，请松开刹车和方向盘
//         }        
//         else if(cmd == 0x09) 
//         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/1.avi", (uint8_t*)"0:/MUSIC/9.wav");
//             LED(1);  //请选择泊出方向
//         } 
//         else if(cmd == 0x0B) LED(1);  // 请注意溜车
//         else if(cmd == 0x0C) LED(1);  // 请关闭前舱盖
//         else if(cmd == 0x0D) LED(1);  // 请关闭后备箱
//         else if(cmd == 0x0E) LED(1);  // 请关闭车门
//         else if(cmd == 0x0F) LED(1);  // 请打开后视镜
//         else if(cmd == 0x10)
//         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/1.avi", (uint8_t*)"0:/MUSIC/10.wav");
//             LED(1);  // 安全带未系
//         } 
//         else if(cmd == 0x11) LED(1);  // 车辆被人为干预
//         else if(cmd == 0x12) LED(1);  // 泊车暂停(检测到障碍物，移除后继续泊车)
//         else if(cmd == 0x13) 
//         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/2.avi", (uint8_t*)"0:/MUSIC/13.wav");
//             LED(0);  // 请系好安全带，点击开始泊车
//         }
//         else if(cmd == 0x14) LED(1);  // 超声波雷达故障
//         else if(cmd == 0x15)
//         {
//             video_audio_sync_play((uint8_t*)"0:/VIDEO/3.avi", (uint8_t*)"0:/MUSIC/15.wav");
//             LED(1);  // 车速过快，请降低车速后再搜索车位
//         }
//         else if(cmd == 0x16) LED(1);  // 泊车暂停，检测到用户踩刹车
//         else if(cmd == 0x17) LED(1);  // 泊车暂停，检测到用户踩油门
//         else if(cmd == 0x18) LED(1);  // 泊车暂停，检测到充电口打开
//         else if(cmd == 0x19) LED(1);  // 预留命令
//         else if(cmd == 0x1A) LED(1);  // 预留命令
//         else if(cmd == 0x1B) LED(1);  // 预留命令
//         else LED(0);  // 其他命令熄灭LED

//         /* 清除接收数据标志位 */
//         g_lwip_recv_flag &= ~LWIP_RECV_DATA;
//     }
    
//     vTaskDelay(20);
// }

void led_demo(void)
{
    /* 检查是否有接收到的数据 */
    if((g_lwip_recv_flag & LWIP_RECV_DATA) == LWIP_RECV_DATA)
    {
        /* 根据接收到的数据控制LED */
        if( cmd == 0x02)
        {
            LED0(1);  /* 点亮LED */
            
            // 从全局缓冲区播放音视频数据
           // ESP_LOGI("VIDEO", "Starting playback from pre-loaded PSRAM buffers");
          // video_audio_sync_play((uint8_t*)"0:/VIDEO/1.avi", (uint8_t*)"0:/MUSIC/1.wav");
        }
        else if(cmd== 0x03)
        {
            LED0(0);  /* 熄灭LED */
           // video_audio_sync_play((uint8_t*)"0:/VIDEO/2.avi", (uint8_t*)"0:/MUSIC/2.wav");
        }
            
        /* 清除接收数据标志位 */
        g_lwip_recv_flag &= ~LWIP_RECV_DATA;
    }
    
    vTaskDelay(20);
}
