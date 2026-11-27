# BLE-FS para la Seeed XIAO nRF52840

Firmware genérico que expone el sistema de archivos LittleFS de la XIAO
nRF52840 (con o sin Sense) por Bluetooth LE, con el protocolo **BLE-FS v1**
de la app móvil **BleFileManager**. Con la app puedes ver carpetas, descargar
(y reanudar descargas cortadas), subir, renombrar, crear carpetas y borrar.

La especificación del protocolo manda en la app:
`BleFileManager/config/device.json` (y la sección "Protocolo de fábrica:
BLE-FS v1" de su README). Este firmware funciona con ese `.json` tal cual.

## Qué hace

- Al arrancar monta LittleFS en `/lfs` sobre la flash **QSPI externa**
  (P25Q16H, 2 MB, entera). Si no se puede montar, la formatea (sale en el
  log). Si la raíz está vacía crea `LEEME.txt` y `ejemplos/datos.bin`
  (10 000 bytes con un patrón conocido) para probar la app.
- Se anuncia como `BleFs-XXXX` (XXXX = 4 dígitos hex sacados del ID del
  chip), con el UUID del servicio en el anuncio y el nombre en la respuesta
  al escaneo. Una sola conexión; al desconectar vuelve a anunciarse.
- Pide MTU 247, paquetes de 251 bytes (Data Length Extension) y PHY 2M. Los
  trozos de datos ocupan MTU − 3 (244 bytes con MTU 247).
- Logs por la consola USB (y por RTT con `rtt.conf`) con cada orden que
  llega y cada respuesta que sale.

> **Ojo con el firmware del sensor de piragua.** La partición es la misma
> que usa `kayak_sensor_nrf52_dev` para las sesiones (QSPI entera, mismo
> formato): si cargas este firmware en una XIAO con sesiones, se ven y se
> pueden borrar desde la app. Solo se formatea si LittleFS no se puede
> montar.

## Requisitos

| | |
|---|---|
| SDK | nRF Connect SDK **v3.4.0** (`C:\ncs\v3.4.0`) y su toolchain |
| Placa (`--board`) | `xiao_ble/nrf52840/sense` (por defecto) o `xiao_ble/nrf52840` |
| Bootloader | Adafruit nRF52 UF2 (el de fábrica de Seeed vale). La app empieza en `0x27000` |
| Cable | USB-C de datos |

## Estructura

```
CMakeLists.txt, Kconfig, prj.conf   proyecto y opciones (menú "BLE-FS")
boards/xiao_ble_nrf52840*.overlay   partición blefs_partition en la QSPI
rtt.conf                            logs también por RTT
src/blefs_proto.[ch]   protocolo: parseo y construcción de mensajes, CRC32,
                       rutas, UUID. C estándar, sin Zephyr (tiene tests)
src/blefs_fs.[ch]      operaciones de archivos sobre LittleFS, subidas con
                       temporal
src/blefs_gatt.[ch]    anuncio, conexión, servicio GATT, notificaciones con
                       control de flujo
src/blefs_server.[ch]  hilo de trabajo: cola de órdenes, ejecución,
                       cancelación; blefs_notify_changed()
src/uf2_touch.[ch]     1200 baudios en el USB → bootloader UF2
src/main.c
tests/proto/           ztest del protocolo y del CRC (native_sim)
tools/build.ps1        compilar (y flashear) desde una PowerShell normal
tools/bootloader.py    pasar al bootloader UF2 por USB y copiar el .uf2
tools/blefs_test.py    prueba del protocolo contra la placa real (bleak)
tools/run_tests.sh     tests en native_sim (Linux/WSL)
```

## Compilar

Desde una PowerShell normal (el script carga el entorno del toolchain):

```powershell
.\tools\build.ps1 -Pristine
```

```powershell
.\tools\build.ps1 -Board xiao_ble/nrf52840 -BuildDir build_plain
```

O desde la terminal de nRF Connect (VS Code), en la carpeta del repo:

```
west build --build-dir build --board xiao_ble/nrf52840/sense --pristine
```

Resultado: `build\blefs_xiao\zephyr\zephyr.uf2` (y `blefs_dfu.zip` al lado si
está instalado `adafruit-nrfutil`). Ocupa ~200 KB de flash y ~75 KB de RAM.

Con logs de depuración (bytes de cada mensaje):
`.\tools\build.ps1 -Extra "-DCONFIG_BLEFS_LOG_LEVEL_DBG=y"`.
Con RTT: `.\tools\build.ps1 -Extra "-DEXTRA_CONF_FILE=rtt.conf"`.

## Flashear y actualizar

1. Bootloader UF2: **doble pulsación rápida** del reset (junto al USB-C), o
   con este firmware ya cargado, abrir la consola a 1200 baudios:

   ```powershell
   python tools\bootloader.py COM5
   ```

   Aparece una unidad USB (`XIAO-SENSE` en la Sense).
2. Copia `build\blefs_xiao\zephyr\zephyr.uf2` a esa unidad, o:

   ```powershell
   .\tools\build.ps1 -Flash
   ```

   o todo de una vez: `python tools\bootloader.py COM5 build\blefs_xiao\zephyr\zephyr.uf2`.
3. La placa se reinicia sola con el firmware nuevo. Para actualizar, lo mismo.

**Por BLE (XIAO_DFU)**: si está `adafruit-nrfutil`, cada compilación deja
`blefs_dfu.zip` para nRF Device Firmware Update / nRF Connect, con el
bootloader OTAFIX de Adafruit en modo `XIAO_DFU`. Este firmware no tiene
orden BLE para entrar en ese modo (BLE-FS v1 no la define); hay que
entrar por otro medio. Lo normal es actualizar por UF2.

## Logs

La consola es el USB (CDC ACM): aparece un puerto COM; la velocidad da
igual. Arranque normal (ejemplo; los números cambian):

```
<inf> main: BLE-FS v1 firmware 1.0.0 on xiao_ble/nrf52840/sense
<inf> blefs_fs: LittleFS mounted at /lfs: 12288 of 2097152 bytes used
<inf> blefs_gatt: Advertising as BleFs-1A2B
<inf> blefs_gatt: Connected: 4C:..:..
<inf> blefs: rx LIST /
<inf> blefs: tx LIST /: 2 entries
<inf> blefs: rx READ /ejemplos/datos.bin offset 0
<inf> blefs: tx READ start /ejemplos/datos.bin size 10000 offset 0 (chunks of 244)
<inf> blefs: tx READ end /ejemplos/datos.bin size 10000 crc 0xa14fcf6a (10000 bytes in 412 ms)
```

## Protocolo BLE-FS v1

| UUID | Uso |
|---|---|
| `f5000001-0b1e-4f5a-9c3d-1a2b3c4d5e6f` | Servicio (y en el anuncio) |
| `f5000002-…` | Control: la app escribe las órdenes (write con y sin respuesta) |
| `f5000003-…` | Respuestas (notify) |
| `f5000004-…` | Datos del archivo (notify, bytes crudos) |

Enteros little-endian. `str8` = 1 byte de longitud + UTF-8. Rutas de la
app: empiezan por `/`, máximo 64 bytes, sin `//` ni componentes `.` o `..`;
`/` es el punto de montaje (`/lfs`).

| Orden | Bytes | Respuesta |
|---|---|---|
| INFO | `01` | `81` ver:u8=1 total:u32 usado:u32 etiqueta:str8 |
| LIST | `02` ruta:str8 | `82` tipo:u8 (1 archivo, 2 carpeta) tamaño:u32 nombre:str8 por entrada, y `83` n:u16 |
| READ | `03` offset:u32 ruta:str8 | `84` tamaño:u32 offset:u32; datos desde offset por `…0004`; `85` tamaño:u32 crc32:u32 |
| CANCEL | `04` | (ninguna) deja de mandar; descarta una subida a medias |
| DELETE | `05` ruta:str8 | `8E 05` estado:i16 (archivo o carpeta vacía) |
| MKDIR | `06` ruta:str8 | `8E 06` estado:i16 |
| RENAME | `07` de:str8 a:str8 | `8E 07` estado:i16 (`-17` si el destino existe) |
| WRITE_START | `08` tamaño:u32 ruta:str8 | `8E 08` estado:i16 |
| WRITE_DATA | `09` offset:u32 datos… | (ninguna); si el offset no es el siguiente: `8F 09 -22` |
| WRITE_END | `0A` crc32:u32 | `8E 0A` estado:i16 (`-5` si no cuadran tamaño o CRC) |
| Error | | `8F` orden:u8 código:i16 |
| Aviso | | `86` contador:u32 (algo ha cambiado por otra vía) |

Detalles:

- **CRC32** de zlib (IEEE) del archivo **entero desde el byte 0**, también
  al reanudar con offset > 0 (el sensor calcula primero el del principio).
  `offset > tamaño` → `8F 03 -22`; `offset = tamaño` → `84` y `85` sin datos.
- **Una orden a la vez.** Mientras se manda un archivo, `CANCEL` lo corta y
  cualquier otra orden recibe `8F orden -16`. Durante una subida solo valen
  `WRITE_DATA`, `WRITE_END`, `CANCEL` y un `WRITE_START` nuevo (descarta la
  anterior); el resto, `-16`. Una subida sin datos durante 15 s se descarta.
- **Subidas sin archivos a medias**: se escribe en `/.blefs_upload.tmp`
  (oculto en LIST) y solo con tamaño y CRC correctos se renombra al destino
  (rename de LittleFS: atómico, reemplaza el archivo anterior). Tras un
  error en `WRITE_DATA` se ignora el resto de datos y `WRITE_END` devuelve
  ese error.
- **Al desconectar** se corta la descarga, se cierra el archivo y se borra
  el temporal de la subida.
- **Códigos**: errno negativos de Zephyr tal cual (`-2` no existe, `-5` E/S,
  `-13` acceso, `-16` ocupado, `-17` ya existe, `-20` no es carpeta, `-21`
  es carpeta, `-22` no válido, `-28` sin espacio, `-134` orden no admitida),
  **salvo dos**: en Zephyr `ENOTEMPTY` es 90 y `ENAMETOOLONG` 91, pero la app
  (`device.json`, `fakeSensor.ts`) espera `-39` y `-36`, así que se mandan
  esos (`blefs_wire_err()` en `src/blefs_proto.c`).
- Para mandar el aviso `86` desde otro módulo del firmware:
  `blefs_notify_changed()` (`src/blefs_server.h`).

## Opciones (Kconfig)

En `prj.conf` o con `-Extra "-DCONFIG_...=..."`:

| Opción | Por defecto | |
|---|---|---|
| `CONFIG_BLEFS_NAME_PREFIX` | `"BleFs-"` | Prefijo del nombre |
| `CONFIG_BLEFS_NAME_ID_SUFFIX` | `y` | Añadir los 4 dígitos hex del chip |
| `CONFIG_BLEFS_UUID_SERVICE`, `_CONTROL`, `_RESPONSE`, `_DATA` | los de arriba | UUID en texto |
| `CONFIG_BLEFS_MOUNT_POINT` | `"/lfs"` | Punto de montaje |
| `CONFIG_BLEFS_LABEL` | `"LittleFS"` | Etiqueta de INFO |
| `CONFIG_BLEFS_MAX_PATH` | `64` | Longitud máxima de ruta |
| `CONFIG_BT_L2CAP_TX_MTU` | `247` | MTU (con `BT_BUF_ACL_RX/TX_SIZE` = MTU + 4) |
| `CONFIG_BLEFS_TX_CREDITS` | `8` | Notificaciones en vuelo |
| `CONFIG_BLEFS_CMD_QUEUE_DEPTH` | `16` | Órdenes en cola |
| `CONFIG_BLEFS_UPLOAD_TIMEOUT_MS` | `15000` | Subida abandonada |
| `CONFIG_BLEFS_SAMPLE_FILES` | `y` | Archivos de ejemplo |
| `CONFIG_BLEFS_UF2_TOUCH` | `y` | 1200 baudios → bootloader |

La partición es el nodo con la etiqueta `blefs_partition` en
`boards/xiao_ble_nrf52840.overlay` (la Sense lo incluye). Para usar otra
zona, por ejemplo una partición de la flash interna, mueve esa etiqueta.

## Cambiar el UUID o el nombre sin romper la app

La app encuentra el sensor y sus características por lo que dice su `.json`.
Si cambias algo aquí, cambia lo mismo en
`BleFileManager/config/device.json` (o en el `.json` que cargues en la app):

| Aquí (`prj.conf`) | En el `.json` de la app |
|---|---|
| `CONFIG_BLEFS_NAME_PREFIX` | `scan.namePrefixes` |
| `CONFIG_BLEFS_UUID_SERVICE` | `scan.serviceUuids` y `gatt.service` |
| `CONFIG_BLEFS_UUID_CONTROL` | `gatt.control.uuid` |
| `CONFIG_BLEFS_UUID_RESPONSE` | `gatt.response.uuid` |
| `CONFIG_BLEFS_UUID_DATA` | `gatt.data.uuid` |
| `CONFIG_BT_L2CAP_TX_MTU` | `connection.mtu` |
| `CONFIG_BLEFS_MAX_PATH` | `fs.maxPathLength` |

Después: `npm run check-config` en la app para validar el `.json`, y las
constantes `SERVICE`/`CONTROL`/`RESPONSE`/`DATA` de `tools/blefs_test.py`.
Cambiar solo el nombre basta con `scan.namePrefixes` (o el filtro por UUID
ya lo encuentra).

## Tests

**Sin placa** (parser, constructores, rutas, UUID y CRC32; ztest en
`native_sim`, que solo compila en Linux, así que en Windows va por WSL):

```bash
python3 -m venv ~/.venvs/zephyr-test
~/.venvs/zephyr-test/bin/pip install pyyaml pyelftools packaging pykwalify jsonschema ninja
PATH=~/.venvs/zephyr-test/bin:$PATH ./tools/run_tests.sh
```

**Contra la placa** (desde el PC, con el Bluetooth del PC):

```powershell
pip install bleak
python tools\blefs_test.py
```

Recorre INFO, LIST, MKDIR, subir un archivo de 20 KB, descargarlo y
comprobar el CRC, reanudar desde un offset y desde el final, offset fuera de
rango, CANCEL a mitad, subida con CRC malo (no deja archivo), leer un archivo
que no existe, RENAME, DELETE (carpeta no vacía, archivo, carpeta), orden
desconocida y rutas no válidas. Trabaja en `/blefs_test` y lo borra al
acabar. `--size 200000` para medir velocidad, `-v` para ver los bytes.

## Notas

- **Sin emparejamiento ni cifrado**: cualquiera que se conecte puede leer y
  borrar. Para producción, añade seguridad (`BT_GATT_PERM_*_ENCRYPT`) y el
  emparejamiento correspondiente en la app.
- El control de flujo de las notificaciones usa créditos (un semáforo de
  `BLEFS_TX_CREDITS`): cada notificación espera a que salga una anterior, sin
  descartar trozos ni bloquear el stack. Las órdenes se copian a una cola en
  el callback GATT y las ejecuta un hilo propio; con write con respuesta, si
  la cola se llena, la respuesta ATT se retrasa (hasta 500 ms) y eso frena a
  la app.
