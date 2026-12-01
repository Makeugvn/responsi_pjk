import argparse
import asyncio
import http.client
import json
import time
from urllib.parse import urlparse
from bleak import BleakClient, BleakScanner

# Nama perangkat dan identitas layanan Bluetooth ESP32 #2
DEFAULT_DEVICES = ["ESP32_IMG_BRIDGE_A", "ESP32_IMG_BRIDGE_B"]
SERVICE_UUID = "12345678-1234-5678-1234-56789abcdef0"
TX_CHAR_UUID = "12345678-1234-5678-1234-56789abcdef1"
RX_CHAR_UUID = "12345678-1234-5678-1234-56789abcdef2"

# Pengaturan ukuran paket, pengumpulan gelombang HTTP, dan sinyal tanda terima BLE
PKT_SIZE = 244
BATCH_MAX = 32
BATCH_WAIT_SEC = 0.35
ACK_BLE = bytes([0x12, 0x00, 0x00, 0x00])


class HttpBatchPoster:
    """Mengirim 1 gelombang paket ke Laptop 3 menggunakan koneksi HTTP Keep-Alive yang tetap terbuka."""

    def __init__(self, url: str):
        parsed = urlparse(url)
        self.host = parsed.hostname or "127.0.0.1"
        self.port = parsed.port or (443 if parsed.scheme == "https" else 80)
        self.path = parsed.path or "/batch"
        if parsed.query:
            self.path += "?" + parsed.query
        self.conn = None

    def post(self, payload: bytes):
        for attempt in range(2):
            try:
                if self.conn is None:
                    self.conn = http.client.HTTPConnection(self.host, self.port, timeout=5)
                self.conn.request(
                    "POST",
                    self.path,
                    body=payload,
                    headers={"Content-Type": "application/octet-stream", "Connection": "keep-alive"},
                )
                resp = self.conn.getresponse()
                body = resp.read().decode("utf-8", errors="ignore")
                try:
                    data = json.loads(body) if body else {}
                except Exception:
                    data = {}
                return resp.status, data
            except Exception:
                # Jika koneksi HTTP sempat putus, tutup lalu coba sambung ulang sekali lagi
                self.close()
                if attempt == 1:
                    raise

    def close(self):
        if self.conn is not None:
            try:
                self.conn.close()
            except Exception:
                pass
            self.conn = None


async def query_bluez_mtu(client: BleakClient, rx_char) -> int:
    """Membaca properti MTU langsung dari BlueZ D-Bus (read-only) jika cache bleak masih 23."""
    mtu = rx_char.max_write_without_response_size + 3
    if mtu > 23:
        return mtu
    bus = getattr(getattr(client, "_backend", None), "_bus", None)
    obj = getattr(rx_char, "obj", None)
    if bus is None or not isinstance(obj, tuple) or not obj:
        return mtu
    try:
        from dbus_fast.constants import MessageType
        from dbus_fast.message import Message

        reply = await bus.call(
            Message(
                destination="org.bluez",
                path=obj[0],
                interface="org.freedesktop.DBus.Properties",
                member="Get",
                signature="ss",
                body=["org.bluez.GattCharacteristic1", "MTU"],
            )
        )
        if reply and reply.message_type == MessageType.METHOD_RETURN and reply.body:
            val = reply.body[0].value
            if isinstance(val, int) and val > 23:
                if len(obj) > 1 and isinstance(obj[1], dict):
                    obj[1]["MTU"] = val
                return val
    except Exception:
        pass
    return mtu


async def run_worker(device_name: str, url: str, scan_lock: asyncio.Lock):
    """Menjalankan jembatan BLE -> HTTP untuk 1 board ESP32 #2 secara mandiri dan otomatis sambung ulang."""
    while True:
        try:
            # Kunci pencarian agar kedua worker tidak memindai Bluetooth bersamaan
            async with scan_lock:
                print(f"[{device_name}] Mencari...")
                if ":" in device_name:
                    device = await BleakScanner.find_device_by_address(device_name, timeout=15.0)
                else:
                    device = await BleakScanner.find_device_by_name(device_name, timeout=15.0)
            if not device:
                print(f"[{device_name}] Tidak ditemukan, coba lagi...")
                await asyncio.sleep(1)
                continue

            pkt_queue = asyncio.Queue()
            write_lock = asyncio.Lock()
            poster = HttpBatchPoster(url)

            try:
                async with BleakClient(device) as client:
                    rx_char = client.services.get_characteristic(RX_CHAR_UUID)
                    if rx_char is None:
                        raise RuntimeError(f"Karakteristik RX {RX_CHAR_UUID} tidak ditemukan")

                    # Baca MTU langsung dari BlueZ D-Bus bila cache bleak masih 23 saat reconnect
                    for _ in range(10):
                        if await query_bluez_mtu(client, rx_char) > 23:
                            break
                        await asyncio.sleep(0.1)

                    max_nr = rx_char.max_write_without_response_size
                    print(f"[{device_name}] Terhubung (MTU={max_nr + 3}, max_write={max_nr}) -> HTTP {url}")

                    async def on_notify(_, data: bytearray):
                        # Segera balas ACK BLE (0x12) agar ESP32 #2 terus memancarkan gelombang
                        async with write_lock:
                            await client.write_gatt_char(rx_char, ACK_BLE, response=False)
                        for i in range(0, len(data), PKT_SIZE):
                            if i + PKT_SIZE <= len(data):
                                await pkt_queue.put(bytes(data[i:i + PKT_SIZE]))

                    await client.start_notify(TX_CHAR_UUID, on_notify)

                    batch = []
                    last_rx = time.monotonic()
                    while client.is_connected:
                        try:
                            pkt = await asyncio.wait_for(pkt_queue.get(), timeout=0.005)
                            batch.append(pkt)
                            last_rx = time.monotonic()
                        except asyncio.TimeoutError:
                            pass

                        if not batch:
                            continue

                        # Paket pembuka (0xFFFF) langsung dikirim tanpa menunggu penuh 32 paket
                        is_header_only = len(batch) == 1 and batch[0][0:2] == b"\xff\xff"
                        if len(batch) >= BATCH_MAX or is_header_only or (time.monotonic() - last_rx >= BATCH_WAIT_SEC):
                            status, resp = await asyncio.to_thread(poster.post, b"".join(batch))
                            failed = set(resp.get("failed", [])) if status != 200 else set()

                            # Susun deretan sinyal balasan 4 byte (0x02=lolos, 0x03=rusak) per paket
                            acks = bytearray()
                            for p in batch:
                                seq = int.from_bytes(p[0:2], "little")
                                is_fail = (status != 200 and (not failed or seq in failed))
                                acks.extend([0x03 if is_fail else 0x02, p[0], p[1], 0x02 if is_fail else 0x00])

                            # Pecah ACK maks 28 byte (7 sinyal) berjeda 15 ms agar pas FIFO I2C 32B & tidak tertahan URB USB 64B
                            max_write = min(28, max(4, (rx_char.max_write_without_response_size // 4) * 4))
                            async with write_lock:
                                for i in range(0, len(acks), max_write):
                                    await client.write_gatt_char(rx_char, bytes(acks[i:i + max_write]), response=False)
                                    if i + max_write < len(acks):
                                        await asyncio.sleep(0.015)

                            batch.clear()
                    print(f"[{device_name}] BLE terputus, menyambung ulang...")
            finally:
                poster.close()
        except Exception as e:
            print(f"[{device_name}] BLE error ({e}), menyambung ulang...")
            await asyncio.sleep(1)


async def discover_targets() -> list:
    """Memindai sekitar untuk menemukan perangkat ESP32 #2A dan ESP32 #2B."""
    while True:
        print("Mencari ESP32 #2 lewat nama atau Service UUID...")
        found = await BleakScanner.discover(timeout=5.0, return_adv=True)
        addrs = [
            addr for addr, (d, adv) in found.items()
            if d.name in DEFAULT_DEVICES
            or adv.local_name in DEFAULT_DEVICES
            or SERVICE_UUID in (adv.service_uuids or [])
        ]
        if addrs:
            print(f"Ditemukan {len(addrs)} perangkat: {addrs}")
            return addrs
        print("Belum ditemukan, coba lagi...")
        await asyncio.sleep(1)


async def main(devices: list, url: str):
    targets = devices if devices else await discover_targets()
    scan_lock = asyncio.Lock()
    await asyncio.gather(*(run_worker(target, url, scan_lock) for target in targets))


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--url", default="http://127.0.0.1:5000/batch")
    parser.add_argument("--devices", nargs="+", default=None)
    args = parser.parse_args()
    try:
        asyncio.run(main(args.devices, args.url))
    except KeyboardInterrupt:
        print("\nBridge berhenti.")
