# Firmware BLE-FS v1 para la Seeed XIAO nRF52840 (nRF Connect SDK).
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(blefs_xiao)

target_sources(app PRIVATE
  src/main.c
  src/blefs_proto.c
  src/blefs_fs.c
  src/blefs_gatt.c
  src/blefs_server.c
)
target_sources_ifdef(CONFIG_BLEFS_UF2_TOUCH app PRIVATE src/uf2_touch.c)

# Paquete para actualizar por BLE con el bootloader de Adafruit (modo
# XIAO_DFU): zephyr/blefs_dfu.zip junto al zephyr.uf2, solo si esta
# instalado adafruit-nrfutil. Sin el, solo un aviso.
find_program(BLEFS_ADAFRUIT_NRFUTIL adafruit-nrfutil
  HINTS "$ENV{LOCALAPPDATA}/kayak_tools/dfu_env/Scripts")
if(BLEFS_ADAFRUIT_NRFUTIL)
  set(BLEFS_DFU_HEX ${CMAKE_BINARY_DIR}/zephyr/${CONFIG_KERNEL_BIN_NAME}.hex)
  set(BLEFS_DFU_ZIP ${CMAKE_BINARY_DIR}/zephyr/blefs_dfu.zip)
  add_custom_command(
    OUTPUT ${BLEFS_DFU_ZIP}
    COMMAND ${CMAKE_COMMAND} -E env --unset=PYTHONPATH
            ${BLEFS_ADAFRUIT_NRFUTIL} dfu genpkg --dev-type 0x0052
            --application ${BLEFS_DFU_HEX} ${BLEFS_DFU_ZIP}
    DEPENDS ${BLEFS_DFU_HEX}
    COMMENT "Generating blefs_dfu.zip (BLE update package)"
  )
  add_custom_target(blefs_dfu_zip ALL DEPENDS ${BLEFS_DFU_ZIP})
else()
  message(STATUS "adafruit-nrfutil no encontrado: sin blefs_dfu.zip")
endif()
