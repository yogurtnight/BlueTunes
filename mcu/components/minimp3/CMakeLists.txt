# minimp3 (https://github.com/lieff/minimp3), public domain / CC0.
# Download minimp3.h from that repository and place it next to this file.
set(MINIMP3_SRC "${CMAKE_CURRENT_LIST_DIR}/minimp3.h")
if(NOT EXISTS "${MINIMP3_SRC}")
    message(FATAL_ERROR
        "components/minimp3/minimp3.h is missing. Download it from "
        "https://github.com/lieff/minimp3 (the single file minimp3.h) and put it in "
        "${CMAKE_CURRENT_LIST_DIR}")
endif()

# mp3dec_decode_frame() keeps ~16 KB of scratch space on the stack. On the
# Chromatic, with Bluetooth running, there is rarely 21 KB of contiguous free
# RAM for a task stack that big. Make a patched copy of the decoder that uses a
# separately allocated scratch buffer instead (see minimp3_impl.c). The
# original minimp3.h is not modified.
file(READ "${MINIMP3_SRC}" MP3_TEXT)
string(FIND "${MP3_TEXT}" "mp3dec_scratch_t scratch;" MP3_DECL_POS)
if(MP3_DECL_POS EQUAL -1)
    message(FATAL_ERROR "minimp3.h doesn't look like the expected version (no 'mp3dec_scratch_t scratch;'). "
                        "Use the current minimp3.h from https://github.com/lieff/minimp3")
endif()
string(REPLACE "mp3dec_scratch_t scratch;"
               "mp3dec_scratch_t *scratch_p = (mp3dec_scratch_t *)g_minimp3_scratch;" MP3_TEXT "${MP3_TEXT}")
string(REPLACE "&scratch," "scratch_p," MP3_TEXT "${MP3_TEXT}")
string(REPLACE "&scratch)" "scratch_p)" MP3_TEXT "${MP3_TEXT}")
string(REPLACE "scratch." "scratch_p->" MP3_TEXT "${MP3_TEXT}")
string(REGEX MATCH "[^a-zA-Z_]scratch[^_a-zA-Z]" MP3_LEFTOVER "${MP3_TEXT}")
if(MP3_LEFTOVER)
    message(FATAL_ERROR "Could not patch minimp3.h scratch usage; send this error to the person who made the mod.")
endif()
set(MP3_PATCHED_DIR "${CMAKE_CURRENT_BINARY_DIR}/minimp3_patched")
file(WRITE "${MP3_PATCHED_DIR}/minimp3_patched.h" "${MP3_TEXT}")

idf_component_register(SRCS "minimp3_impl.c"
                       INCLUDE_DIRS "."
                       PRIV_INCLUDE_DIRS "${MP3_PATCHED_DIR}")

# Re-run CMake if minimp3.h changes.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MINIMP3_SRC}")

# minimp3 is third-party code; don't let its warnings fail our build.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-unused-function -Wno-unused-variable -Wno-maybe-uninitialized)
