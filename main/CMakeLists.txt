set(SRCS
    app_main.c
    bsp_display.c
    bsp_pmu.cpp
    bsp_imu.c
    wifi_app.c
    pc_link.c
    ui_manager.c
    ui_game.c
    ui_clock.c
    ui_idle.c
    ui_music.c
    ui_coding.c
    grokbot_player.c
    bsp_audio.c
    webrtc_ns/noise_suppression.c
    fonts/font_consolas_72.c
    fonts/font_weather_40.c
    fonts/font_cn_32.c
    fonts/font_cn_16.c
    fonts/font_bold_16.c
    fonts/font_bold_20.c
    fonts/font_bold_24.c
    fonts/font_bold_28.c
    fonts/font_bold_32.c
    fonts/font_bold_36.c
    cjson/cJSON.c
)

# GrokBot 表情动画图集（400x400/60fps，XOR+zlib，约 725KB）
idf_component_register(
    SRCS ${SRCS}
    INCLUDE_DIRS . cjson fonts
    EMBED_FILES grokbot.atlas
    PRIV_REQUIRES
        esp_driver_gpio
        esp_driver_spi
        esp_driver_i2c
        esp_driver_i2s
        esp_driver_usb_serial_jtag
        esp_stdio
        esp_timer
        XPowersLib
        esp_lcd_co5300
        esp_lcd_touch_cst9217
        esp_lvgl_adapter
        lvgl__lvgl
        waveshare__qmi8658
        esp_wifi
        esp_netif
        esp_event
        nvs_flash
        esp_http_client
        esp-tls
        mbedtls
)
