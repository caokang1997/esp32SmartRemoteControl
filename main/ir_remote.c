/**
 * @file ir_remote.c
 * @brief 红外发射与学习实现
 *
 * 设计要点:
 * 1. 收发共用 1MHz 分辨率, 1 tick = 1us, 直接以 us 存盘, 与协议无关;
 * 2. 学习过程放在独立任务中执行, HTTP 请求不会被阻塞;
 * 3. RX 通道开启 invert_in, 把接收头的低有效脉冲转换为 RMT 的高电平 mark;
 * 4. 发送前对时长做上下限钳制, 避免超出 RMT 15bit 计数器范围。
 */
#include "ir_remote.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "driver/rmt_rx.h"
#include "driver/rmt_tx.h"

#include "app_config.h"

static const char *TAG = "ir";

#define IR_RX_SYMBOL_COUNT  512      /* 可保存 1024 段电平, 足够覆盖空调长帧 */
#define IR_RX_QUEUE_LEN     4
#define IR_MIN_TICK_US      8        /* 过短的电平无意义, 发射时钳制 */
#define IR_MAX_TICK_US      30000    /* RMT 15bit @1MHz 上限 32767us */

static rmt_channel_handle_t s_tx_chan;
static rmt_channel_handle_t s_rx_chan;
static rmt_encoder_handle_t s_copy_encoder;
static SemaphoreHandle_t    s_tx_lock;
static SemaphoreHandle_t    s_status_lock;
static QueueHandle_t        s_rx_queue;
static rmt_symbol_word_t   *s_rx_symbols;

static ir_learn_status_t s_learn;
static bool              s_learning;

/* ------------------------- 接收中断回调 ------------------------- */

static bool IRAM_ATTR ir_rx_done_cb(rmt_channel_handle_t chan,
                                    const rmt_rx_done_event_data_t *edata,
                                    void *user_ctx)
{
    (void)chan;
    (void)user_ctx;
    BaseType_t high_task_woken = pdFALSE;
    xQueueSendFromISR(s_rx_queue, edata, &high_task_woken);
    return high_task_woken == pdTRUE;
}

/* ------------------------- 内部工具 ------------------------- */

static void learn_status_set(ir_learn_state_t state, const char *message)
{
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    s_learn.state = state;
    if (message) {
        snprintf(s_learn.message, sizeof(s_learn.message), "%s", message);
    }
    if (state != IR_LEARN_WAITING) {
        s_learning = false;
    }
    xSemaphoreGive(s_status_lock);
}

/** 停止当前接收任务, 用于学习超时后复位通道 */
static void ir_rx_abort(void)
{
    if (rmt_disable(s_rx_chan) == ESP_OK) {
        rmt_enable(s_rx_chan);
    }
    xQueueReset(s_rx_queue);
}

/**
 * @brief 把 RMT 符号序列转换为交替的 us 时长
 *
 * RMT 每个符号包含两段电平, 接收头空闲时为低电平(反相后),
 * 因此需要跳过第一个 mark 之前的空闲段。
 */
static size_t symbols_to_durations(const rmt_symbol_word_t *symbols, size_t num_symbols,
                                   uint16_t *out, size_t out_max)
{
    size_t count = 0;
    bool started = false;

    for (size_t i = 0; i < num_symbols && count < out_max; i++) {
        const uint32_t duration[2] = {symbols[i].duration0, symbols[i].duration1};
        const bool level[2] = {symbols[i].level0 != 0, symbols[i].level1 != 0};

        for (int k = 0; k < 2 && count < out_max; k++) {
            if (duration[k] == 0) {
                continue;
            }
            if (!started) {
                if (!level[k]) {
                    continue; /* 丢弃起始空闲段 */
                }
                started = true;
            }
            uint32_t us = duration[k];
            if (us > IR_MAX_TICK_US) {
                us = IR_MAX_TICK_US;
            }
            out[count++] = (uint16_t)us;
        }
    }
    return count;
}

static uint16_t clamp_tick(uint16_t us)
{
    if (us < IR_MIN_TICK_US) {
        return IR_MIN_TICK_US;
    }
    if (us > IR_MAX_TICK_US) {
        return IR_MAX_TICK_US;
    }
    return us;
}

/* ------------------------- 学习任务 ------------------------- */

static void ir_learn_task(void *arg)
{
    const ir_code_id_t id = (ir_code_id_t)(uintptr_t)arg;
    uint16_t *durations = malloc(sizeof(uint16_t) * APP_IR_MAX_DURATIONS);
    if (durations == NULL) {
        learn_status_set(IR_LEARN_FAILED, "内存不足, 学习失败");
        vTaskDelete(NULL);
        return;
    }

    const rmt_receive_config_t rx_cfg = {
        .signal_range_min_ns = 1000,      /* 滤除 1us 以内的毛刺 */
        .signal_range_max_ns = 30000000,  /* 30ms 无跳变则认为一帧结束 */
    };

    ESP_LOGI(TAG, "开始学习%s, 等待信号...", cfg_code_name(id));

    /* RMT RX 每触发一次 recv_done 就会关闭接收引擎, 必须重新调用 rmt_receive()。
     * 空闲超过 30ms 会先产生一个只有空闲电平的空帧, 需忽略并继续等待按键。 */
    const TickType_t start_tick = xTaskGetTickCount();
    const TickType_t total_ticks = pdMS_TO_TICKS(APP_IR_LEARN_TIMEOUT_MS);
    esp_err_t err = ESP_OK;
    size_t count = 0;
    size_t max_symbols = 0;
    bool got_frame = false;

    for (;;) {
        TickType_t elapsed = xTaskGetTickCount() - start_tick;
        if (elapsed >= total_ticks) {
            ir_rx_abort();
            err = ESP_ERR_TIMEOUT;
            break;
        }

        xQueueReset(s_rx_queue);
        err = rmt_receive(s_rx_chan, s_rx_symbols,
                          IR_RX_SYMBOL_COUNT * sizeof(rmt_symbol_word_t), &rx_cfg);
        if (err != ESP_OK) {
            break;
        }

        rmt_rx_done_event_data_t event;
        if (xQueueReceive(s_rx_queue, &event, total_ticks - elapsed) != pdTRUE) {
            ir_rx_abort();
            err = ESP_ERR_TIMEOUT;
            break;
        }

        if (event.num_symbols > max_symbols) {
            max_symbols = event.num_symbols;
        }
        count = symbols_to_durations(event.received_symbols, event.num_symbols,
                                     durations, APP_IR_MAX_DURATIONS);
        if (count >= APP_IR_MIN_DURATIONS) {
            got_frame = true;
            break;
        }
        ESP_LOGD(TAG, "忽略空闲/无效帧: %u symbols, %u 段",
                 (unsigned)event.num_symbols, (unsigned)count);
    }

    if (err != ESP_OK) {
        if (err == ESP_ERR_TIMEOUT) {
            ESP_LOGW(TAG, "学习超时, 期间最多捕获 %u symbols", (unsigned)max_symbols);
            learn_status_set(IR_LEARN_FAILED, max_symbols > 1
                             ? "信号太弱或载波不匹配, 请靠近重试"
                             : "等待超时, 未检测到遥控器信号");
        } else {
            ESP_LOGE(TAG, "启动接收失败: %s", esp_err_to_name(err));
            learn_status_set(IR_LEARN_FAILED, "启动红外接收失败");
        }
        free(durations);
        vTaskDelete(NULL);
        return;
    }

    if (!got_frame || count < APP_IR_MIN_DURATIONS) {
        ESP_LOGW(TAG, "信号段数不足: %u", (unsigned)count);
        learn_status_set(IR_LEARN_FAILED, "信号过短或无法识别, 请靠近设备重试");
        free(durations);
        vTaskDelete(NULL);
        return;
    }

    err = cfg_store_set_code(id, durations, (uint16_t)count);
    free(durations);

    if (err != ESP_OK) {
        learn_status_set(IR_LEARN_FAILED, "保存红外码失败");
        vTaskDelete(NULL);
        return;
    }

    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    s_learn.count = (uint16_t)count;
    s_learn.state = IR_LEARN_SUCCESS;
    snprintf(s_learn.message, sizeof(s_learn.message), "学习成功");
    s_learning = false;
    xSemaphoreGive(s_status_lock);

    ESP_LOGI(TAG, "%s学习完成, 共 %u 段", cfg_code_name(id), (unsigned)count);
    vTaskDelete(NULL);
}

/* ------------------------- 对外接口 ------------------------- */

esp_err_t ir_remote_init(void)
{
    s_tx_lock = xSemaphoreCreateMutex();
    s_status_lock = xSemaphoreCreateMutex();
    if (s_tx_lock == NULL || s_status_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    s_rx_queue = xQueueCreate(IR_RX_QUEUE_LEN, sizeof(rmt_rx_done_event_data_t));
    if (s_rx_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    s_rx_symbols = heap_caps_calloc(IR_RX_SYMBOL_COUNT, sizeof(rmt_symbol_word_t),
                                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (s_rx_symbols == NULL) {
        return ESP_ERR_NO_MEM;
    }

    memset(&s_learn, 0, sizeof(s_learn));
    s_learn.state = IR_LEARN_IDLE;
    s_learn.target = IR_CODE_ON;

    /* ---- 发射通道: 38kHz 载波调制 ---- */
    const rmt_tx_channel_config_t tx_cfg = {
        .gpio_num = (gpio_num_t)APP_PIN_IR_TX,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 1000000, /* 1MHz -> 1 tick = 1us */
        .mem_block_symbols = 64,
        .trans_queue_depth = 4,
    };
    esp_err_t err = rmt_new_tx_channel(&tx_cfg, &s_tx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "创建 RMT 发射通道失败: %s", esp_err_to_name(err));
        return err;
    }

    const rmt_carrier_config_t carrier_cfg = {
        .frequency_hz = APP_IR_CARRIER_HZ,
        .duty_cycle = 0.33f,
        .flags.polarity_active_low = false,
    };
    ESP_ERROR_CHECK(rmt_apply_carrier(s_tx_chan, &carrier_cfg));

    const rmt_copy_encoder_config_t encoder_cfg = {};
    err = rmt_new_copy_encoder(&encoder_cfg, &s_copy_encoder);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "创建 RMT 编码器失败: %s", esp_err_to_name(err));
        return err;
    }
    ESP_ERROR_CHECK(rmt_enable(s_tx_chan));

    /* ---- 接收通道: 反相输入, 硬件不做解调(接收头已解调) ---- */
    const rmt_rx_channel_config_t rx_cfg = {
        .gpio_num = (gpio_num_t)APP_PIN_IR_RX,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 1000000,
        .mem_block_symbols = 64,
        .flags.invert_in = true,
    };
    err = rmt_new_rx_channel(&rx_cfg, &s_rx_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "创建 RMT 接收通道失败: %s", esp_err_to_name(err));
        return err;
    }

    const rmt_rx_event_callbacks_t rx_cbs = {
        .on_recv_done = ir_rx_done_cb,
    };
    ESP_ERROR_CHECK(rmt_rx_register_event_callbacks(s_rx_chan, &rx_cbs, NULL));
    ESP_ERROR_CHECK(rmt_enable(s_rx_chan));

    ESP_LOGI(TAG, "红外模块就绪: TX=GPIO%d, RX=GPIO%d, 载波=%dHz",
             APP_PIN_IR_TX, APP_PIN_IR_RX, APP_IR_CARRIER_HZ);
    return ESP_OK;
}

esp_err_t ir_remote_send(ir_code_id_t id)
{
    if (id >= IR_CODE_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    app_config_t *cfg = malloc(sizeof(app_config_t));
    if (cfg == NULL) {
        return ESP_ERR_NO_MEM;
    }
    cfg_store_get(cfg);

    const ir_code_t *code = &cfg->codes[id];
    if (code->count < APP_IR_MIN_DURATIONS) {
        free(cfg);
        return ESP_ERR_NOT_FOUND;
    }

    const size_t symbol_count = (code->count + 1) / 2;
    rmt_symbol_word_t *symbols = malloc(sizeof(rmt_symbol_word_t) * symbol_count);
    if (symbols == NULL) {
        free(cfg);
        return ESP_ERR_NO_MEM;
    }

    memset(symbols, 0, sizeof(rmt_symbol_word_t) * symbol_count);
    for (size_t i = 0; i < symbol_count * 2; i++) {
        /* 段数为奇数时用最后一段补齐, 避免出现 0 时长电平 */
        const uint16_t us = clamp_tick(i < code->count ? code->dur[i] : code->dur[code->count - 1]);
        rmt_symbol_word_t *sym = &symbols[i / 2];
        if ((i % 2) == 0) {
            sym->level0 = 1; /* mark: 输出 38kHz 载波 */
            sym->duration0 = us;
        } else {
            sym->level1 = 0; /* space: 无载波 */
            sym->duration1 = us;
        }
    }
    free(cfg);

    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    const rmt_transmit_config_t tx_cfg = {
        .loop_count = 1,
    };
    esp_err_t err = rmt_transmit(s_tx_chan, s_copy_encoder, symbols,
                                 symbol_count * sizeof(rmt_symbol_word_t), &tx_cfg);
    if (err == ESP_OK) {
        err = rmt_tx_wait_all_done(s_tx_chan, APP_IR_TX_TIMEOUT_MS);
    }
    xSemaphoreGive(s_tx_lock);

    free(symbols);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发射%s失败: %s", cfg_code_name(id), esp_err_to_name(err));
    }
    return err;
}

esp_err_t ir_remote_start_learn(ir_code_id_t id)
{
    if (id >= IR_CODE_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    if (s_learning) {
        xSemaphoreGive(s_status_lock);
        return ESP_ERR_INVALID_STATE;
    }
    s_learning = true;
    s_learn.state = IR_LEARN_WAITING;
    s_learn.target = id;
    s_learn.count = 0;
    snprintf(s_learn.message, sizeof(s_learn.message), "请将遥控器对准接收头并按下按键");
    xSemaphoreGive(s_status_lock);

    if (xTaskCreate(ir_learn_task, "ir_learn", 4096, (void *)(uintptr_t)id, 5, NULL) != pdPASS) {
        learn_status_set(IR_LEARN_FAILED, "创建学习任务失败");
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

void ir_remote_get_learn_status(ir_learn_status_t *out)
{
    if (out == NULL) {
        return;
    }
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    *out = s_learn;
    xSemaphoreGive(s_status_lock);
}
