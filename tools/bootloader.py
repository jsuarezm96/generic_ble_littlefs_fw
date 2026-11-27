#!/usr/bin/env python3
"""
Reinicia la XIAO en el bootloader UF2 abriendo su consola USB a 1200 baudios
(lo atiende src/uf2_touch.c) y, si se da un .uf2, lo copia a la unidad que
aparece (la que tiene INFO_UF2.TXT, p. ej. XIAO-SENSE).

    pip install pyserial
    python tools/bootloader.py COM5
    python tools/bootloader.py COM5 build/blefs_xiao/zephyr/zephyr.uf2
"""

import os
import shutil
import string
import sys
import time

try:
    import serial
except ImportError:
    sys.exit("Falta pyserial: pip install pyserial")


def find_uf2_drive(timeout=15.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        for letter in string.ascii_uppercase:
            root = f"{letter}:\\"
            if os.path.exists(os.path.join(root, "INFO_UF2.TXT")):
                return root
        time.sleep(0.5)
    return None


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    port = sys.argv[1]
    uf2 = sys.argv[2] if len(sys.argv) > 2 else None

    s = serial.Serial()
    s.port = port
    s.baudrate = 1200
    s.dtr = False
    s.open()
    s.close()
    print(f"{port}: pedido el bootloader UF2")

    if not uf2:
        return
    drive = find_uf2_drive()
    if not drive:
        sys.exit("No aparece la unidad UF2 (prueba con doble pulsacion del reset)")
    print(f"Copiando {uf2} a {drive}")
    try:
        shutil.copy(uf2, drive)
    except OSError:
        # La placa se reinicia en cuanto recibe el ultimo bloque.
        pass
    print("Hecho: la placa arranca con el firmware nuevo")


if __name__ == "__main__":
    main()
