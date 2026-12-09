# minimp3 (https://github.com/lieff/minimp3), public domain / CC0.
# Download minimp3.h from that repository and place it next to this file.
if(NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/minimp3.h")
    message(FATAL_ERROR
        "components/minimp3/minimp3.h is missing. Download it from "
        "https://github.com/lieff/minimp3 (the single file minimp3.h) and put it in "
        "${CMAKE_CURRENT_LIST_DIR}")
endif()

idf_component_register(SRCS "minimp3_impl.c"
                       INCLUDE_DIRS ".")

# minimp3 is third-party code; don't let its warnings fail our build.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-unused-function -Wno-unused-variable -Wno-maybe-uninitialized)
