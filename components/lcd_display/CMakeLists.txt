# LCD 显示组件：ST7789 驱动 + 分带渲染 + UI 布局引擎
idf_component_register(
    SRCS "lcd_st7789.c" "lcd_draw.c" "ui_layout.c" "ui_main.c" "lcd_font_data.c" "qrcode_data.c" "splash_img.c" "boot_anim.c"
    INCLUDE_DIRS "include"
    EMBED_FILES "boot_anim_panda.bin" "boot_anim_moto.bin" "boot_anim_rabbit.bin" "boot_anim_julie.bin"
    REQUIRES driver esp_lcd esp_timer bms_comm ctrl_comm range_est temp_health nvs_config
    PRIV_REQUIRES esp_driver_ledc esp_driver_spi esp_driver_gpio
)
