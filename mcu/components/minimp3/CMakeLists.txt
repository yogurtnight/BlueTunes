# minimp3 (https://github.com/lieff/minimp3), public domain / CC0.
# Download minimp3.h from that repository and place it next to this file.
set(MINIMP3_SRC "${CMAKE_CURRENT_LIST_DIR}/minimp3.h")
set(MP3_PATCHED_DIR "${CMAKE_CURRENT_BINARY_DIR}/minimp3_patched")

# ESP-IDF first runs every component's CMakeLists in a quick "early
# expansion" pass just to collect dependencies. Only do the real work later.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(NOT EXISTS "${MINIMP3_SRC}")
        message(FATAL_ERROR
            "components/minimp3/minimp3.h is missing. Download it from "
            "https://github.com/lieff/minimp3 (the single file minimp3.h) and put it in "
            "${CMAKE_CURRENT_LIST_DIR}")
    endif()

    # Make a patched copy of the decoder (the original minimp3.h is not
    # modified) whose working memory is allocated by minimp3_impl.c: off the
    # task stack, and with the big float arrays in IRAM. Anything left
    # unpatched fails to compile ("'scratch' undeclared").
    file(READ "${MINIMP3_SRC}" MP3_TEXT)

    # Exact pieces of minimp3.h this patch rewrites. If any is missing, this
    # copy of minimp3.h is a different version: stop rather than guess.
    foreach(MP3_NEEDLE
            "mp3dec_scratch_t scratch;"
            "float mdct_overlap[2][9*32], qmf_state[15*2*32];"
            "float grbuf[2][576], scf[40], syn[18 + 15][2*32];")
        string(FIND "${MP3_TEXT}" "${MP3_NEEDLE}" MP3_POS)
        if(MP3_POS EQUAL -1)
            message(FATAL_ERROR "minimp3.h doesn't look like the expected version (missing '${MP3_NEEDLE}'). "
                                "Use the current minimp3.h from https://github.com/lieff/minimp3")
        endif()
    endforeach()

    # 1) Float arrays become pointers (allocated in IRAM by minimp3_impl.c).
    #    Indexing (x[ch], x[0]) works the same on a pointer-to-array.
    string(REPLACE "float mdct_overlap[2][9*32], qmf_state[15*2*32];"
                   "float (*mdct_overlap)[9*32], *qmf_state;" MP3_TEXT "${MP3_TEXT}")
    string(REPLACE "float grbuf[2][576], scf[40], syn[18 + 15][2*32];"
                   "float (*grbuf)[576], scf[40], (*syn)[2*32];" MP3_TEXT "${MP3_TEXT}")
    # sizeof() of a pointer is not the array size: spell those sizes out.
    string(REPLACE "sizeof(scratch.grbuf)" "(sizeof(float)*2*576)" MP3_TEXT "${MP3_TEXT}")

    # 2) The scratch struct comes from g_minimp3_scratch instead of the stack.
    string(REPLACE "mp3dec_scratch_t scratch;"
                   "mp3dec_scratch_t *scratch_p = (mp3dec_scratch_t *)g_minimp3_scratch;" MP3_TEXT "${MP3_TEXT}")
    string(REPLACE "&scratch," "scratch_p," MP3_TEXT "${MP3_TEXT}")
    string(REPLACE "&scratch)" "scratch_p)" MP3_TEXT "${MP3_TEXT}")
    string(REPLACE "scratch." "scratch_p->" MP3_TEXT "${MP3_TEXT}")

    # Any remaining sizeof() of a converted array would now be wrong. A
    # compile error is impossible for that, so check here.
    string(REGEX MATCH "sizeof\\([^()]*(grbuf|syn|mdct_overlap|qmf_state)\\)" MP3_BAD_SIZEOF "${MP3_TEXT}")
    if(MP3_BAD_SIZEOF)
        message(FATAL_ERROR "minimp3.h uses '${MP3_BAD_SIZEOF}', which this patch can't convert. "
                            "Send this message to the person who made the mod.")
    endif()

    file(WRITE "${MP3_PATCHED_DIR}/minimp3_patched.h" "${MP3_TEXT}")

    # Re-run CMake if minimp3.h changes.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MINIMP3_SRC}")
endif()

idf_component_register(SRCS "minimp3_impl.c"
                       INCLUDE_DIRS "."
                       PRIV_INCLUDE_DIRS "${MP3_PATCHED_DIR}")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    # minimp3 is third-party code; don't let its warnings fail our build.
    # -fno-builtin / -fno-tree-loop-distribute-patterns: keep the compiler
    # from turning copy loops into memcpy/memset calls or inline byte loops,
    # which would make byte accesses to the IRAM arrays (see minimp3_impl.c).
    target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fno-builtin -fno-tree-loop-distribute-patterns
                           -Wno-unused-function -Wno-unused-variable -Wno-maybe-uninitialized)
endif()
