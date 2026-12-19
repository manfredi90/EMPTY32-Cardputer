# EMPTY-32's engine (https://github.com/msaarna/empty32: src/engine, src/mt32, src/gs, tables). Unchanged but for
# one #ifndef in la_config.h (LA_STR_RINGS can be set here, like the engine's other buffer sizes).
file(GLOB E32_SRCS "${CMAKE_CURRENT_LIST_DIR}/engine/*.c" "${CMAKE_CURRENT_LIST_DIR}/mt32/*.c" "${CMAKE_CURRENT_LIST_DIR}/gs/*.c")
idf_component_register(SRCS ${E32_SRCS} INCLUDE_DIRS "engine" "mt32" "gs" "tables" LDFRAGMENTS "linker.lf")
# The ESP32-S3 has ~290 KB of static DRAM, the FM-1 432 KB: smaller buffers than the FM-1's (in brackets).
#   LA_QX_READERS   coded-wave readers, the partials that can play a sampled wave at once (32)
#   LA_QX_LC_SLOTS  decoded loops shared by the voices on a wave; the others decode their loop themselves (7)
#   LA_STR_RINGS    struck-string delay rings for the GM hybrid pianos and guitars (32)
#   LA_OUT_*        the output ring buffer, not used here: the audio task renders straight into the I2S buffers (64 ms)
target_compile_definitions(${COMPONENT_LIB} PUBLIC
    LA_QX_PLAYBACK=1 LA_QX_READERS=20u LA_QX_LC_SLOTS=2u LA_STR_RINGS=16u
    LA_OUT_MIN_MS=4u LA_OUT_LOW_MS=4u LA_OUT_PLAYBACK_MS=4u LA_OUT_MAX_MS=4u)
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -fno-builtin -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-sign-compare)
