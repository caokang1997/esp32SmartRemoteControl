/**
 * @file ir_remote.c
 * @brief 红外发射与学习实现
 *
 * 设计要点:
 * 1. 收发共用 1us 分辨率, 直接以 us 存盘, 与协议无关;
 * 2. 学习过程放在独立任务中执行, HTTP 请求不会被阻塞;
 * 3. 接收采用 GPIO 双边沿中断 + esp_timer 微秒时间戳, 绕开 ESP32 RMT RX
 *    硬件仅 64-symbol(128 段) 内存上限的限制, 可完整捕获空调长帧;
 * 4. 发送用 RMT TX + 38kHz 载波按学习到的电平序列回放, 发送前钳制时长。
 */
#include "ir_remote.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_bit_defs.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "driver/rmt_tx.h"

#include "app_config.h"

static const char *TAG = "ir";

#define IR_MIN_TICK_US      8        /* 过短的电平无意义, 发射时钳制 */
#define IR_MAX_TICK_US      30000    /* RMT 15bit @1MHz 上限 32767us */
#define IR_FRAME_GAP_US     100000   /* 100ms 无跳变才认为整组信号结束(容纳双段/多帧) */
#define IR_RX_MAX_EDGES     (APP_IR_MAX_DURATIONS + 4)

static rmt_channel_handle_t s_tx_chan;
static rmt_encoder_handle_t s_copy_encoder;
static SemaphoreHandle_t    s_tx_lock;
static SemaphoreHandle_t    s_status_lock;

/* 边沿时间戳: 仅在 ISR 中追加写入, 学习任务读取 */
static volatile int64_t  s_edge_ts[IR_RX_MAX_EDGES];
static volatile uint32_t s_edge_count;
static volatile bool     s_rx_overflow;

static ir_learn_status_t s_learn;
static bool              s_learning;

/* ------------------------- 接收中断回调 ------------------------- */

static void IRAM_ATTR ir_rx_gpio_isr(void *arg)
{
    (void)arg;
    const int64_t now = esp_timer_get_time();
    const uint32_t idx = s_edge_count;
    if (idx >= IR_RX_MAX_EDGES) {
        s_rx_overflow = true;
        return;
    }
    if (idx > 0 && (now - s_edge_ts[idx - 1]) < IR_MIN_TICK_US) {
        return; /* 滤除毛刺 */
    }
    s_edge_ts[idx] = now;
    s_edge_count = idx + 1;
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

/**
 * @brief 把相邻边沿的时间差转换为交替的 us 时长, 从 mark 开始
 *
 * TSOP4838 输出低有效, 空闲为高, 第一个边沿必是下降沿(mark 开始),
 * 因此第 0 段就是 mark, 与 ir_code_t 的定义一致, 无需丢弃起始空闲段。
 */
static size_t edges_to_durations(uint32_t num_edges, uint16_t *out, size_t out_max)
{
    if (num_edges < 2) {
        return 0;
    }
    size_t count = 0;
    for (uint32_t i = 1; i < num_edges && count < out_max; i++) {
        int64_t diff = s_edge_ts[i] - s_edge_ts[i - 1];
        if (diff < IR_MIN_TICK_US) {
            diff = IR_MIN_TICK_US;
        }
        if (diff > IR_MAX_TICK_US) {
            diff = IR_MAX_TICK_US;
        }
        out[count++] = (uint16_t)diff;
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

    gpio_intr_disable((gpio_num_t)APP_PIN_IR_RX);
    s_edge_count = 0;
    s_rx_overflow = false;
    gpio_intr_enable((gpio_num_t)APP_PIN_IR_RX);

    ESP_LOGI(TAG, "开始学习%s, 等待信号...", cfg_code_name(id));

    const TickType_t start_tick = xTaskGetTickCount();
    const TickType_t total_ticks = pdMS_TO_TICKS(APP_IR_LEARN_TIMEOUT_MS);
    uint32_t num_edges = 0;
    bool overflow = false;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1));
        const uint32_t cnt = s_edge_count;
        overflow = s_rx_overflow;
        if (cnt > 0) {
            const int64_t last_us = s_edge_ts[cnt - 1];
            if (overflow || (esp_timer_get_time() - last_us) >= IR_FRAME_GAP_US) {
                num_edges = cnt;
                break;
            }
        }
        if ((xTaskGetTickCount() - start_tick) >= total_ticks) {
            num_edges = cnt;
            break;
        }
    }

    gpio_intr_disable((gpio_num_t)APP_PIN_IR_RX);

    const size_t count = edges_to_durations(num_edges, durations, APP_IR_MAX_DURATIONS);
    ESP_LOGI(TAG, "捕获 %u 个边沿, 得到 %u 段电平%s",
             (unsigned)num_edges, (unsigned)count, overflow ? " (缓冲溢出)" : "");

    if (count < APP_IR_MIN_DURATIONS) {
        ESP_LOGW(TAG, "信号段数不足: %u", (unsigned)count);
        learn_status_set(IR_LEARN_FAILED, num_edges > 1
                         ? "信号太弱或载波不匹配, 请靠近重试"
                         : "等待超时, 未检测到遥控器信号");
        free(durations);
        vTaskDelete(NULL);
        return;
    }

    esp_err_t err = cfg_store_set_code(id, durations, (uint16_t)count);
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
        .duty_cycle = 0.50f, /* 格力参考实现用 50% 占空比 */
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

    /* ---- 接收: GPIO 双边沿中断 + 微秒时间戳 ---- */
    const gpio_config_t rx_gpio_cfg = {
        .pin_bit_mask = BIT64(APP_PIN_IR_RX),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, /* TSOP4838 开漏输出, 内部上拉兜底 */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    err = gpio_config(&rx_gpio_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "配置接收 GPIO 失败: %s", esp_err_to_name(err));
        return err;
    }
    err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "安装 GPIO 中断服务失败: %s", esp_err_to_name(err));
        return err;
    }
    err = gpio_isr_handler_add((gpio_num_t)APP_PIN_IR_RX, ir_rx_gpio_isr, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "注册接收中断失败: %s", esp_err_to_name(err));
        return err;
    }
    gpio_intr_disable((gpio_num_t)APP_PIN_IR_RX); /* 仅学习期间开启 */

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
    const uint16_t tx_count = code->count;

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

    /* 环回诊断: 未处于学习状态时, 发射期间临时监听接收头, 用于核对发射波形 */
    bool loopback = false;
    xSemaphoreTake(s_status_lock, portMAX_DELAY);
    if (!s_learning) {
        loopback = true;
    }
    xSemaphoreGive(s_status_lock);

    const rmt_transmit_config_t tx_cfg = {
        .loop_count = 1,
    };
    esp_err_t err = ESP_OK;
    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    for (int frame = 0; frame < APP_IR_TX_REPEAT; frame++) {
        /* 环回诊断只看第一帧, 避免多帧累加超过边沿缓冲 */
        const bool listen = loopback && (frame == 0);
        if (listen) {
            gpio_intr_disable((gpio_num_t)APP_PIN_IR_RX);
            s_edge_count = 0;
            s_rx_overflow = false;
            gpio_intr_enable((gpio_num_t)APP_PIN_IR_RX);
        }

        err = rmt_transmit(s_tx_chan, s_copy_encoder, symbols,
                           symbol_count * sizeof(rmt_symbol_word_t), &tx_cfg);
        if (err == ESP_OK) {
            err = rmt_tx_wait_all_done(s_tx_chan, APP_IR_TX_TIMEOUT_MS);
        }
        if (err != ESP_OK) {
            break;
        }

        if (listen) {
            vTaskDelay(pdMS_TO_TICKS(35)); /* 等待该帧的结束空隙 */
            gpio_intr_disable((gpio_num_t)APP_PIN_IR_RX);
            ESP_LOGI(TAG, "环回诊断: 发射 %u 段, 接收头捕获 %u 边沿%s (需将发射管对准接收头)",
                     (unsigned)tx_count, (unsigned)s_edge_count,
                     s_rx_overflow ? " [溢出]" : "");
        }
        if (frame + 1 < APP_IR_TX_REPEAT) {
            vTaskDelay(pdMS_TO_TICKS(APP_IR_TX_REPEAT_GAP_MS));
        }
    }
    xSemaphoreGive(s_tx_lock);

    free(symbols);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发射%s失败: %s", cfg_code_name(id), esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "发射%s完成: %u 段 x%d", cfg_code_name(id),
                 (unsigned)tx_count, APP_IR_TX_REPEAT);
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
