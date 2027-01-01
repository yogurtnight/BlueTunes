cmake_minimum_required(VERSION 3.22)
project(chromatic_firmware_host_tests C)
set(CMAKE_C_STANDARD 11)
set(FW_ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
set(LV_ROOT "${FW_ROOT}/managed_components/lvgl__lvgl")
file(GLOB_RECURSE LV_SOURCES "${LV_ROOT}/src/*.c")
add_library(lvgl_host STATIC ${LV_SOURCES})
target_compile_definitions(lvgl_host PUBLIC LV_CONF_SKIP LV_COLOR_DEPTH=16 LV_MEM_SIZE=262144 LV_LVGL_H_INCLUDE_SIMPLE "CONFIG_CHROMATIC_FW_VER_STR=\"1.0.0 (4.2)\"")
target_include_directories(lvgl_host PUBLIC "${LV_ROOT}" "stubs")
set(FW_INCLUDES main components/common components/dlist components/button components/settings components/mutex components/osd components/osd/system components/osd/status components/menu_mgr components/tab)
foreach(DIR ${FW_INCLUDES})
  target_include_directories(lvgl_host PUBLIC "${FW_ROOT}/${DIR}")
endforeach()
add_executable(osd_test osd_test.c
  "${FW_ROOT}/components/osd/system/rom_browser_ui.c"
  "${FW_ROOT}/components/osd/system/cart_backup_ui.c"
  "${FW_ROOT}/components/osd/status/fw.c"
  "${FW_ROOT}/components/osd/system/about.c" "${FW_ROOT}/components/osd/system/extras.c" "${FW_ROOT}/components/osd/system/high_scores.c" "${FW_ROOT}/components/osd/system/px_draw.c"
  "${FW_ROOT}/components/osd/system/quiz_ui.c" "${FW_ROOT}/components/osd/system/ping_pong.c" "${FW_ROOT}/components/osd/system/bricks.c" "${FW_ROOT}/components/osd/system/stopwatch.c" "${FW_ROOT}/components/osd/system/countdown.c" "${FW_ROOT}/components/osd/system/calculator.c"
  "${FW_ROOT}/components/tab/tab_shared.c" "${FW_ROOT}/components/tab/tab_list/tab_list.c"
  "${FW_ROOT}/components/images/img_arrow_up.c" "${FW_ROOT}/components/images/img_arrow_down.c"
  "${FW_ROOT}/components/menu_mgr/menu_mgr.c"
  "${FW_ROOT}/components/common/osd_shared.c" "${FW_ROOT}/components/common/lang.c" "${FW_ROOT}/components/common/lang_table.c"
  "${FW_ROOT}/components/fonts/fingfai.c"
  "${FW_ROOT}/components/fonts/jf_dot_k14.c"
  "${FW_ROOT}/components/fonts/fusion10.c" "${FW_ROOT}/components/fonts/fusion10_zhs.c" "${FW_ROOT}/components/fonts/fusion10_zht.c"
  "${FW_ROOT}/components/images/menu_system.c"
  "${FW_ROOT}/components/images/menu_backups_accent.c"
  "${FW_ROOT}/components/images/menu_status.c"
  "${FW_ROOT}/components/images/img_chromatic.c"
  "${FW_ROOT}/components/images/img_magician_hat.c"
  "${FW_ROOT}/components/images/img_magician_wand.c")
target_link_libraries(osd_test PRIVATE lvgl_host m)
add_executable(language_test language_test.c
  "${FW_ROOT}/components/osd/status/language.c"
  "${FW_ROOT}/components/common/osd_shared.c" "${FW_ROOT}/components/common/lang.c" "${FW_ROOT}/components/common/lang_table.c"
  "${FW_ROOT}/components/fonts/fingfai.c"
  "${FW_ROOT}/components/fonts/jf_dot_k14.c"
  "${FW_ROOT}/components/fonts/fusion10.c" "${FW_ROOT}/components/fonts/fusion10_zhs.c" "${FW_ROOT}/components/fonts/fusion10_zht.c"
  "${FW_ROOT}/components/images/img_arrow_up.c" "${FW_ROOT}/components/images/img_arrow_down.c")
target_link_libraries(language_test PRIVATE lvgl_host m)
add_test(NAME language_menu COMMAND language_test)
add_executable(pc_mode_test pc_mode_test.c "${FW_ROOT}/components/osd/system/pc_backup_mode.c")
target_compile_options(pc_mode_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(pc_mode_test PRIVATE -Wl,--gc-sections)
target_link_libraries(pc_mode_test PRIVATE lvgl_host m)
add_executable(pc_home_test pc_home_test.c)
target_compile_options(pc_home_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(pc_home_test PRIVATE -Wl,--gc-sections)
target_link_libraries(pc_home_test PRIVATE lvgl_host m)
enable_testing()
add_test(NAME pc_mode_home COMMAND pc_home_test)
add_test(NAME backups_menu COMMAND osd_test)
# SD GAMES on a made-up card: memfs.h replaces the files of these.
set(SD_GAMES_SOURCES sd_games_test.c "${FW_ROOT}/main/rom_browser.c" "${FW_ROOT}/main/games.c" "${FW_ROOT}/main/game_table.c" "${FW_ROOT}/main/gb_mode.c")
set_source_files_properties(${SD_GAMES_SOURCES} PROPERTIES COMPILE_OPTIONS "-include;${CMAKE_CURRENT_LIST_DIR}/memfs.h")
add_executable(sd_games_test ${SD_GAMES_SOURCES} memfs.c "${FW_ROOT}/components/osd/system/rom_browser_ui.c")
target_include_directories(sd_games_test BEFORE PRIVATE memfs_stubs library_stubs)
target_link_libraries(sd_games_test PRIVATE lvgl_host m)
add_test(NAME sd_games COMMAND sd_games_test)
add_test(NAME pc_mode_lifecycle COMMAND pc_mode_test)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_test(NAME qspi_input_timing COMMAND "${Python3_EXECUTABLE}"
  "${CMAKE_CURRENT_LIST_DIR}/qspi_timing_test.py" --cc "${CMAKE_C_COMPILER}")

find_path(CJSON_SOURCE_DIR cJSON.c PATHS "$ENV{IDF_PATH}/components/json/cJSON" "$ENV{HOME}/esp-idf/components/json/cJSON" REQUIRED)
add_executable(sd_files_test sd_files_test.c "${CJSON_SOURCE_DIR}/cJSON.c" "${FW_ROOT}/main/sd_publish.c")
target_include_directories(sd_files_test PRIVATE "${CJSON_SOURCE_DIR}")
target_compile_options(sd_files_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(sd_files_test PRIVATE -Wl,--gc-sections)
target_link_libraries(sd_files_test PRIVATE lvgl_host m)
add_test(NAME sd_files COMMAND sd_files_test)
add_executable(sd_mount_test sd_mount_test.c)
target_link_libraries(sd_mount_test PRIVATE lvgl_host m)
add_test(NAME sd_mount COMMAND sd_mount_test)

add_executable(virtual_geometry_test virtual_geometry_test.c "${FW_ROOT}/main/cart_mapper.c")
target_compile_options(virtual_geometry_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(virtual_geometry_test PRIVATE -Wl,--gc-sections)
target_link_libraries(virtual_geometry_test PRIVATE lvgl_host m)
add_test(NAME virtual_small_ram COMMAND virtual_geometry_test ram)
add_test(NAME virtual_rom_extent COMMAND virtual_geometry_test rom)
add_test(NAME virtual_folder_paths COMMAND virtual_geometry_test paths)

add_executable(virtual_transition_test virtual_transition_test.c "${FW_ROOT}/main/cart_rtc.c")
target_compile_options(virtual_transition_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(virtual_transition_test PRIVATE -Wl,--gc-sections)
target_link_libraries(virtual_transition_test PRIVATE lvgl_host m)
if(DEFINED VIRTUAL_CART_TEST_SOURCE)
  target_compile_definitions(virtual_transition_test PRIVATE CM_VIRTUAL_CART_SOURCE="${VIRTUAL_CART_TEST_SOURCE}")
endif()
add_test(NAME virtual_final_save COMMAND virtual_transition_test)

# Audio mod: resampler (no ESP-IDF or LVGL needed)
add_executable(resampler_test resampler_test.c "${FW_ROOT}/main/resampler.c")
target_include_directories(resampler_test PRIVATE "${FW_ROOT}/main")
target_link_libraries(resampler_test PRIVATE m)

# Audio mod: MUSIC tab in the name font (tags, Japanese, Korean, accents)
add_executable(music_ui_test music_ui_test.c
  "${FW_ROOT}/components/osd/system/audio_ui.c"
  "${FW_ROOT}/components/common/osd_shared.c" "${FW_ROOT}/components/common/lang.c" "${FW_ROOT}/components/common/lang_table.c"
  "${FW_ROOT}/components/fonts/fingfai.c"
  "${FW_ROOT}/components/fonts/jf_dot_k14.c"
  "${FW_ROOT}/components/fonts/fusion10.c" "${FW_ROOT}/components/fonts/fusion10_zhs.c" "${FW_ROOT}/components/fonts/fusion10_zht.c")
target_include_directories(music_ui_test PRIVATE "${FW_ROOT}/components/osd/status")
target_link_libraries(music_ui_test PRIVATE lvgl_host m)
add_test(NAME music_ui COMMAND music_ui_test)

# SYSTEM: Extras (ping_pong.c and calculator.c are included by their tests)
add_executable(extras_test extras_test.c
  "${FW_ROOT}/components/osd/system/extras.c" "${FW_ROOT}/components/osd/system/high_scores.c" "${FW_ROOT}/components/osd/system/bricks.c" "${FW_ROOT}/components/osd/system/stopwatch.c" "${FW_ROOT}/components/osd/system/countdown.c" "${FW_ROOT}/components/osd/system/px_draw.c" "${FW_ROOT}/components/osd/system/quiz_ui.c" "${FW_ROOT}/components/osd/system/calculator.c"
  "${FW_ROOT}/components/common/osd_shared.c" "${FW_ROOT}/components/common/lang.c" "${FW_ROOT}/components/common/lang_table.c"
  "${FW_ROOT}/components/fonts/fingfai.c"
  "${FW_ROOT}/components/fonts/jf_dot_k14.c"
  "${FW_ROOT}/components/fonts/fusion10.c" "${FW_ROOT}/components/fonts/fusion10_zhs.c" "${FW_ROOT}/components/fonts/fusion10_zht.c")
target_link_libraries(extras_test PRIVATE lvgl_host m)
add_test(NAME extras COMMAND extras_test)
add_executable(calculator_test calculator_test.c
  "${FW_ROOT}/components/osd/system/px_draw.c"
  "${FW_ROOT}/components/common/osd_shared.c" "${FW_ROOT}/components/common/lang.c" "${FW_ROOT}/components/common/lang_table.c"
  "${FW_ROOT}/components/fonts/fingfai.c"
  "${FW_ROOT}/components/fonts/jf_dot_k14.c"
  "${FW_ROOT}/components/fonts/fusion10.c" "${FW_ROOT}/components/fonts/fusion10_zhs.c" "${FW_ROOT}/components/fonts/fusion10_zht.c")
target_link_libraries(calculator_test PRIVATE lvgl_host m)
add_test(NAME calculator COMMAND calculator_test)
add_executable(bricks_test bricks_test.c
  "${FW_ROOT}/components/osd/system/px_draw.c" "${FW_ROOT}/components/osd/system/high_scores.c"
  "${FW_ROOT}/components/common/osd_shared.c" "${FW_ROOT}/components/common/lang.c" "${FW_ROOT}/components/common/lang_table.c"
  "${FW_ROOT}/components/fonts/fingfai.c"
  "${FW_ROOT}/components/fonts/jf_dot_k14.c"
  "${FW_ROOT}/components/fonts/fusion10.c" "${FW_ROOT}/components/fonts/fusion10_zhs.c" "${FW_ROOT}/components/fonts/fusion10_zht.c")
target_link_libraries(bricks_test PRIVATE lvgl_host m)
add_test(NAME bricks COMMAND bricks_test)

# Audio mod: MP3 tags
add_executable(id3_test id3_test.c "${FW_ROOT}/main/id3.c")
target_include_directories(id3_test PRIVATE "${FW_ROOT}/main")
target_link_libraries(id3_test PRIVATE m)
add_test(NAME id3_tags COMMAND id3_test)

add_executable(sound_fx_test sound_fx_test.c "${FW_ROOT}/main/sound_fx.c" "${FW_ROOT}/main/alarm_sound.c")
target_include_directories(sound_fx_test PRIVATE "${FW_ROOT}/main")
target_link_libraries(sound_fx_test PRIVATE m)
add_test(NAME sound_fx COMMAND sound_fx_test)

# The firmware's patched minimp3 build, and a second decoder sharing its scratch.
include("${FW_ROOT}/components/minimp3/patch_minimp3.cmake")
chromatic_patch_minimp3("${FW_ROOT}/components/minimp3/minimp3.h" "${CMAKE_CURRENT_BINARY_DIR}/minimp3_patched/minimp3_patched.h")
add_executable(mp3dec_test mp3dec_test.c "${FW_ROOT}/components/minimp3/minimp3_impl.c")
target_compile_definitions(mp3dec_test PRIVATE MINIMP3_HOST_TEST)
target_include_directories(mp3dec_test PRIVATE "${FW_ROOT}/components/minimp3" "${CMAKE_CURRENT_BINARY_DIR}/minimp3_patched")
target_compile_options(mp3dec_test PRIVATE -O2 -Wno-unused-function)
target_link_libraries(mp3dec_test PRIVATE m)
set(MP3_FIXTURES "${CMAKE_CURRENT_BINARY_DIR}/mp3-fixtures")
file(MAKE_DIRECTORY "${MP3_FIXTURES}")
execute_process(COMMAND ffmpeg -loglevel error -y -f lavfi -i "sine=frequency=440:duration=6:sample_rate=44100" -ac 2 -b:a 128k "${MP3_FIXTURES}/cbr.mp3")
execute_process(COMMAND ffmpeg -loglevel error -y -f lavfi -i "anoisesrc=d=6:c=pink:r=44100:a=0.3" -ac 2 -q:a 4 "${MP3_FIXTURES}/vbr.mp3")
# Songs for sound check: a quiet one (with a tag) and a loud one, 60 s, music-like (varying level).
execute_process(COMMAND ffmpeg -loglevel error -y -f lavfi -i "anoisesrc=d=60:c=pink:r=44100:a=0.7" -af "volume='0.6+0.4*sin(2*PI*t/3.7)':eval=frame" -ac 2 -b:a 128k -metadata title=Quiet "${MP3_FIXTURES}/quiet.mp3")
execute_process(COMMAND ffmpeg -loglevel error -y -f lavfi -i "anoisesrc=d=60:c=white:r=48000:a=0.9" -af "volume='0.6+0.4*sin(2*PI*t/4.3)':eval=frame" -ac 2 -q:a 2 "${MP3_FIXTURES}/loud.mp3")
add_test(NAME mp3dec_shared COMMAND mp3dec_test "${MP3_FIXTURES}/cbr.mp3" "${MP3_FIXTURES}/vbr.mp3")

add_executable(loudness_scan_test loudness_scan_test.c "${FW_ROOT}/main/loudness_scan.c" "${FW_ROOT}/main/sound_fx.c"
  "${FW_ROOT}/components/minimp3/minimp3_impl.c")
target_compile_definitions(loudness_scan_test PRIVATE MINIMP3_HOST_TEST)
target_include_directories(loudness_scan_test PRIVATE "${FW_ROOT}/main" "${FW_ROOT}/components/minimp3" "${CMAKE_CURRENT_BINARY_DIR}/minimp3_patched")
target_compile_options(loudness_scan_test PRIVATE -O2 -Wno-unused-function)
target_link_libraries(loudness_scan_test PRIVATE m)
add_test(NAME loudness_scan COMMAND loudness_scan_test "${MP3_FIXTURES}/quiet.mp3" "${MP3_FIXTURES}/loud.mp3" "${CMAKE_CURRENT_BINARY_DIR}/loudness-cache.txt")

add_executable(gb_mode_test gb_mode_test.c "${FW_ROOT}/main/gb_mode.c")
target_include_directories(gb_mode_test PRIVATE "${FW_ROOT}/main")
add_test(NAME gb_mode COMMAND gb_mode_test)

add_executable(home_ui_test home_ui_test.c "${FW_ROOT}/components/osd/system/home_ui.c"
  "${FW_ROOT}/components/common/osd_shared.c" "${FW_ROOT}/components/common/lang.c" "${FW_ROOT}/components/common/lang_table.c" "${FW_ROOT}/components/fonts/fingfai.c"
  "${FW_ROOT}/components/fonts/jf_dot_k14.c" "${FW_ROOT}/components/fonts/fusion10.c" "${FW_ROOT}/components/fonts/fusion10_zhs.c" "${FW_ROOT}/components/fonts/fusion10_zht.c")
target_link_libraries(home_ui_test PRIVATE lvgl_host m)
add_test(NAME home_ui COMMAND home_ui_test)

add_executable(builtin_rom_test builtin_rom_test.c "${FW_ROOT}/main/cart_mapper.c" "${FW_ROOT}/main/cart_rtc.c")
target_compile_options(builtin_rom_test PRIVATE -ffunction-sections -fdata-sections)
target_link_options(builtin_rom_test PRIVATE -Wl,--gc-sections)
target_link_libraries(builtin_rom_test PRIVATE lvgl_host m)
add_test(NAME builtin_rom COMMAND builtin_rom_test)

# Music by artist, album, song, genre and year
add_executable(library_test library_test.c "${FW_ROOT}/main/artist_sort.c")
target_include_directories(library_test BEFORE PRIVATE "library_stubs" "stubs" "${FW_ROOT}/main" "${FW_ROOT}/components/common")
target_compile_definitions(library_test PRIVATE MUSIC_ROOT="${CMAKE_CURRENT_BINARY_DIR}/library-fixture")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/library-fixture")
add_test(NAME library_index COMMAND library_test)

add_executable(artist_sort_test artist_sort_test.c "${FW_ROOT}/main/artist_sort.c")
target_include_directories(artist_sort_test PRIVATE "${FW_ROOT}/main")
add_test(NAME artist_sort COMMAND artist_sort_test)

# Song Quiz: its rules
add_executable(song_quiz_test song_quiz_test.c)
target_include_directories(song_quiz_test PRIVATE "stubs" "${FW_ROOT}/main" "${FW_ROOT}/components/osd/system")
add_test(NAME song_quiz COMMAND song_quiz_test)
