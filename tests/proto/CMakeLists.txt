# Tests del protocolo (parser, constructores, rutas, UUID) y del CRC32.
# Sin placa: native_sim (Linux/WSL) o qemu_cortex_m3.
cmake_minimum_required(VERSION 3.20.0)

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(blefs_proto_test)

set(BLEFS_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../../src)
target_sources(app PRIVATE src/main.c ${BLEFS_SRC}/blefs_proto.c)
target_include_directories(app PRIVATE ${BLEFS_SRC})
