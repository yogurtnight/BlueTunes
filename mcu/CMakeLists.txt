cmake_minimum_required(VERSION 3.5)

add_definitions(-DLV_LVGL_H_INCLUDE_SIMPLE)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(mcu_fw)

# Speed: the project is built for debugging (-Og), which is fine for ESP-IDF
# itself (and keeps its fast-RAM code small), but the menus (LVGL, OSD) and
# BlueTunes' own code (music, sound) run much faster optimized. None of these
# put code in IRAM, so the fast RAM the audio buffers use stays as it is.
foreach(comp main lvgl__lvgl osd menu_mgr tab)
    if(TARGET __idf_${comp})
        idf_component_get_property(lib ${comp} COMPONENT_LIB)
        # -O2 looks deeper and raises warnings -Og never did (often false
        # alarms); keep them as warnings, not build errors.
        target_compile_options(${lib} PRIVATE -O2
            -Wno-error=format-truncation -Wno-error=maybe-uninitialized
            -Wno-error=stringop-truncation -Wno-error=stringop-overflow -Wno-error=array-bounds)
    endif()
endforeach()
