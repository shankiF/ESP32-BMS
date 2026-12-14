/**
 * lcd_st7789 — ST7789 SPI 驱动
 *
 * 初始化序列寄存器集合与原固件一致（C5/B2/B7/BB/C0/C2/C3/C4/C6/D0/E8/E9/E0/E1），
 * 采用 ST7789V 240×320 通用厂商初始化参数。
 */
#include "lcd_display.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_check.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

static const char *TAG = "car_lcd";

#define LCD_HOST        SPI2_HOST
#define PIN_SCK         6
#define PIN_MOSI        7
#define PIN_CS          3
#define PIN_DC          2
#define PIN_RST         10
#define PIN_BL          5

#define LCD_SPI_HZ      (40 * 1000 * 1000)

#define ST7789_CMD_SWRESET  0x01
#define ST7789_CMD_SLPOUT   0x11
#define ST7789_CMD_NORON    0x13
#define ST7789_CMD_INVOFF   0x20
#define ST7789_CMD_INVON    0x21
#define ST7789_CMD_DISPON   0x29
#define ST7789_CMD_CASET    0x2A
#define ST7789_CMD_RASET    0x2B
#define ST7789_CMD_RAMWR    0x2C
#define ST7789_CMD_MADCTL   0x36
#define ST7789_CMD_COLMOD   0x3A

#define MADCTL_MV   0x20
#define MADCTL_MX   0x40
#define MADCTL_MY   0x80

static esp_lcd_panel_io_handle_t s_io;
static bool    s_rot180;
static uint8_t s_brightness = 80;
static SemaphoreHandle_t s_tx_done;      /* DMA 颜色传输完成信号 */

/* 颜色数据传输完成回调（tx_color 为异步，必须等完成才能复用行缓冲） */
static bool lcd_color_trans_done(esp_lcd_panel_io_handle_t io,
                                 esp_lcd_panel_io_event_data_t *edata,
                                 void *user_ctx)
{
    BaseType_t hp = pdFALSE;
    xSemaphoreGiveFromISR(s_tx_done, &hp);
    return hp == pdTRUE;
}

/* 行缓冲（分带渲染），由 lcd_draw.c 使用 */
static uint16_t *s_band_fb;
static int       s_band_y;
static int       s_band_h;

uint16_t *lcd_band_fb(void)  { return s_band_fb; }
int       lcd_band_y(void)   { return s_band_y; }
int       lcd_band_h(void)   { return s_band_h; }

static esp_err_t lcd_cmd(uint8_t cmd, const uint8_t *param, size_t plen)
{
    return esp_lcd_panel_io_tx_param(s_io, cmd, param, plen);
}

/* ST7789V 240×320 厂商初始化序列 */
static esp_err_t lcd_init_sequence(void)
{
    esp_err_t err;
    struct { uint8_t cmd; uint8_t data[16]; uint8_t len; uint16_t delay_ms; } seq[] = {
        {ST7789_CMD_SWRESET, {0}, 0, 150},
        {ST7789_CMD_SLPOUT,  {0}, 0, 120},
        {ST7789_CMD_COLMOD,  {0x55}, 1, 10},                 /* RGB565 */
        {0xB2, {0x0C, 0x0C, 0x00, 0x33, 0x33}, 5, 0},        /* PORCTRL */
        {0xB7, {0x35}, 1, 0},                                /* GCTRL */
        {0xBB, {0x19}, 1, 0},                                /* VCOMS */
        {0xC0, {0x2C}, 1, 0},                                /* LCMCTRL */
        {0xC2, {0x01}, 1, 0},                                /* VDVVRHEN */
        {0xC3, {0x12}, 1, 0},                                /* VRHS */
        {0xC4, {0x20}, 1, 0},                                /* VDVS */
        {0xC5, {0x20}, 1, 0},                                /* VCOM 微调 */
        {0xC6, {0x0F}, 1, 0},                                /* FRCTRL2 60Hz */
        {0xD0, {0xA4, 0xA1}, 2, 0},                          /* PWCTRL1 */
        {0xE8, {0x10}, 1, 0},                                /* 厂商时序 */
        {0xE9, {0x11}, 1, 0},
        {0xE0, {0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F,
                0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23}, 14, 0},  /* PVGAMCTRL */
        {0xE1, {0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2C, 0x3F,
                0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23}, 14, 0},  /* NVGAMCTRL */
        {ST7789_CMD_INVON,   {0}, 0, 10},
        {ST7789_CMD_NORON,   {0}, 0, 10},
        {ST7789_CMD_DISPON,  {0}, 0, 120},
    };
    for (size_t i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
        err = lcd_cmd(seq[i].cmd, seq[i].data, seq[i].len);
        ESP_RETURN_ON_ERROR(err, TAG, "cmd %02X failed", seq[i].cmd);
        if (seq[i].delay_ms) vTaskDelay(pdMS_TO_TICKS(seq[i].delay_ms));
    }
    return ESP_OK;
}

/* 可视区高度与 Y 偏移（Web 可配，默认 320×170 无偏移） */
static int s_height = LCD_HEIGHT_DEF;
static int s_yoff   = 0;

int  lcd_height(void)        { return s_height; }
void lcd_set_height(int h)
{
    if (h < 60) h = 60;
    if (h > LCD_HEIGHT_PHYS) h = LCD_HEIGHT_PHYS;
    s_height = h;
}

int  lcd_y_offset(void)      { return s_yoff; }
void lcd_set_y_offset(int y)
{
    if (y < 0) y = 0;
    if (y > LCD_HEIGHT_PHYS - 60) y = LCD_HEIGHT_PHYS - 60;
    s_yoff = y;
}

static void lcd_set_window(int x0, int y0, int x1, int y1)
{
    uint8_t d[4];
    d[0] = x0 >> 8; d[1] = x0 & 0xFF; d[2] = x1 >> 8; d[3] = x1 & 0xFF;
    lcd_cmd(ST7789_CMD_CASET, d, 4);
    d[0] = y0 >> 8; d[1] = y0 & 0xFF; d[2] = y1 >> 8; d[3] = y1 & 0xFF;
    lcd_cmd(ST7789_CMD_RASET, d, 4);
    lcd_cmd(ST7789_CMD_RAMWR, NULL, 0);
}

static void backlight_apply(void)
{
    uint32_t duty = ((uint32_t)s_brightness * 1023) / 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static esp_err_t backlight_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 20000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "backlight timer failed");
    ledc_channel_config_t ch = {
        .gpio_num = PIN_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&ch), TAG, "backlight channel failed");
    return ESP_OK;
}

esp_err_t lcd_display_init(void)
{
    esp_err_t err;

    /* 背光（先灭屏再初始化） */
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_BL,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(PIN_BL, 0);
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "lcd_backlight_init failed");

    /* 复位脚 */
    io.pin_bit_mask = 1ULL << PIN_RST;
    gpio_config(&io);
    gpio_set_level(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    /* SPI 总线 */
    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = PIN_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_WIDTH * LCD_BAND_H * 2 + 8,
    };
    err = spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO);
    ESP_RETURN_ON_ERROR(err, TAG, "spi_bus_initialize failed");

    s_tx_done = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_tx_done != NULL, ESP_ERR_NO_MEM, TAG, "no sem");

    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = PIN_CS,
        .dc_gpio_num = PIN_DC,
        .spi_mode = 0,
        .pclk_hz = LCD_SPI_HZ,
        .trans_queue_depth = 4,
        .on_color_trans_done = lcd_color_trans_done,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &s_io);
    ESP_RETURN_ON_ERROR(err, TAG, "panel io failed");

    err = lcd_init_sequence();
    ESP_RETURN_ON_ERROR(err, TAG, "lcd_init_sequence failed");

    /* 行缓冲 */
    s_band_fb = heap_caps_malloc(LCD_WIDTH * LCD_BAND_H * sizeof(uint16_t),
                                 MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(s_band_fb != NULL, ESP_ERR_NO_MEM, TAG,
                        "no memory for LCD line buffer");

    lcd_set_rotate180(false);
    lcd_clear_all();            /* 必须：GRAM 上电为噪点，先整屏清黑 */
    lcd_set_brightness(s_brightness);
    backlight_apply();
    ESP_LOGI(TAG, "ST7789 ready (%dx%d visible, phys %d)", LCD_WIDTH, s_height,
             LCD_HEIGHT_PHYS);
    return ESP_OK;
}

void lcd_set_brightness(uint8_t pct)
{
    if (pct > 100) pct = 100;
    s_brightness = pct;
    backlight_apply();
}

void lcd_set_rotate180(bool rot180)
{
    s_rot180 = rot180;
    /* 横屏 320×240：MV|MX；旋转 180°：MV|MY */
    uint8_t madctl = MADCTL_MV | (rot180 ? MADCTL_MY : MADCTL_MX);
    lcd_cmd(ST7789_CMD_MADCTL, &madctl, 1);
}

void lcd_band_begin(int band_y, int band_h, uint16_t bg)
{
    s_band_y = band_y;
    s_band_h = band_h;
    for (int i = 0; i < LCD_WIDTH * band_h; i++) s_band_fb[i] = bg;
}

/* 刷写当前带；yoff 为额外偏移（清屏用 0，正常绘制用可视区偏移） */
static void band_flush_offset(int yoff)
{
    lcd_set_window(0, s_band_y + yoff, LCD_WIDTH - 1,
                   s_band_y + s_band_h - 1 + yoff);
    /* 字节序：ST7789 要求每像素 MSB 先发，而 C3 内存为小端 —— 发送前原地交换 */
    int n = LCD_WIDTH * s_band_h;
    for (int i = 0; i < n; i++) {
        s_band_fb[i] = (uint16_t)((s_band_fb[i] << 8) | (s_band_fb[i] >> 8));
    }
    esp_lcd_panel_io_tx_color(s_io, ST7789_CMD_RAMWR, s_band_fb,
                              n * sizeof(uint16_t));
    /* tx_color 是异步的（trans_queue_depth=4）：必须等待 DMA 完成再返回，
       否则下一次 lcd_band_begin 会覆盖正在发送的数据，屏幕出现内容重复 */
    xSemaphoreTake(s_tx_done, pdMS_TO_TICKS(500));
}

/* 旋转 180° 时行地址从底部起算，偏移需镜像 */
static int eff_yoff(void)
{
    return s_rot180 ? (LCD_HEIGHT_PHYS - s_height - s_yoff) : s_yoff;
}

void lcd_band_flush(void)
{
    band_flush_offset(eff_yoff());
}

void lcd_clear_all_color(uint16_t bg)
{
    for (int i = 0; i < LCD_NUM_BANDS_MAX; i++) {
        int y = i * LCD_BAND_H;
        int h = LCD_HEIGHT_PHYS - y;
        if (h > LCD_BAND_H) h = LCD_BAND_H;
        lcd_band_begin(y, h, bg);
        band_flush_offset(0);       /* 清整个 GRAM，不受可视偏移影响 */
    }
}

void lcd_clear_all(void) { lcd_clear_all_color(LCD_COLOR_BG); }
