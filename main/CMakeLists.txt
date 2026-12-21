idf_component_register(
    SRCS "main.c" "ui.c" "synth.c" "e32bank.c" "bank_blob.S" "keyboard.c" "display.c" "smf.c" "files.c" "order.c" "battery.c" "usbmidi.c"
    INCLUDE_DIRS "."
    REQUIRES empty32 esp_app_format esp_tinyusb usb nvs_flash fatfs sdmmc esp_driver_sdspi vfs esp_driver_i2c esp_driver_i2s esp_driver_gpio esp_driver_spi esp_lcd esp_timer esp_adc)

# The bank image: EMPTY-32's bank_qx.bin and gm_hybrid.bin in the engine's own layout, linked in as rodata.
set(BANK_IMAGE "${CMAKE_BINARY_DIR}/bank.e32")
add_custom_command(
    OUTPUT ${BANK_IMAGE}
    COMMAND ${python} ${PROJECT_DIR}/tools/make_bank_image.py ${PROJECT_DIR}/assets/bank_qx.bin ${PROJECT_DIR}/assets/gm_hybrid.bin ${PROJECT_DIR}/assets/bank_loops.bin ${BANK_IMAGE}
    DEPENDS ${PROJECT_DIR}/tools/make_bank_image.py ${PROJECT_DIR}/assets/bank_qx.bin ${PROJECT_DIR}/assets/gm_hybrid.bin ${PROJECT_DIR}/assets/bank_loops.bin
    VERBATIM)
add_custom_target(bank_image DEPENDS ${BANK_IMAGE})
add_dependencies(${COMPONENT_LIB} bank_image)
set_source_files_properties(bank_blob.S PROPERTIES
    COMPILE_DEFINITIONS "BANK_IMAGE_PATH=\"${BANK_IMAGE}\""
    OBJECT_DEPENDS ${BANK_IMAGE})
