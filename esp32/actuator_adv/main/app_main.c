/**
 * @file app_main.c
 * @brief 一板三用：借用米家汽车磁吸补光灯（careco.nlight.o654 / PID 0x6266）品类，
 *        在 BLE 直连下用同一个设备卡片同时控制【电机 + 舵机】并显示【温湿度 + 燃气】。
 *
 * 槽位借用（App 显示的是原 spec 语义，实际是我们接的东西）：
 *   7.2 brightness U8    -> 舵机（H2O IO42，LEDC 50Hz）：1~100 映射 0~180 度
 *   7.3 color-temp U16   -> 板载 WS2812(IO48) 色温：2700K 暖黄 -> 5000K 冷白（App 滑块直控）
 *   7.4 light-mode U8    -> 场景按钮：明亮(1)=电机转 / 温馨(3)=开灯 / 烛光(4)=关灯+电机停
 *   ★色温槽让给灯光，温度显示取消；湿度仍在 5.1003「电量」槽显示。
 *   ★关灯(烛光)后拖色温只记值不点亮，需点「温馨」重新开灯。
 *   9.1 time U32         -> 湿度（DHT11）：整数百分比（App 无控件，仅推送）
 *   8.1 device-mode U8   -> 燃气等级（MQ-2）：0/1/2（App 无控件，仅推送）
 *   5.1003 battery U8    -> 湿度（DHT11）：0~100%，借用页面上可见的「当前电量」胶囊显示
 *   5.1 charging           -> 固定充电状态
 *   ★7.1 on 在补光灯品类页面无控件（开关并入亮度滑块），故电机改用 7.4 场景按钮。
 *
 * 继承 carlight_adv 的通信骨架：12 特征值 + 0019 登录后转 001A + F0 版本交换帧，
 * 已验证可绑定出数。目标芯片改为 ESP32-S3（N16R8），BOOT=GPIO0。
 */
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "driver/ledc.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "miot_ble/miot_auth.h"
#include "miot_ble/miot_device.h"
#include "miot_ble/miot_beacon.h"
#include "miot_ble/miot_props.h"
#include "miot_ble/miot_spec.h"

#include "gatt_miot.h"

void miot_port_esp32_crypto_init(void);

static const char *TAG = "ACTUATOR";

#define ACTUATOR_PID   0x6266        /* 借用磁吸补光灯品类，PID 决定米家认成哪款产品 */
#define ACTUATOR_NAME  "CAR-LIGHT"   /* 扫描响应名（米家主要按 PID 认型号）*/

#define NVS_NS          "actuator"   /* 与 t3pro_adv 的 NVS 隔离，绑定身份互不干扰 */
#define NVS_KEY_ID      "ident"
#define NVS_KEY_FCNT    "fcnt"

#define USE_CUSTOM_MAC  1
#if USE_CUSTOM_MAC
#define BASE_MAC_B4     0x87
#define BASE_MAC_B5     0x04         /* 末字节改 04，避免与 carlight 原工程同 MAC */
#endif

/* ---- 引脚（H2O 手柄 pinmap：https://esp32.luo-jin-ai.com/h2o/pinmap/）---- */
#define BOOT_PIN        0            /* S3 板载 BOOT 键 */
#define DHT_PIN         5            /* DHT11 DATA（H2O: IO5）*/
#define MQ2_ADC_CHAN    ADC_CHANNEL_3/* MQ-2 AO 分压 -> GPIO4 = ADC1_CH3（H2O: IO4）*/
#define MOTOR_DIR1_PIN  40           /* A路方向1（H2O: IO40）*/
#define MOTOR_DIR2_PIN  39           /* A路方向2（H2O: IO39）*/
#define MOTOR_PWM_PIN   41           /* A路调速 PWMA（H2O: IO41，LEDC）*/
#define SERVO_PIN       42           /* 舵机 PWM（H2O: IO42，LEDC 50Hz）*/
#define RGB_PIN         48           /* 板载 WS2812（色温滑块点灯）*/
#define RGB_BRIGHT      80           /* 灯亮度 0~255 */

#define ADV_PERIOD_MS   4000
#define EVENT_GAP_MS    400
#define EVENT_REPEAT    3
#define WAKE_WINDOW_MS  120000
#define ADV_CONN_ALWAYS 1

/* ---- MQ-2 参数 ---- */
#define MQ2_WARMUP_MS   2000         /* 演示用短预热（真实扩散建议 120000）*/
#define MQ2_ALARM_MV    800          /* 分压脚 mV 超标阈值 */

/* 本地状态（值即 spec 属性缓存）*/
static uint32_t s_fcnt;
static uint8_t  v_on        = 0;      /* 7.1 电机状态（App 无控件，由 7.4 场景驱动）*/
static uint8_t  v_bright    = 50;     /* 7.2 舵机角度百分比 1-100 */
static uint16_t v_ct        = 2700;   /* 7.3 色温 K：2700~5000，直控 IO48 灯色 */
static uint8_t  v_rgb_on    = 1;      /* IO48 灯开关：7.4 温馨=开 / 烛光=关 */
static uint8_t  v_light_mode= 0;      /* 7.4 场景：1明亮=电机转 / 3温馨=开灯 / 4烛光=关灯+电机停 */
static uint8_t  v_batt      = 58;     /* 5.1003 -> 湿度% */
static uint8_t  v_charge    = 1;      /* 5.1 */
static uint8_t  v_dev_mode  = 0;      /* 8.1 燃气等级 0正常/1预警/2超标 */
static uint32_t v_time      = 58;     /* 9.1 湿度 % */

static volatile uint8_t  s_dirty_siid;
static volatile uint16_t s_dirty_piid;

/* ---- 传感器缓存 ---- */
static adc_oneshot_unit_handle_t s_adc1;
static int16_t  s_dht_t10 = 250;      /* 0.1℃ */
static uint8_t  s_dht_h   = 58;
static volatile int  s_dht_ok;

/* H2O A 路 H 桥电机：方向1/方向2 定转向，PWMA 调速。
 *   v_on=1 -> DIR1 高 DIR2 低 PWM 全速（正转）
 *   v_on=0 -> DIR1 低 DIR2 低 PWM 0（停止/滑行）
 * PWMA 用 LEDC_TIMER_1 / CHANNEL_1（舵机占 TIMER_0/CH0）。 */
static void motor_set(uint8_t on)
{
    v_on = on ? 1 : 0;
    gpio_set_level((gpio_num_t)MOTOR_DIR1_PIN, v_on ? 1 : 0);
    gpio_set_level((gpio_num_t)MOTOR_DIR2_PIN, 0);
    if (v_on) {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 16384);  /* 100% */
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
    } else {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 0);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
    }
}

/* ---- 板载 WS2812 单线驱动（GPIO48，GRB 序，关中断位拍）----
 * 沿用 thermo_gatt 已验证方案：RMT 在本板偶发 TX_DONE 不达导致卡死，
 * 位拍每帧仅 30us，场景按钮点一次发一帧，对 BLE 无影响。 */
static void rgb_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << RGB_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    gpio_set_level((gpio_num_t)RGB_PIN, 0);
    ESP_LOGI(TAG, "WS2812 RGB ready (GPIO%d, bit-bang)", RGB_PIN);
}

static void rgb_show(uint8_t r, uint8_t g, uint8_t b)
{
    uint8_t grb[3] = { g, r, b };
    const uint32_t tpu = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;   /* 每 us 的周期数 */
    const gpio_num_t pin = (gpio_num_t)RGB_PIN;

    portDISABLE_INTERRUPTS();
    for (int byte = 0; byte < 3; byte++) {
        for (int bit = 7; bit >= 0; bit--) {
            int v = (grb[byte] >> bit) & 1;
            uint32_t h10 = v ? 8 : 4;    /* T1H 0.8us / T0H 0.4us（标准值，远离识别阈值）*/
            uint32_t l10 = v ? 4 : 8;    /* T1L 0.4us / T0L 0.8us */
            uint32_t ch = h10 * tpu / 10;  /* ★0.8us * 160MHz = 128 cycles */
            uint32_t cl = l10 * tpu / 10;
            uint32_t t0 = esp_cpu_get_cycle_count();
            gpio_set_level(pin, 1);
            while ((esp_cpu_get_cycle_count() - t0) < ch) { }
            gpio_set_level(pin, 0);
            while ((esp_cpu_get_cycle_count() - t0) < (ch + cl)) { }
        }
    }
    /* RESET：发完 24bit 后保持低电平 >50us，WS2812 才能锁存 */
    uint32_t tr = esp_cpu_get_cycle_count();
    while ((esp_cpu_get_cycle_count() - tr) < 80 * tpu) { }
    portENABLE_INTERRUPTS();
}

/* 色温 K -> RGB：2700K 暖黄 -> 5000K 冷白（近似黑体轨迹线性插值）
 * 2700K: (255,160,72) 暖黄；5000K: (255,243,255) 近白偏冷。
 * 亮度统一按 RGB_BRIGHT 缩放。 */
static void ct_rgb(uint16_t ct)
{
    if (ct < 2700) ct = 2700;
    if (ct > 5000) ct = 5000;
    int t = (int)(ct - 2700);            /* 0..2300 */
    uint8_t r = RGB_BRIGHT;              /* R 全档保持 */
    uint8_t g = (uint8_t)(RGB_BRIGHT * (160 + t * 83 / 2300) / 255);
    uint8_t b = (uint8_t)(RGB_BRIGHT * (72  + t * 183 / 2300) / 255);
    rgb_show(r, g, b);
}

/* 灯总开关：开(1)=按当前色温亮，关(0)=灭。
 * 关灯状态下拖色温只更新 v_ct 不点灯，避免"烛光关灯"被色温滑块意外点亮。 */
static void rgb_set_on(uint8_t on)
{
    v_rgb_on = on ? 1 : 0;
    if (v_rgb_on) ct_rgb(v_ct);
    else {
        rgb_show(0, 0, 0);   /* 连发两次，规避全0首字节偶发误判为绿 */
        rgb_show(0, 0, 0);
    }
}

/* App 下发 set -> 落值 -> 这里驱动硬件 -> 主循环回推，形成闭环 */
static void light_on_set(const struct miot_prop *p)
{
    s_dirty_siid = p->siid;
    s_dirty_piid = p->piid;

    if (p->siid == 7 && p->piid == 1) {
        motor_set(v_on);
        ESP_LOGI(TAG, ">>> App 控制：电机 = %s (A路 IO40/39/41)", v_on ? "转" : "停");
    } else if (p->siid == 7 && p->piid == 2) {
        /* brightness 1~100 -> 舵机 0~180 度 -> 脉宽 0.5~2.5ms -> duty */
        uint32_t us = 500 + (uint32_t)(v_bright - 1) * 2000 / 99;
        uint32_t duty = (uint32_t)(((uint64_t)us * 16384) / 20000);  /* 50Hz=20ms, 14bit */
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
        ESP_LOGI(TAG, ">>> App 控制：舵机 = %u%% / %ums (GPIO%d)", v_bright,
                 (unsigned)us / 1000, SERVO_PIN);
    } else if (p->siid == 7 && p->piid == 3) {
        /* 色温滑块 -> 板载 WS2812(IO48)：2700K 暖黄 -> 5000K 冷白。
         * 仅在灯开着时更新颜色；关灯状态下只记值不点亮。 */
        if (v_rgb_on) ct_rgb(v_ct);
        ESP_LOGI(TAG, ">>> App 色温=%uK -> IO48 %s", v_ct,
                 v_rgb_on ? "RGB 已更新" : "已关灯(仅记值)");
    } else if (p->siid == 7 && p->piid == 4) {
        /* 场景按钮：明亮(1)=电机转、温馨(3)=开灯、烛光(4)=关灯+电机停。
         * 月光(2)不动作，保持现状。 */
        if (v_light_mode == 1) {
            motor_set(1);
            ESP_LOGI(TAG, ">>> App 场景「明亮」：电机转 (A路)");
        } else if (v_light_mode == 3) {
            rgb_set_on(1);
            ESP_LOGI(TAG, ">>> App 场景「温馨」：IO48 开灯(%uK)", v_ct);
        } else if (v_light_mode == 4) {
            rgb_set_on(0);
            motor_set(0);
            ESP_LOGI(TAG, ">>> App 场景「烛光」：IO48 关灯 + 电机停 (A路)");
        } else {
            ESP_LOGI(TAG, ">>> App 场景 mode=%u：保持现状", v_light_mode);
        }
    }
    ESP_LOGI(TAG, "<<< App 下发 set：%d.%d 已落值", p->siid, p->piid);
}

/* ★8.2 device-status.test 是 spec 里的 string 属性，属性表用 int32 存储表达不了。
 * App 初始化会 GET 8.2，若回 ERR 它就判设备异常、后续所有控件（开关/亮度/色温）
 * 点了都不发 SET。用 on_get 回一个空串即可让初始化流程走完。 */
static bool dev_on_get(void *user, uint8_t siid, uint16_t piid, miot_spec_value_t *out)
{
    (void)user;
    if (siid == 8 && piid == 2) {
        memset(out, 0, sizeof(*out));
        out->siid = siid; out->piid = piid;
        out->type = MIOT_TYPE_STRING;
        out->result = 0;
        out->val.str[0] = 0;           /* 空串 */
        return true;
    }
    return false;
}

/* spec 属性表：语义借用，类型/范围严格对齐补光灯 spec */
static miot_prop_t n_props[] = {
    { 5, 1003, MIOT_TYPE_U8,  MIOT_PROP_R,  1, &v_batt,       0, 100,  NULL,         "battery"      },  /* 湿度 */
    { 5, 1,    MIOT_TYPE_U8,  MIOT_PROP_R,  1, &v_charge,     0, 1,    NULL,         "charging"     },
    { 7, 1,    MIOT_TYPE_BOOL,MIOT_PROP_RW, 1, &v_on,         0, 1,    light_on_set, "on"           },  /* 电机 */
    { 7, 2,    MIOT_TYPE_U8,  MIOT_PROP_RW, 1, &v_bright,     1, 100,  light_on_set, "brightness"   },  /* 舵机 */
    { 7, 3,    MIOT_TYPE_U16, MIOT_PROP_RW, 2, &v_ct,         2700, 5000, light_on_set, "color-temp" },  /* IO48 灯色温 */
    { 7, 4,    MIOT_TYPE_U8,  MIOT_PROP_RW, 1, &v_light_mode, 0, 4,    light_on_set, "light-mode"   },  /* 电机(场景) */
    { 8, 1,    MIOT_TYPE_U8,  MIOT_PROP_RW, 1, &v_dev_mode,   0, 2,    light_on_set, "device-mode"  },
    { 9, 1,    MIOT_TYPE_U32, MIOT_PROP_RW, 4, &v_time,       0, 0,    light_on_set, "time"         },  /* 湿度 */
};

static miot_auth_t   s_auth;
static miot_device_t s_dev;
static miot_port_t   s_port;

static uint32_t now_ms(void);   /* 前置声明：任务在定义前使用 */

/* ==================== 传感器与执行器 ==================== */
static int dht11_read(int16_t *t10, uint8_t *hum)
{
    uint8_t d[5] = {0};
    const gpio_num_t pin = (gpio_num_t)DHT_PIN;
    gpio_set_direction(pin, GPIO_MODE_OUTPUT_OD);
    gpio_set_level(pin, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(pin, 1);
    esp_rom_delay_us(30);
    gpio_set_direction(pin, GPIO_MODE_INPUT);
    gpio_pullup_en(pin);

    int us = 0;
    while (gpio_get_level(pin) == 0) { if (++us > 120) return -1; esp_rom_delay_us(1); }
    us = 0;
    while (gpio_get_level(pin) == 1) { if (++us > 120) return -1; esp_rom_delay_us(1); }

    portDISABLE_INTERRUPTS();
    for (int i = 0; i < 40; i++) {
        us = 0;
        while (gpio_get_level(pin) == 0) { if (++us > 90)  { portENABLE_INTERRUPTS(); return -2; } esp_rom_delay_us(1); }
        us = 0;
        while (gpio_get_level(pin) == 1) { if (++us > 110) { portENABLE_INTERRUPTS(); return -3; } esp_rom_delay_us(1); }
        d[i / 8] <<= 1;
        if (us > 40) d[i / 8] |= 1;
    }
    portENABLE_INTERRUPTS();

    if (d[4] != (uint8_t)((d[0] + d[1] + d[2] + d[3]) & 0xFF)) return -4;
    *hum = d[0];
    *t10 = (int16_t)(d[2] * 10 + (d[3] & 0x0F));
    return 0;
}

static void dht_task(void *arg)
{
    (void)arg;
    for (;;) {
        int16_t t10; uint8_t h;
        int rc = dht11_read(&t10, &h);
        if (rc == 0 && h <= 100 && t10 > -400 && t10 < 800) {
            s_dht_t10 = t10;
            s_dht_h   = h;
            s_dht_ok++;
        } else {
            ESP_LOGW(TAG, "DHT11 rc=%d (keep %.1fC/%u%%)", rc, (double)s_dht_t10 / 10, s_dht_h);
        }
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}

static int mq2_read_mv(void)
{
    int sum = 0, raw;
    for (int i = 0; i < 16; i++) {
        if (adc_oneshot_read(s_adc1, MQ2_ADC_CHAN, &raw) == ESP_OK) sum += raw;
        esp_rom_delay_us(200);
    }
    return sum / 16;
}

/* 传感器值 -> spec 属性缓存（7.3 色温已让给 IO48 灯光，不再写温度；
 * 湿度塞 5.1003 电量+9.1 time，燃气等级塞 8.1）*/
static void sensor_tick(void)
{
    int mv = mq2_read_mv();
    if (mv < 0) mv = 0;
    /* ★不再覆盖 v_ct —— 色温槽归 App 滑块直控 IO48 灯色 */
    v_batt = s_dht_h;    /* 湿度借「电量」槽显示——这是补光灯页面唯一可见的数值胶囊 */
    v_time = s_dht_h;
    v_dev_mode = (mv > MQ2_ALARM_MV) ? 2 : (mv > MQ2_ALARM_MV / 2 ? 1 : 0);
}

/* 外设初始化：ADC + DHT11 任务 + 电机 H桥 + 舵机 LEDC */
static void peripherals_init(void)
{
    adc_oneshot_unit_init_cfg_t au = { .unit_id = ADC_UNIT_1, .ulp_mode = ADC_ULP_MODE_DISABLE };
    if (adc_oneshot_new_unit(&au, &s_adc1) == ESP_OK) {
        adc_oneshot_chan_cfg_t cc = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
        adc_oneshot_config_channel(s_adc1, MQ2_ADC_CHAN, &cc);
        ESP_LOGI(TAG, "MQ-2 ADC ready (GPIO4 / ADC1_CH3)");
    } else {
        ESP_LOGE(TAG, "ADC init failed");
    }

    /* 电机 A 路 H 桥：DIR1=IO40 / DIR2=IO39 / PWMA=IO41(LEDC CH1) */
    gpio_config_t mo = {
        .pin_bit_mask = (1ULL << MOTOR_DIR1_PIN) | (1ULL << MOTOR_DIR2_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&mo);
    gpio_set_level((gpio_num_t)MOTOR_DIR1_PIN, 0);
    gpio_set_level((gpio_num_t)MOTOR_DIR2_PIN, 0);
    ledc_timer_config_t mt = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .timer_num = LEDC_TIMER_1,
        .duty_resolution = LEDC_TIMER_14_BIT,
        .freq_hz = 20000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&mt);
    ledc_channel_config_t mc = {
        .gpio_num = MOTOR_PWM_PIN,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_1,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_1,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&mc);

    /* 舵机：LEDC 50Hz / 14bit，GPIO42（H2O IO42）*/
    ledc_timer_config_t lt = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .timer_num = LEDC_TIMER_0,
        .duty_resolution = LEDC_TIMER_14_BIT,
        .freq_hz = 50,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&lt);
    ledc_channel_config_t lc = {
        .gpio_num = SERVO_PIN,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = (500 * 16384 / 20000),   /* 0.5ms 中位 */
        .hpoint = 0,
    };
    ledc_channel_config(&lc);
    ESP_LOGI(TAG, "H2O motor A-path IO%d/IO%d/IO%d + servo LEDC IO%d ready",
             MOTOR_DIR1_PIN, MOTOR_DIR2_PIN, MOTOR_PWM_PIN, SERVO_PIN);

    /* 板载 WS2812：色温滑块点灯。开机红->绿->蓝自检，确认驱动/硬件，
     * 再按初始色温 2700K 亮暖黄。自检与 App 无关，上电即可观察。 */
    rgb_init();
    rgb_show(RGB_BRIGHT, 0, 0); vTaskDelay(pdMS_TO_TICKS(250));
    rgb_show(0, RGB_BRIGHT, 0); vTaskDelay(pdMS_TO_TICKS(250));
    rgb_show(0, 0, RGB_BRIGHT); vTaskDelay(pdMS_TO_TICKS(250));
    ct_rgb(v_ct);

    xTaskCreatePinnedToCore(dht_task, "dht", 3072, NULL, 2, NULL, 1);
}

static uint8_t  s_mac_air[6];
static uint8_t  s_frame[32];
static int      s_idx;
static uint8_t  s_flen;
static int      s_logged_in;
static int      s_was_bound;
static uint32_t s_wake_until;
static int      s_ev_left;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static bool win_active(void) { return s_wake_until && (int32_t)(s_wake_until - now_ms()) > 0; }
static uint32_t port_time_now(void *user) { (void)user; return now_ms(); }
static int gap_event_cb(struct ble_gap_event *event, void *arg);

/* ---------------- 身份持久化 ---------------- */
static void id_save(void *user, const miot_auth_identity_t *id)
{
    (void)user;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    esp_err_t err = nvs_set_blob(h, NVS_KEY_ID, id, sizeof(*id));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "绑定身份已保存（did %02X %02X %02X %02X）",
             id->did[0], id->did[1], id->did[2], id->did[3]);
}
static bool id_load(void *user, miot_auth_identity_t *id)
{
    (void)user;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = sizeof(*id);
    esp_err_t err = nvs_get_blob(h, NVS_KEY_ID, id, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(*id)) return false;
    ESP_LOGI(TAG, "读到已绑定身份（did %02X %02X %02X %02X）",
             id->did[0], id->did[1], id->did[2], id->did[3]);
    return true;
}
static void fcnt_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) { s_fcnt = 1; return; }
    uint32_t v = 0;
    if (nvs_get_u32(h, NVS_KEY_FCNT, &v) != ESP_OK) v = 1;
    nvs_close(h);
    s_fcnt = v;
}
static void fcnt_save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, NVS_KEY_FCNT, s_fcnt);
    nvs_commit(h);
    nvs_close(h);
}

/* ---------------- 日志与随机数 ---------------- */
static void port_log(void *user, int level, const char *tag, const char *fmt, ...)
{
    (void)user;
    va_list ap;
    va_start(ap, fmt);
    char buf[192];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (level == MIOT_LOG_ERROR)      ESP_LOGE(tag, "%s", buf);
    else if (level == MIOT_LOG_WARN)  ESP_LOGW(tag, "%s", buf);
    else                              ESP_LOGI(tag, "%s", buf);
}
static int port_random(void *user, uint8_t *out, size_t len)
{
    (void)user;
    esp_fill_random(out, len);
    return 0;
}

/* ---------------- 广播帧 ----------------
 * 已绑定：加密帧装 light.on（7.1 → 0x0701）让网关/云端同步开关态。 */
static uint16_t s_obj_on = 0x0701;

static int build_frame(int idx)
{
    (void)idx;
    miot_beacon_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.pid = ACTUATOR_PID;
    memcpy(cfg.mac_air, s_mac_air, 6);

    if (!s_auth.bound) {
        int fl = miot_beacon_frame_hello(&cfg, s_fcnt, 2, s_frame, sizeof(s_frame));
        if (fl < 0) { ESP_LOGE(TAG, "hello 帧失败 rc=%d", fl); return fl; }
        s_frame[1] = 0x2A;
        s_flen = (uint8_t)fl;
        return fl;
    }

    memcpy(cfg.beacon_key, s_auth.id.bind_key, 16);
    uint8_t objs[16];
    size_t n = miot_beacon_obj_u8(objs, s_obj_on, v_on);

    int fl = miot_beacon_frame_v5_nomac(&cfg, s_fcnt, objs, n, s_frame, sizeof(s_frame));
    if (fl < 0) { ESP_LOGE(TAG, "加密帧失败 rc=%d", fl); return fl; }
    ESP_LOGI(TAG, "广播帧 对象=0x%04X on=%u 帧长=%dB", s_obj_on, v_on, fl);
    if (win_active()) s_frame[1] = 0x5B;
    s_flen = (uint8_t)fl;
    return fl;
}

static void adv_start(void)
{
    if (ble_gap_adv_active()) return;
    static const ble_uuid16_t uuid_fe95 = BLE_UUID16_INIT(0xFE95);
    uint8_t sd[32];
    int n = 0;
    sd[n++] = 0x95; sd[n++] = 0xFE;
    memcpy(sd + n, s_frame, s_flen);
    n += s_flen;

    struct ble_hs_adv_fields f;
    memset(&f, 0, sizeof(f));
    f.uuids16 = &uuid_fe95;
    f.num_uuids16 = 1;
    f.uuids16_is_complete = 1;
    f.svc_data_uuid16 = sd;
    f.svc_data_uuid16_len = (uint8_t)n;
    int rc = ble_gap_adv_set_fields(&f);
    if (rc != 0) { ESP_LOGE(TAG, "广播字段设置失败 rc=%d", rc); return; }

    static uint8_t mfr[16];
    int m = 0;
    mfr[m++] = 0x8F; mfr[m++] = 0x03;
    mfr[m++] = 0x30;
    mfr[m++] = (uint8_t)(s_auth.bound ? 0x00 : 0x20);
    mfr[m++] = (uint8_t)(ACTUATOR_PID & 0xFF);
    mfr[m++] = (uint8_t)(ACTUATOR_PID >> 8);
    mfr[m++] = (uint8_t)s_fcnt;
    for (int i = 0; i < 6; i++) mfr[m++] = s_mac_air[i];
    mfr[m++] = 0x08;

    struct ble_hs_adv_fields rsp;
    memset(&rsp, 0, sizeof(rsp));
    rsp.name = (const uint8_t *)ACTUATOR_NAME;
    rsp.name_len = sizeof(ACTUATOR_NAME) - 1;
    rsp.name_is_complete = 1;
    rsp.mfg_data = mfr;
    rsp.mfg_data_len = (uint8_t)m;
    if (ble_gap_adv_rsp_set_fields(&rsp) != 0) ESP_LOGW(TAG, "扫描响应设置失败");

    struct ble_gap_adv_params p;
    memset(&p, 0, sizeof(p));
#if ADV_CONN_ALWAYS
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
#else
    p.conn_mode = win_active() ? BLE_GAP_CONN_MODE_UND : BLE_GAP_CONN_MODE_NON;
#endif
    p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    if (win_active()) { p.itvl_min = 48; p.itvl_max = 80; }
    else { p.itvl_min = s_auth.bound ? 800 : 160; p.itvl_max = s_auth.bound ? 800 : 320; }

    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &p, gap_event_cb, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "广播启动失败 rc=%d", rc);
}

static void adv_refresh(void)
{
    if (gatt_miot_is_connected()) return;
    if (ble_gap_adv_active()) ble_gap_adv_stop();
    adv_start();
}

/* ---------------- GAP 事件 ---------------- */
static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            gatt_miot_on_connect(event->connect.conn_handle, BLE_ATT_MTU_DFLT);
            ble_gap_adv_stop();
            ESP_LOGI(TAG, "手机连上来了（广播已暂停）");
        } else {
            ESP_LOGW(TAG, "连接失败 status=%d", event->connect.status);
            adv_start();
        }
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        gatt_miot_on_disconnect();
        miot_auth_on_disconnect(&s_auth);
        miot_device_session_reset(&s_dev);
        s_logged_in = 0;
        if (s_auth.bound != s_was_bound) { s_was_bound = s_auth.bound; build_frame(s_idx); }
        adv_start();
        ESP_LOGI(TAG, "手机断开（reason=0x%02x），恢复广播", event->disconnect.reason);
        return 0;
    case BLE_GAP_EVENT_MTU:
        gatt_miot_on_mtu(event->mtu.value);
        return 0;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        adv_start();
        return 0;
    case BLE_GAP_EVENT_SUBSCRIBE:
        ESP_LOGI(TAG, "App 订阅 attr=%u notify=%d", event->subscribe.attr_handle, event->subscribe.cur_notify);
        gatt_miot_on_subscribe(event->subscribe.attr_handle, event->subscribe.cur_notify);
        return 0;
    default:
        return 0;
    }
}

/* ---------------- 启动 ---------------- */
static void on_sync(void)
{
    uint8_t addr[6];
    if (ble_hs_util_ensure_addr(0) == 0 && ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, addr, NULL) == 0) {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_BT);
        for (int i = 0; i < 6; i++) s_mac_air[i] = mac[5 - i];
    }
    ESP_LOGI(TAG, "协议栈就绪  MAC %02X:%02X:%02X:%02X:%02X:%02X  %s",
             s_mac_air[5], s_mac_air[4], s_mac_air[3], s_mac_air[2], s_mac_air[1], s_mac_air[0],
             s_auth.bound ? "已绑定" : "未绑定（等待米家添加）");
    s_idx = 0;
    build_frame(s_idx);
    adv_start();
    s_was_bound = s_auth.bound;
}

static void host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ---------------- 按键 ---------------- */
static void btn_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (gpio_get_level(BOOT_PIN) == 0) {
            int ms = 0;
            while (gpio_get_level(BOOT_PIN) == 0) {
                vTaskDelay(pdMS_TO_TICKS(50));
                ms += 50;
                if (ms >= 5000) {
                    ESP_LOGW(TAG, "长按 5 秒 -> 恢复出厂");
                    nvs_flash_erase(); vTaskDelay(pdMS_TO_TICKS(200)); esp_restart();
                }
            }
            if (ms >= 60) {
                motor_set(v_on ? 0 : 1);
                s_dirty_siid = 7; s_dirty_piid = 1;
                s_wake_until = now_ms() + WAKE_WINDOW_MS;
                s_ev_left = EVENT_REPEAT; s_fcnt++;
                build_frame(s_idx); adv_refresh();
                ESP_LOGW(TAG, ">>> 按键：电机 = %s", v_on ? "转" : "停");
            }
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
}

/* 串口 CLI：on / bright / motor / servo / sensor / info / factory */
static void cli_task(void *arg)
{
    (void)arg;
    char line[64];
    for (;;) {
        if (fgets(line, sizeof(line), stdin) == NULL) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        for (char *p = line; *p; p++) { if (*p == '\r' || *p == '\n') { *p = 0; break; } }
        if (!strncmp(line, "on", 2)) {
            const char *a = line + 2; while (*a == ' ') a++;
            if (*a) { motor_set((uint8_t)atoi(a));
                      s_dirty_siid = 7; s_dirty_piid = 1;
                      s_ev_left = EVENT_REPEAT; s_fcnt++; s_wake_until = now_ms() + WAKE_WINDOW_MS;
                      build_frame(s_idx); adv_refresh();
                      ESP_LOGW(TAG, ">>> 串口 电机 = %u", v_on); }
        } else if (!strncmp(line, "bright", 6) || !strncmp(line, "servo", 5)) {
            int skip = !strncmp(line, "servo", 5) ? 5 : 6;
            const char *a = line + skip; while (*a == ' ') a++;
            if (*a) { int n = atoi(a); v_bright = (uint8_t)(n<1?1:(n>100?100:n));
                      uint32_t us = 500 + (uint32_t)(v_bright-1)*2000/99;
                      uint32_t duty = (uint32_t)(((uint64_t)us*16384)/20000);
                      ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
                      ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
                      s_dirty_siid = 7; s_dirty_piid = 2;
                      ESP_LOGW(TAG, ">>> 串口 舵机 = %u%% (%ums)", v_bright, (unsigned)us/1000); }
        } else if (!strncmp(line, "sensor", 6)) {
            sensor_tick();
            ESP_LOGI(TAG, ">>> 传感器：温度 %.1fC 湿度 %u%% 燃气 %dmV 等级 %u -> 7.3=%u 9.1=%u 8.1=%u",
                     (double)s_dht_t10/10, s_dht_h, mq2_read_mv(), v_dev_mode, v_ct, v_time, v_dev_mode);
        } else if (!strncmp(line, "info", 4)) {
            ESP_LOGI(TAG, "PID=0x%04X bound=%d | 电机=%u 舵机=%u%% | 温度=%.1fC(7.3=%u) 湿度=%u%%(9.1) 燃气等级=%u(8.1)",
                     ACTUATOR_PID, s_auth.bound, v_on, v_bright, (double)s_dht_t10/10, v_ct, s_dht_h, v_dev_mode);
        } else if (!strncmp(line, "factory", 7)) {
            ESP_LOGW(TAG, "串口 factory -> 擦身份重启");
            nvs_flash_erase(); vTaskDelay(pdMS_TO_TICKS(200)); esp_restart();
        }
    }
}

/** 回推某条属性给 App */
static void push_prop(uint8_t siid, uint16_t piid)
{
    if (!s_auth.logged_in || !gatt_miot_is_connected()) return;
    static miot_spec_value_t v;
    memset(&v, 0, sizeof(v));
    v.siid = siid; v.piid = piid;
    if (siid == 5 && piid == 1003){ v.type = MIOT_TYPE_U8;   v.val.u8  = v_batt;      }
    else if (siid == 7 && piid == 1)  { v.type = MIOT_TYPE_BOOL; v.val.u8  = v_on;        }
    else if (siid == 7 && piid == 2) { v.type = MIOT_TYPE_U8;  v.val.u8  = v_bright;   }
    else if (siid == 7 && piid == 3) { v.type = MIOT_TYPE_U16; v.val.u16 = v_ct;       }
    else if (siid == 7 && piid == 4) { v.type = MIOT_TYPE_U8;  v.val.u8  = v_light_mode;}
    else if (siid == 8 && piid == 1) { v.type = MIOT_TYPE_U8;  v.val.u8  = v_dev_mode; }
    else if (siid == 9 && piid == 1) { v.type = MIOT_TYPE_U32; v.val.u32 = v_time;      }
    else { v.type = MIOT_TYPE_U8; v.val.u8 = 0; }
    miot_device_send_props_changed(&s_dev, &v, 1);
    ESP_LOGI(TAG, "properties_changed %u.%u", siid, piid);
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

#if USE_CUSTOM_MAC
    { uint8_t base[6] = { 0x10, 0x00, 0x3B, 0xCE, BASE_MAC_B4, BASE_MAC_B5 }; esp_base_mac_addr_set(base); }
#endif

    gpio_config_t io = { .pin_bit_mask = 1ULL << BOOT_PIN, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&io);
    peripherals_init();                  /* ADC/DHT11/电机H桥/舵机 */
    xTaskCreate(btn_task, "btn", 3072, NULL, 3, NULL);
    xTaskCreate(cli_task, "cli", 4096, NULL, 3, NULL);

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    for (int i = 0; i < 6; i++) s_mac_air[i] = mac[5 - i];

    miot_port_esp32_crypto_init();
    fcnt_load();

    ESP_LOGI(TAG, "===== 一板三用 actuator（借补光灯 0x%04X）=====", ACTUATOR_PID);
    ESP_LOGI(TAG, "7.2 brightness->舵机  7.3 color-temp->灯光  7.4 场景->开/关灯+电机  5.1003->湿度  8.1->燃气等级");
    ESP_LOGI(TAG, "用法：米家 App → + → 添加设备 → 点补光灯 → 绑定");
    ESP_LOGI(TAG, "      串口 on 0|1 / servo N / sensor / info / factory");

    memset(&s_port, 0, sizeof(s_port));
    s_port.send_notify = gatt_miot_notify_spec;
    s_port.time_now    = port_time_now;
    s_port.random      = port_random;
    s_port.log         = port_log;

    miot_device_init(&s_dev, &s_port);
    miot_device_attach(&s_dev, n_props, sizeof(n_props) / sizeof(n_props[0]), dev_on_get, NULL, NULL);
    ESP_LOGI(TAG, "spec table: %u props", (unsigned)(sizeof(n_props) / sizeof(n_props[0])));

    miot_auth_port_t ap;
    memset(&ap, 0, sizeof(ap));
    ap.notify_0010 = gatt_miot_notify_auth_0010;
    ap.notify_0019 = gatt_miot_notify_auth_0019;
    ap.save        = id_save;
    ap.load        = id_load;
    ap.random      = port_random;
    miot_auth_init(&s_auth, &ap);

    uint32_t t0 = now_ms();
    miot_auth_prepare(&s_auth);
    ESP_LOGI(TAG, "ECDH 预生成 %lums", (unsigned long)(now_ms() - t0));

    if (nimble_port_init() != ESP_OK) { ESP_LOGE(TAG, "蓝牙协议栈初始化失败"); return; }
    esp_log_level_set("NimBLE", ESP_LOG_WARN);

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = NULL;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(ACTUATOR_NAME);
    gatt_miot_register_svcs();
    gatt_miot_bind(&s_auth, &s_dev);
    gatt_miot_set_pid(ACTUATOR_PID);
    ble_att_set_preferred_mtu(247);

    nimble_port_freertos_init(host_task);

    uint32_t last_adv = 0;

    for (;;) {
        uint32_t t = now_ms();
        miot_auth_poll(&s_auth, t);

        if (s_auth.logged_in && !s_logged_in) {
            s_logged_in = 1;
            miot_device_set_session_keys(&s_dev, miot_auth_session_keys(&s_auth));
            ESP_LOGI(TAG, "*** 会话建立（spec 通道就绪）***");
            /* 主动发 F0 版本交换帧（优化模型必需），再推全属性初值。 */
            miot_device_send_version_reply(&s_dev, s_dev.tid++);
            ESP_LOGI(TAG, "spec version exchange frame sent (op=0xF0)");
            {
                static miot_spec_value_t v[8];
                memset(v, 0, sizeof(v));
                v[0].siid=5; v[0].piid=1003; v[0].type=MIOT_TYPE_U8;   v[0].val.u8  = v_batt;
                v[1].siid=5; v[1].piid=1;    v[1].type=MIOT_TYPE_U8;   v[1].val.u8  = v_charge;
                v[2].siid=7; v[2].piid=1;    v[2].type=MIOT_TYPE_BOOL; v[2].val.u8  = v_on;
                v[3].siid=7; v[3].piid=2;    v[3].type=MIOT_TYPE_U8;   v[3].val.u8  = v_bright;
                v[4].siid=7; v[4].piid=3;    v[4].type=MIOT_TYPE_U16;  v[4].val.u16 = v_ct;
                v[5].siid=7; v[5].piid=4;    v[5].type=MIOT_TYPE_U8;   v[5].val.u8  = v_light_mode;
                v[6].siid=8; v[6].piid=1;    v[6].type=MIOT_TYPE_U8;   v[6].val.u8  = v_dev_mode;
                v[7].siid=9; v[7].piid=1;    v[7].type=MIOT_TYPE_U32;  v[7].val.u32 = v_time;
                miot_device_send_props_changed(&s_dev, v, 8);
                ESP_LOGI(TAG, "initial props pushed (all 8 props)");
            }
        }

        {
            uint8_t siid = s_dirty_siid;
            uint16_t piid = s_dirty_piid;
            if (piid) { s_dirty_siid = 0; s_dirty_piid = 0; push_prop(siid, piid); }
        }

        /* 每 5 秒采样传感器并推 4 条（温度 7.3 / 湿度 5.1003 / 湿度 9.1 / 燃气 8.1）*/
        {
            static uint32_t last_sensor;
            if (t - last_sensor >= 5000) {
                last_sensor = t;
                sensor_tick();
                if (s_auth.logged_in && gatt_miot_is_connected()) {
                    push_prop(7, 3);
                    push_prop(5, 1003);   /* 湿度 -> 页面「当前电量」胶囊 */
                    push_prop(9, 1);
                    push_prop(8, 1);
                }
            }
        }

        if (s_auth.bound != s_was_bound) {
            s_was_bound = s_auth.bound;
            ESP_LOGI(TAG, "*** %s ***", s_was_bound ? "绑定成功，广播切到已绑定形态" : "绑定状态被清除");
            build_frame(s_idx);
            adv_refresh();
        }

        {
            static bool win_was;
            bool win_now = win_active();
            if (win_was && !win_now) { build_frame(s_idx); adv_refresh(); }
            win_was = win_now;
        }

        if (!gatt_miot_is_connected()) {
            uint32_t period = s_ev_left > 0 ? EVENT_GAP_MS : ADV_PERIOD_MS;
            if (t - last_adv >= period) {
                last_adv = t;
                if (s_ev_left > 0) { s_ev_left--; s_fcnt++; }
                else { s_idx = 0; s_fcnt++; if ((s_fcnt % 10) == 0) fcnt_save(); }
                if (build_frame(s_idx) >= 0) adv_refresh();
            }
        }

        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
