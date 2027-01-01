cmake_minimum_required(VERSION 3.22)

idf_component_register(
    SRCS
        "main.c" "gfx.c" "fpga_tx.c" "fpga_rx.c" "fpga_common.c" "pwrmgr.c"
        "sd_card.c" "sd_publish.c" "cart_link.c" "cart_bulk.c" "cart_mapper.c" "cart_rtc.c"
        "cart_backup.c" "virtual_cart.c" "rom_browser.c" "pc_backup.c" "pc_sd.c"
        "audio_out.c" "resampler.c" "music_player.c" "bt_audio.c" "audio_backend.c" "fpga_audio.c" "playlists.c" "library.c" "song_quiz.c" "alarm_sound.c" "artist_sort.c" "home.c" "id3.c"
        "sound_fx.c" "loudness_scan.c" "gb_mode.c" "game_table.c" "games.c"
    INCLUDE_DIRS "."
    REQUIRES
        images esp_driver_uart esp_driver_spi esp_driver_gpio esp_driver_sdmmc
        nvs_flash fatfs sdmmc
        common battery button osd menu_mgr settings mutex
        console crc mbedtls json
        bt esp_ringbuf minimp3 esp_driver_i2s
)
