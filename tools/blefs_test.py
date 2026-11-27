#!/usr/bin/env python3
"""
Prueba el protocolo BLE-FS v1 contra la placa real, desde el PC, con bleak.

Recorre: INFO, LIST, MKDIR, subir un archivo (WRITE_START/DATA/END),
descargarlo y comprobar el CRC, reanudar desde un offset, offset fuera de
rango, CANCEL a mitad de descarga, subida con CRC malo (no deja archivo),
RENAME, DELETE y una orden desconocida. Deja la flash como estaba (borra
la carpeta de prueba al final).

    pip install bleak
    python tools/blefs_test.py                  # el primer BleFs-* que vea
    python tools/blefs_test.py --name BleFs-1A2B
    python tools/blefs_test.py --address D8:61:D7:20:B6:85 --size 50000 -v

Sale con 0 si todo ha ido bien.
"""

import argparse
import asyncio
import os
import struct
import sys
import time
import zlib

try:
    from bleak import BleakClient, BleakScanner
except ImportError:
    sys.exit("Falta bleak: pip install bleak")

SERVICE = "f5000001-0b1e-4f5a-9c3d-1a2b3c4d5e6f"
CONTROL = "f5000002-0b1e-4f5a-9c3d-1a2b3c4d5e6f"
RESPONSE = "f5000003-0b1e-4f5a-9c3d-1a2b3c4d5e6f"
DATA = "f5000004-0b1e-4f5a-9c3d-1a2b3c4d5e6f"

TEST_DIR = "/blefs_test"

ERRORS = {
    -2: "ENOENT", -5: "EIO", -12: "ENOMEM", -13: "EACCES", -16: "EBUSY",
    -17: "EEXIST", -20: "ENOTDIR", -21: "EISDIR", -22: "EINVAL",
    -28: "ENOSPC", -36: "ENAMETOOLONG", -39: "ENOTEMPTY", -134: "ENOTSUP",
    -140: "ECANCELED",
}


def str8(s: str) -> bytes:
    b = s.encode("utf-8")
    return bytes([len(b)]) + b


def crc32(b: bytes) -> int:
    return zlib.crc32(b) & 0xFFFFFFFF


class SensorError(Exception):
    def __init__(self, op, code):
        super().__init__(f"orden 0x{op:02X}: {code} ({ERRORS.get(code, '?')})")
        self.op = op
        self.code = code


class BleFs:
    def __init__(self, client: BleakClient, verbose: bool):
        self.client = client
        self.verbose = verbose
        self.responses: asyncio.Queue[bytes] = asyncio.Queue()
        self.data = bytearray()
        self.data_event = asyncio.Event()

    async def start(self):
        await self.client.start_notify(RESPONSE, self._on_response)
        await self.client.start_notify(DATA, self._on_data)

    def _on_response(self, _char, payload: bytearray):
        if self.verbose:
            print(f"    rx {bytes(payload).hex(' ')}")
        self.responses.put_nowait(bytes(payload))

    def _on_data(self, _char, payload: bytearray):
        self.data += payload
        self.data_event.set()

    @property
    def payload_max(self) -> int:
        # MTU - 3. En Windows bleak da la MTU negociada por el sistema.
        return max(20, min(self.client.mtu_size, 247) - 3)

    async def send(self, cmd: bytes, response: bool = True):
        if self.verbose:
            print(f"    tx {cmd[:24].hex(' ')}{' ...' if len(cmd) > 24 else ''}")
        await self.client.write_gatt_char(CONTROL, cmd, response=response)

    async def recv(self, timeout: float = 8.0) -> bytes:
        return await asyncio.wait_for(self.responses.get(), timeout)

    def drain(self) -> list[bytes]:
        out = []
        while not self.responses.empty():
            out.append(self.responses.get_nowait())
        return out

    @staticmethod
    def check_error(msg: bytes, op: int):
        if msg[0] == 0x8F:
            _, cmd, code = struct.unpack("<BBh", msg[:4])
            raise SensorError(cmd, code)

    async def status(self, cmd: bytes) -> int:
        """Ordenes que contestan 8E op estado (o 8F op codigo)."""
        await self.send(cmd)
        msg = await self.recv()
        if msg[0] in (0x8E, 0x8F) and msg[1] == cmd[0]:
            return struct.unpack("<h", msg[2:4])[0]
        raise AssertionError(f"respuesta inesperada {msg.hex(' ')}")

    # --- ordenes -----------------------------------------------------------

    async def info(self):
        await self.send(b"\x01")
        msg = await self.recv()
        self.check_error(msg, 0x01)
        assert msg[0] == 0x81, msg.hex(" ")
        ver, total, used, n = struct.unpack("<BIIB", msg[1:11])
        label = msg[11:11 + n].decode("utf-8")
        return ver, total, used, label

    async def list(self, path: str):
        await self.send(b"\x02" + str8(path))
        entries = []
        while True:
            msg = await self.recv()
            self.check_error(msg, 0x02)
            if msg[0] == 0x83:
                (count,) = struct.unpack("<H", msg[1:3])
                assert count == len(entries), f"83 dice {count}, llegaron {len(entries)}"
                return entries
            assert msg[0] == 0x82, msg.hex(" ")
            kind, size, n = struct.unpack("<BIB", msg[1:7])
            entries.append((msg[7:7 + n].decode("utf-8"), kind, size))

    async def read(self, path: str, offset: int = 0, cancel_after: int | None = None):
        """Devuelve (tamano, bytes desde offset, crc del final) o None si se cancela."""
        self.data = bytearray()
        self.data_event.clear()
        await self.send(b"\x03" + struct.pack("<I", offset) + str8(path))
        msg = await self.recv()
        self.check_error(msg, 0x03)
        assert msg[0] == 0x84, msg.hex(" ")
        size, start = struct.unpack("<II", msg[1:9])
        assert start == offset, f"84 empieza en {start}, se pidio {offset}"

        if cancel_after is not None:
            while len(self.data) < cancel_after:
                self.data_event.clear()
                await asyncio.wait_for(self.data_event.wait(), 8)
            await self.send(b"\x04")
            return None

        msg = await self.recv(timeout=max(8.0, size / 2000))
        self.check_error(msg, 0x03)
        assert msg[0] == 0x85, msg.hex(" ")
        end_size, crc = struct.unpack("<II", msg[1:9])
        assert end_size == size
        # Los datos van por otra caracteristica: que acaben de llegar.
        deadline = time.monotonic() + 3
        while len(self.data) < size - offset and time.monotonic() < deadline:
            self.data_event.clear()
            try:
                await asyncio.wait_for(self.data_event.wait(), 0.5)
            except asyncio.TimeoutError:
                pass
        return size, bytes(self.data), crc

    async def write(self, path: str, content: bytes, crc: int | None = None) -> int:
        st = await self.status(b"\x08" + struct.pack("<I", len(content)) + str8(path))
        if st:
            return st
        step = self.payload_max - 5
        for off in range(0, len(content), step):
            await self.send(b"\x09" + struct.pack("<I", off) + content[off:off + step])
        stray = [m for m in self.drain() if m[0] == 0x8F]
        if stray:
            raise AssertionError(f"errores durante la subida: {[m.hex(' ') for m in stray]}")
        c = crc32(content) if crc is None else crc
        return await self.status(b"\x0A" + struct.pack("<I", c))


# ---------------------------------------------------------------------------


class Runner:
    def __init__(self):
        self.ok = 0
        self.failed = []

    async def step(self, name, coro):
        t0 = time.monotonic()
        try:
            detail = await coro
            self.ok += 1
            dt = (time.monotonic() - t0) * 1000
            print(f"[ OK ] {name} ({dt:.0f} ms){': ' + detail if detail else ''}")
        except Exception as e:  # noqa: BLE001
            self.failed.append(name)
            print(f"[FAIL] {name}: {type(e).__name__}: {e}")


def expect(cond, msg):
    if not cond:
        raise AssertionError(msg)


async def find_device(args):
    if args.address:
        return args.address
    print(f"Buscando {args.name}* ({SERVICE[:8]}...) durante {args.scan}s...")

    def match(dev, adv):
        name = adv.local_name or dev.name or ""
        return name.startswith(args.name) or SERVICE in [u.lower() for u in adv.service_uuids]

    dev = await BleakScanner.find_device_by_filter(match, timeout=args.scan)
    if not dev:
        sys.exit("No se encuentra ningun sensor BLE-FS")
    print(f"Encontrado {dev.name} ({dev.address})")
    return dev


async def main(args) -> int:
    target = await find_device(args)
    content = os.urandom(args.size)
    file_path = f"{TEST_DIR}/prueba.bin"
    renamed = f"{TEST_DIR}/renombrado.bin"
    r = Runner()

    async with BleakClient(target, timeout=20) as client:
        fs = BleFs(client, args.verbose)
        await fs.start()
        print(f"Conectado, MTU {client.mtu_size} (trozos de {fs.payload_max} bytes)")

        async def t_info():
            ver, total, used, label = await fs.info()
            expect(ver == 1, f"version {ver}")
            expect(0 < used <= total, f"usado {used} de {total}")
            return f"v{ver} '{label}' {used}/{total} bytes"

        async def t_list_root():
            entries = await fs.list("/")
            return ", ".join(f"{n}{'/' if k == 2 else ''}" for n, k, _ in entries) or "(vacia)"

        async def t_mkdir():
            st = await fs.status(b"\x06" + str8(TEST_DIR))
            expect(st in (0, -17), f"estado {st}")
            st = await fs.status(b"\x06" + str8(TEST_DIR))
            expect(st == -17, f"segunda vez: {st}, se esperaba -17")

        async def t_upload():
            t0 = time.monotonic()
            st = await fs.write(file_path, content)
            expect(st == 0, f"estado {st}")
            dt = time.monotonic() - t0
            return f"{len(content)} bytes, {len(content) / dt / 1024:.1f} KB/s"

        async def t_list_dir():
            entries = await fs.list(TEST_DIR)
            found = [e for e in entries if e[0] == "prueba.bin"]
            expect(found and found[0][1] == 1 and found[0][2] == len(content), f"{entries}")

        async def t_download():
            t0 = time.monotonic()
            size, data, crc = await fs.read(file_path)
            dt = time.monotonic() - t0
            expect(size == len(content), f"tamano {size}")
            expect(len(data) == size, f"llegaron {len(data)} de {size}")
            expect(crc == crc32(content), f"crc 0x{crc:08x} != 0x{crc32(content):08x}")
            expect(data == content, "contenido distinto")
            return f"crc 0x{crc:08x}, {size / dt / 1024:.1f} KB/s"

        async def t_resume():
            off = len(content) // 3
            size, data, crc = await fs.read(file_path, off)
            expect(data == content[off:], f"desde {off}: {len(data)} bytes, contenido distinto")
            expect(crc == crc32(content), "el CRC tiene que ser del archivo entero")
            return f"desde el byte {off}, crc del archivo entero"

        async def t_resume_end():
            size, data, crc = await fs.read(file_path, len(content))
            expect(data == b"" and crc == crc32(content), "offset = tamano")

        async def t_bad_offset():
            try:
                await fs.read(file_path, len(content) + 1)
            except SensorError as e:
                expect(e.op == 0x03 and e.code == -22, str(e))
                return "8F 03 -22"
            raise AssertionError("no dio error")

        async def t_cancel():
            if len(content) < 4 * fs.payload_max:
                return "omitida (archivo pequeno)"
            await fs.read(file_path, cancel_after=fs.payload_max)
            await asyncio.sleep(1.0)
            late = [m for m in fs.drain() if m[0] == 0x85]
            got = len(fs.data)
            expect(not late or got >= len(content), "llego 85 tras CANCEL")
            # Y el sensor sigue atendiendo.
            await fs.info()
            return f"cortada tras {got} de {len(content)} bytes"

        async def t_bad_crc():
            other = f"{TEST_DIR}/malo.bin"
            st = await fs.write(other, content[:1000], crc=crc32(content[:1000]) ^ 1)
            expect(st == -5, f"estado {st}, se esperaba -5")
            names = [n for n, _, _ in await fs.list(TEST_DIR)]
            expect("malo.bin" not in names, "dejo un archivo a medias")

        async def t_missing():
            try:
                await fs.read(f"{TEST_DIR}/no_existe")
            except SensorError as e:
                expect(e.code == -2, str(e))
                return "8F 03 -2"
            raise AssertionError("no dio error")

        async def t_rename():
            st = await fs.status(b"\x07" + str8(file_path) + str8(renamed))
            expect(st == 0, f"estado {st}")
            names = [n for n, _, _ in await fs.list(TEST_DIR)]
            expect("renombrado.bin" in names and "prueba.bin" not in names, f"{names}")
            size, data, crc = await fs.read(renamed)
            expect(data == content, "contenido tras renombrar")

        async def t_delete():
            st = await fs.status(b"\x05" + str8(TEST_DIR))
            expect(st == -39, f"carpeta con archivos: {st}, se esperaba -39")
            st = await fs.status(b"\x05" + str8(renamed))
            expect(st == 0, f"archivo: {st}")
            st = await fs.status(b"\x05" + str8(renamed))
            expect(st == -2, f"otra vez: {st}, se esperaba -2")
            st = await fs.status(b"\x05" + str8(TEST_DIR))
            expect(st == 0, f"carpeta vacia: {st}")

        async def t_unknown():
            await fs.send(b"\x7F")
            msg = await fs.recv()
            expect(msg == bytes([0x8F, 0x7F]) + struct.pack("<h", -134), msg.hex(" "))

        async def t_bad_path():
            st = await fs.status(b"\x06" + str8("/a/../b"))
            expect(st == -22, f"estado {st}")
            st = await fs.status(b"\x06" + str8("/" + "x" * 64))
            expect(st == -36, f"ruta larga: {st}")

        await r.step("INFO", t_info())
        await r.step("LIST /", t_list_root())
        await r.step(f"MKDIR {TEST_DIR}", t_mkdir())
        await r.step(f"subir {file_path}", t_upload())
        await r.step(f"LIST {TEST_DIR}", t_list_dir())
        await r.step("descargar y comprobar CRC", t_download())
        await r.step("reanudar desde un offset", t_resume())
        await r.step("reanudar desde el final", t_resume_end())
        await r.step("offset > tamano", t_bad_offset())
        await r.step("CANCEL a mitad", t_cancel())
        await r.step("subida con CRC malo", t_bad_crc())
        await r.step("leer un archivo que no existe", t_missing())
        await r.step("RENAME", t_rename())
        await r.step("DELETE", t_delete())
        await r.step("orden desconocida", t_unknown())
        await r.step("rutas no validas", t_bad_path())

    print(f"\n{r.ok} bien, {len(r.failed)} mal" + (f": {', '.join(r.failed)}" if r.failed else ""))
    return 1 if r.failed else 0


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--name", default="BleFs-", help="prefijo del nombre (BleFs-)")
    p.add_argument("--address", help="direccion BLE, sin escanear")
    p.add_argument("--size", type=int, default=20000, help="bytes del archivo de prueba")
    p.add_argument("--scan", type=float, default=10.0, help="segundos de escaneo")
    p.add_argument("-v", "--verbose", action="store_true", help="muestra los bytes")
    sys.exit(asyncio.run(main(p.parse_args())))
