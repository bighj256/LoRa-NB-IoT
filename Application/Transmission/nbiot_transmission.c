#include "nbiot_transmission.h"

#define NBIOT_MQTT_SOCKET_ID         0
#define NBIOT_MQTT_HOST              "122.51.36.76"
#define NBIOT_MQTT_PORT              1883
#define NBIOT_MQTT_CLIENT_ID         "myClient123"
#define NBIOT_MQTT_USERNAME          "user1"
#define NBIOT_MQTT_PASSWORD          "pass123"
#define NBIOT_ATTACH_TIMEOUT_MS      20000U
#define NBIOT_RECONNECT_INTERVAL_MS  15000U
#define NBIOT_SEND_FAIL_THRESHOLD    3U

static uint8_t s_send_fail_count = 0;
static uint8_t s_fast_reconn_fails = 0;
static uint32_t s_last_reconn_ms = 0;
static uint8_t s_reconn_attempted = 0;

static uint8_t nbiot_startup(uint32_t baudrate);
static uint8_t nbiot_mqtt_reconnect_fast(void);

uint8_t transmission_nbiot_init(void)
{
    uint8_t ret = nbiot_startup(115200);
    oled_clear(&oled);
    s_last_reconn_ms = get_ms();
    s_reconn_attempted = 1;
    if (ret == NBIOT_EOK)
    {
        s_send_fail_count = 0;
        s_fast_reconn_fails = 0;
        return TRANS_OK;
    }
    g_nb_mqtt_connected = 0;
    return TRANS_ERROR;
}

/**
 * @brief   维护 NB-IoT MQTT 连接（掉线或连续发送失败时按节流周期自动重连）
 * @retval  TRANS_NO_DATA : 当前在线，无需重连
 *          TRANS_BUSY    : 处于重连冷却期，暂不动作
 *          TRANS_OK      : 本次重连成功
 *          TRANS_ERROR   : 本次重连失败
 */
uint8_t transmission_nbiot_maintain(void)
{
    uint32_t now = get_ms();
    uint8_t ret;

    if (g_nb_mqtt_connected && s_send_fail_count < NBIOT_SEND_FAIL_THRESHOLD)
    {
        return TRANS_NO_DATA;
    }

    if (s_reconn_attempted && (now - s_last_reconn_ms < NBIOT_RECONNECT_INTERVAL_MS))
    {
        return TRANS_BUSY;
    }

    s_last_reconn_ms = now;
    s_reconn_attempted = 1;

    oled_clear(&oled);
    oled_set_pen(&oled, PEN_COLOR_WHITE, 1);
    oled_set_brush(&oled, PEN_COLOR_TRANSPARENT);
    oled_set_cursor(&oled, 12, 36);
    oled_draw_string(&oled, "NB Reconn...");
    oled_send_buffer(&oled);

    if (s_fast_reconn_fails < 2)
    {
        ret = nbiot_mqtt_reconnect_fast();
        if (ret != NBIOT_EOK)
        {
            s_fast_reconn_fails++;
        }
    }
    else
    {
        /* 快速重连连续失败 2 次后，执行完整硬复位 + 重新附着 */
        s_fast_reconn_fails = 0;
        ret = nbiot_startup(115200);
    }

    oled_clear(&oled);
    oled_send_buffer(&oled);

    if (ret == NBIOT_EOK)
    {
        s_send_fail_count = 0;
        s_fast_reconn_fails = 0;
        return TRANS_OK;
    }

    g_nb_mqtt_connected = 0;
    return TRANS_ERROR;
}

uint8_t transmission_nbiot_send(const sensor_data_t *data)
{
    char json_buf[256];
    int len;
    uint8_t ret_nbiot;

    // 增加静态变量，每次发送累加，避免 QoS=1 队列塞满导致的超时
    static uint16_t s_mqtt_msgid = 1;

    if (!data->data_valid)
        return TRANS_NO_DATA;

    /* 已确认断链时直接返回失败，避免无意义阻塞 5s 等待 AT 超时 */
    if (!g_nb_mqtt_connected)
    {
        if (s_send_fail_count < NBIOT_SEND_FAIL_THRESHOLD)
            s_send_fail_count++;
        return TRANS_ERROR;
    }

    // 1. 生成原始 JSON 字符串
    len = pack_json(data, json_buf, sizeof(json_buf));
    if (len == -1)
        return TRANS_ERROR;

    // 2. 直接使用原始 JSON 字符串发送
    uint8_t nb_ret = nbiot_mqtt_publish(NBIOT_MQTT_SOCKET_ID, s_mqtt_msgid, 1, 0,
                                        "farm/sensor/collect", json_buf);

    // 4. 发送完毕后更新 msgid，限定在 1 ~ 65535 范围内
    s_mqtt_msgid++;
    if (s_mqtt_msgid == 0)
    {
        s_mqtt_msgid = 1;
    }

    /* 根据 NB-IoT 发送结果映射错误码并累计连续失败次数 */
    switch (nb_ret)
    {
    case NBIOT_EOK:
        s_send_fail_count = 0;
        s_fast_reconn_fails = 0;
        ret_nbiot = TRANS_OK;
        break;
    case NBIOT_TIMEOUT:
        if (s_send_fail_count < NBIOT_SEND_FAIL_THRESHOLD)
            s_send_fail_count++;
        ret_nbiot = TRANS_BUSY;
        break;
    default:
        if (s_send_fail_count < NBIOT_SEND_FAIL_THRESHOLD)
            s_send_fail_count++;
        ret_nbiot = TRANS_ERROR;
        break;
    }

    return ret_nbiot;
}

uint8_t transmission_nbiot_receive(sensor_data_t *out_data)
{
    /* ----- NB-IoT MQTT 接收 ----- */
    nbiot_mqtt_recv_t mqtt_msg;
    if (nbiot_mqtt_recv(&mqtt_msg) == NBIOT_EOK)
    {
        // 解析 MQTT payload 中的 JSON（前提是 payload 是字符串格式）
        if(!unpack_json(mqtt_msg.payload, out_data))
        {
            return TRANS_RECV_PARSE_ERROR;
        }
        else
        {
            return TRANS_RECV_OK;
        }
    }

    return TRANS_RECV_NO_DATA;
}

nbiot_status_t transmission_nbiot_get_status(void)
{
    nbiot_status_t status;
    static int8_t cached_rssi = -1;
    static uint32_t last_csq_time = 0;
    static uint8_t first_call = 1; // 新增：首次运行标志
    uint32_t now = get_ms();

    status.connected = g_nb_mqtt_connected;
    status.csq = cached_rssi;

    // 逻辑：如果是首次运行，或者时间差 >= 10000ms，就触发
    if (first_call || (now - last_csq_time >= 10000))
    {
        first_call = 0; // 触发后立刻清除标志

        nbiot_csq_t csq;
        if (nbiot_get_csq(&csq) == NBIOT_EOK)
        {
            cached_rssi = csq.rssi;
        }
        else
        {
            cached_rssi = -1;
        }
        last_csq_time = now;
        status.csq = cached_rssi;
    }
    return status;
}

static uint8_t nbiot_mqtt_reconnect_fast(void)
{
    uint8_t ret;

    /* 1. 尝试关闭残留 socket（即使已关闭也继续） */
    nbiot_mqtt_close(NBIOT_MQTT_SOCKET_ID);
    g_nb_mqtt_connected = 0;

    /* 2. 确认网络仍处于附着状态，若已掉附着则重新等待附着 */
    if (nbiot_is_attached() != NBIOT_EOK)
    {
        ret = nbiot_wait_attached(15000U);
        if (ret != NBIOT_EOK)
            return ret;
    }

    /* 3. 重新建立 TCP/MQTT 会话并订阅控制主题 */
    ret = nbiot_mqtt_open(NBIOT_MQTT_SOCKET_ID, NBIOT_MQTT_HOST, NBIOT_MQTT_PORT);
    if (ret != NBIOT_EOK)
        return ret;

    ret = nbiot_mqtt_connect(NBIOT_MQTT_SOCKET_ID, NBIOT_MQTT_CLIENT_ID,
                             NBIOT_MQTT_USERNAME, NBIOT_MQTT_PASSWORD);
    if (ret != NBIOT_EOK)
        return ret;

    ret = nbiot_mqtt_subscribe(NBIOT_MQTT_SOCKET_ID, 1, CONTROL_MQTT_TOPIC, 1);
    if (ret != NBIOT_EOK)
    {
        nbiot_mqtt_close(NBIOT_MQTT_SOCKET_ID);
        g_nb_mqtt_connected = 0;
        return ret;
    }

    return NBIOT_EOK;
}

static uint8_t nbiot_startup(uint32_t baudrate)
{
    uint8_t ret;
    nbiot_csq_t csq;

    g_nb_mqtt_connected = 0;

    /* 显示标题 */
    oled_clear(&oled);
    oled_set_pen(&oled, PEN_COLOR_WHITE, 1);      /* 设置白画笔 */
    oled_set_brush(&oled, PEN_COLOR_TRANSPARENT); /* 透明画刷 */
    oled_set_cursor(&oled, 0, 25);
    oled_draw_string(&oled, "*******************");
    oled_set_cursor(&oled, 0, 40);
    oled_draw_string(&oled, "<<<   NB-IoT   >>>");
    oled_set_cursor(&oled, 0, 55);
    oled_draw_string(&oled, "*******************");
    oled_send_buffer(&oled); // 立即显示
    delay_ms(500);           // 保留必要延时

    // 1. 模块硬件初始化 + AT 测试 + 关闭回显
    ret = nbiot_init(baudrate);
    if (ret != NBIOT_EOK)
    {
        oled_clear(&oled);
        oled_set_cursor(&oled, 30, 40);
        oled_draw_string(&oled, "NB err!");
        oled_send_buffer(&oled);
        return ret;
    }
    oled_clear(&oled); // 清屏，准备显示进度
    oled_set_cursor(&oled, 30, 40);
    oled_draw_string(&oled, "NB OK!");
    oled_send_buffer(&oled); // 立即刷新

    // 2. 附着网络并轮询 AT+CGATT? 确认附着完成（最长 20 秒）
    ret = nbiot_wait_attached(NBIOT_ATTACH_TIMEOUT_MS);
    if (ret != NBIOT_EOK)
    {
        oled_clear(&oled);
        oled_set_cursor(&oled, 16, 40);
        oled_draw_string(&oled, "Attach fail!");
        oled_send_buffer(&oled);
        return ret;
    }
    oled_clear(&oled);
    oled_set_cursor(&oled, 0, 12);
    oled_draw_string(&oled, "Attached");
    oled_send_buffer(&oled);

    // 3. 查询信号质量
    nbiot_get_csq(&csq);
    oled_set_cursor(&oled, 0, 24);
    oled_printf(&oled, "CSQ:%d,%d", csq.rssi, csq.ber);
    oled_send_buffer(&oled);

    // 4. 打开 MQTT 连接（socket）
    ret = nbiot_mqtt_open(NBIOT_MQTT_SOCKET_ID, NBIOT_MQTT_HOST, NBIOT_MQTT_PORT);
    if (ret != NBIOT_EOK)
    {
        oled_clear(&oled);
        oled_set_cursor(&oled, 10, 20);
        oled_draw_string(&oled, "MQTT open fail");
        oled_send_buffer(&oled);
        return ret;
    }
    oled_set_cursor(&oled, 0, 36);
    oled_draw_string(&oled, "MQTT open OK");
    oled_send_buffer(&oled);

    // 5. MQTT 连接
    ret = nbiot_mqtt_connect(NBIOT_MQTT_SOCKET_ID, NBIOT_MQTT_CLIENT_ID,
                             NBIOT_MQTT_USERNAME, NBIOT_MQTT_PASSWORD);
    if (ret != NBIOT_EOK)
    {
        oled_clear(&oled);
        oled_set_cursor(&oled, 10, 20);
        oled_draw_string(&oled, "MQTT conn fail");
        oled_send_buffer(&oled);
        return ret;
    }
    oled_set_cursor(&oled, 0, 48);
    oled_draw_string(&oled, "MQTT conn OK");
    oled_send_buffer(&oled);

    /* 6. 只订阅控制主题，避免把自己上报的传感器数据当作下行指令。 */
    ret = nbiot_mqtt_subscribe(NBIOT_MQTT_SOCKET_ID, 1, CONTROL_MQTT_TOPIC, 1);
    if (ret != NBIOT_EOK)
    {
        nbiot_mqtt_close(NBIOT_MQTT_SOCKET_ID);
        g_nb_mqtt_connected = 0;
        oled_clear(&oled);
        oled_set_cursor(&oled, 0, 60);
        oled_draw_string(&oled, "Subscribe fail");
        oled_send_buffer(&oled);
        return ret;
    }
    oled_set_cursor(&oled, 0, 60);
    oled_draw_string(&oled, "Subscribed");
    oled_send_buffer(&oled);

    // 可选：等待 2 秒后清屏，准备显示传感器数据
    delay_ms(2000);
    oled_clear(&oled);
    oled_send_buffer(&oled);

    return NBIOT_EOK;
}

uint8_t transmission_nbiot_receive_control(control_cmd_t *out_cmd)
{
    nbiot_mqtt_recv_t message;
    if (out_cmd == NULL)
        return TRANS_RECV_PARSE_ERROR;
    if (nbiot_mqtt_recv(&message) != NBIOT_EOK)
        return TRANS_RECV_NO_DATA;
    if (message.socket_id != NBIOT_MQTT_SOCKET_ID || strcmp(message.topic, CONTROL_MQTT_TOPIC) != 0)
        return TRANS_RECV_NO_DATA;
    return control_protocol_parse(message.payload, strlen(message.payload), out_cmd)
               ? TRANS_RECV_OK
               : TRANS_RECV_PARSE_ERROR;
}
