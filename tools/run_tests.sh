#!/usr/bin/env bash
# Compila y ejecuta los tests del protocolo (tests/proto) en native_sim.
# En Linux o en WSL (native_sim no compila en Windows). Necesita gcc, cmake y
# un Python con los paquetes de Zephyr:
#
#   python3 -m venv ~/.venvs/zephyr-test
#   ~/.venvs/zephyr-test/bin/pip install pyyaml pyelftools packaging pykwalify jsonschema ninja
#   PATH=~/.venvs/zephyr-test/bin:$PATH tools/run_tests.sh
#
# ZEPHYR_BASE por defecto: el de nRF Connect SDK v3.4.0 visto desde WSL.
# Con west instalado tambien vale: west twister -T tests -p native_sim/native/64
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
export ZEPHYR_BASE="${ZEPHYR_BASE:-/mnt/c/ncs/v3.4.0/zephyr}"
export ZEPHYR_TOOLCHAIN_VARIANT=host
build="${BUILD_DIR:-$HOME/blefs_test_build}"
board="${BOARD:-native_sim/native/64}"

# Sin west, Zephyr necesita al menos un modulo en la lista; cmsis-dsp no
# anade nada al test.
modules="${ZEPHYR_MODULES:-$ZEPHYR_BASE/../modules/lib/cmsis-dsp}"

if [ ! -f "$build/build.ninja" ]; then
  cmake -G Ninja -S "$repo/tests/proto" -B "$build" -DBOARD="$board" \
        -DPython3_EXECUTABLE="$(command -v python3 || command -v python)" \
        -DZEPHYR_MODULES="$modules"
fi
ninja -C "$build"
"$build/zephyr/zephyr.exe"
