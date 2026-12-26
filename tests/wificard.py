#!/usr/bin/env python3
"""Model of an Intel 9260 wireless card and an access point, attached to QEMU as an external PCI device."""
import array
import ctypes
import ctypes.util
import hashlib
import hmac
import mmap
import os
import re
import select
import socket
import struct
import subprocess
import tempfile
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class Names:
    def __init__(self):
        names = sorted(set(re.findall(r"\bR\.(\w+)", Path(__file__).read_text())))
        body = "".join(f'printf("%s %llu\\n", "{n}", (unsigned long long)(unsigned)(IWM_{n}));' for n in names)
        with tempfile.TemporaryDirectory() as work:
            source = Path(work, "names.c")
            source.write_text(
                "#include <stdio.h>\n#include <stdint.h>\n#include <endian.h>\n#define __packed __attribute__((packed))\n"
                "#define ETHER_ADDR_LEN 6\n#define IEEE80211_ADDR_LEN 6\n#define IEEE80211_NWID_LEN 32\n"
                "#define le32_to_cpup(p) (*(uint32_t *)(p))\ntypedef uint64_t bus_addr_t;\n"
                "struct ieee80211_frame { uint8_t bytes[24]; };\n"
                f'#include "{ROOT}/vendor/openbsd/dev/pci/if_iwmreg.h"\nint main(void){{{body}}}\n')
            subprocess.run(["gcc", "-w", "-o", f"{work}/names", str(source)], check=True)
            for line in subprocess.check_output([f"{work}/names"], text=True).splitlines():
                name, value = line.split()
                setattr(self, name, int(value))


crypto = ctypes.CDLL(ctypes.util.find_library("crypto"))


def aes(key, block):
    schedule, out = ctypes.create_string_buffer(256), ctypes.create_string_buffer(16)
    crypto.AES_set_encrypt_key(key, len(key) * 8, schedule)
    crypto.AES_encrypt(block, out, schedule)
    return out.raw


def xor(a, b):
    return bytes(x ^ y for x, y in zip(a, b))


def key_wrap(kek, data):
    a, r = b"\xa6" * 8, [data[i:i + 8] for i in range(0, len(data), 8)]
    for j in range(6):
        for i, part in enumerate(r):
            b = aes(kek, a + part)
            a, r[i] = xor(b[:8], struct.pack(">Q", len(r) * j + i + 1)), b[8:]
    return a + b"".join(r)


def cmac(key, data):
    def double(v):
        n = int.from_bytes(v, "big") << 1
        return ((n & (1 << 128) - 1) ^ (0x87 if n >> 128 else 0)).to_bytes(16, "big")
    k1 = double(aes(key, bytes(16)))
    whole = data and len(data) % 16 == 0
    last = data[-16:] if whole else data[len(data) // 16 * 16:] + b"\x80"
    head = data[:len(data) - (16 if whole else len(data) % 16)]
    state = bytes(16)
    for i in range(0, len(head), 16):
        state = aes(key, xor(state, head[i:i + 16]))
    return aes(key, xor(state, xor(last.ljust(16, b"\0"), k1 if whole else double(k1))))


def ccmp(key, header, pn, plain):
    """Encrypt an 802.11 payload with AES-CCMP and return the header, body and MIC."""
    fc = struct.unpack("<H", header[:2])[0]
    masked = struct.pack("<H", fc & 0xc78f if fc & 0x0c == 8 else fc & 0xc7ff)
    aad = masked + header[4:22] + struct.pack("<H", struct.unpack("<H", header[22:24])[0] & 15)
    nonce = b"\0" + header[10:16] + pn.to_bytes(6, "big")
    b0 = b"\x59" + nonce + struct.pack(">H", len(plain))
    auth = struct.pack(">H", len(aad)) + aad
    auth += bytes(-len(auth) % 16)
    state = aes(key, b0)
    blob = auth + plain + bytes(-len(plain) % 16)
    for i in range(0, len(blob), 16):
        state = aes(key, xor(state, blob[i:i + 16]))
    stream = b"".join(aes(key, b"\x01" + nonce + struct.pack(">H", i)) for i in range(len(plain) // 16 + 2))
    return iv(pn, 0 if header[4] & 1 == 0 else 1) + xor(plain, stream[16:]) + xor(state[:8], stream)


def iv(pn, key_id):
    p = pn.to_bytes(6, "little")
    return p[:2] + bytes([0, key_id << 6 | 0x20]) + p[2:]


def kdf(key, label, context, bits):
    out = b""
    for i in range(1, bits // 256 + 2):
        out += hmac.new(key, struct.pack("<H", i) + label + context + struct.pack("<H", bits), hashlib.sha256).digest()
    return out[:bits // 8]


def prf(key, label, context, size):
    out = b""
    for i in range(size // 20 + 1):
        out += hmac.new(key, label + b"\0" + context + bytes([i]), hashlib.sha1).digest()
    return out[:size]


class Curve:
    """NIST P-256, enough of it for WPA3."""
    p = 2**256 - 2**224 + 2**192 + 2**96 - 1
    a = p - 3
    b = 0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b
    q = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551

    @classmethod
    def add(c, one, two):
        if not one or not two:
            return one or two
        (x1, y1), (x2, y2) = one, two
        if x1 == x2:
            if (y1 + y2) % c.p == 0:
                return None
            m = (3 * x1 * x1 + c.a) * pow(2 * y1, -1, c.p)
        else:
            m = (y2 - y1) * pow(x2 - x1, -1, c.p)
        x = (m * m - x1 - x2) % c.p
        return x, (m * (x1 - x) - y1) % c.p

    @classmethod
    def mul(c, n, point):
        out = None
        while n:
            if n & 1:
                out = c.add(out, point)
            point, n = c.add(point, point), n >> 1
        return out

    @classmethod
    def curve(c, x):
        return (x * x * x + c.a * x + c.b) % c.p

    @classmethod
    def map(c, u):
        z = c.p - 10
        m = (z * z * pow(u, 4, c.p) + z * u * u) % c.p
        t = pow(m, c.p - 2, c.p)
        x1 = -c.b * pow(c.a, -1, c.p) * (1 + t) % c.p if m else c.b * pow(z * c.a, -1, c.p) % c.p
        x = x1 if pow(c.curve(x1), (c.p - 1) // 2, c.p) in (0, 1) else z * u * u * x1 % c.p
        y = pow(c.curve(x), (c.p + 1) // 4, c.p)
        return x, y if y & 1 == u & 1 else c.p - y


def n32(v):
    return v.to_bytes(32, "big")


def expand(prk, label, size):
    out = block = b""
    for i in range(1, size // 32 + 2):
        block = hmac.new(prk, block + label + bytes([i]), hashlib.sha256).digest()
        out += block
    return out[:size]


def password_token(password, ssid):
    seed = hmac.new(ssid, password, hashlib.sha256).digest()
    points = [Curve.map(int.from_bytes(expand(seed, b"SAE Hash to Element u%d P%d" % (i, i), 48), "big") % Curve.p) for i in (1, 2)]
    return Curve.add(*points)


class Station:
    """One access point and its association with the card."""
    def __init__(self, card, ssid, password, bssid, channel, wpa3=False):
        self.card, self.ssid, self.password, self.bssid = card, ssid, password, bssid
        self.channel, self.wpa3 = channel, wpa3
        self.pmk = hashlib.pbkdf2_hmac("sha1", password, ssid, 4096, 32) if password and not wpa3 else None
        self.gtk, self.igtk = os.urandom(16), os.urandom(16)
        self.gtk_pn = self.pn = self.sequence = self.replay = 0
        self.connected = self.open = False
        self.present, self.missed = True, 0
        self.mac = self.ptk = None

    def rsn(self):
        if not self.password:
            return b""
        akm = b"\0\x0f\xac" + (b"\x08" if self.wpa3 else b"\x02")
        body = struct.pack("<H", 1) + b"\0\x0f\xac\x04" + (struct.pack("<H", 1) + b"\0\x0f\xac\x04") + struct.pack("<H", 1) + akm
        body += struct.pack("<HH", 0xc0, 0) + b"\0\x0f\xac\x06" if self.wpa3 else struct.pack("<H", 0)
        return bytes([48, len(body)]) + body

    def rates(self):
        fast = bytes([1, 8, 0x8c, 18, 0x98, 36, 0xb0, 72, 96, 108])
        slow = bytes([1, 4, 0x82, 0x84, 0x8b, 0x96])
        return fast if self.channel > 14 else slow + bytes([50, 8, 12, 18, 24, 36, 48, 72, 96, 108])

    def header(self, control, to):
        self.sequence += 1
        return struct.pack("<HH", control, 0) + to + self.bssid + self.bssid + struct.pack("<H", self.sequence << 4 & 0xffff)

    def capability(self):
        return 0x11 if self.password else 1

    def beacon(self, kind=0x80, to=b"\xff" * 6):
        body = struct.pack("<QHH", time.monotonic_ns() // 1000, 100, self.capability())
        body += bytes([0, len(self.ssid)]) + self.ssid + self.rates()
        body += bytes([3, 1, self.channel]) + (bytes([5, 4, 0, 1, 0, 0]) if kind == 0x80 else b"") + self.rsn()
        if self.wpa3:
            body += bytes([244, 1, 0x20])
        self.card.radio(self.header(kind, to) + body, self)

    def manage(self, kind, to, body):
        self.card.radio(self.header(kind, to) + body, self)

    def management(self, kind, header, body):
        sender = header[10:16]
        if kind == 0x40:
            self.beacon(0x50, sender)
        elif kind == 0xb0:
            algorithm, step, status = struct.unpack("<HHH", body[:6])
            self.connected = self.open = False
            if algorithm == 0 and not self.wpa3:
                self.manage(0xb0, sender, struct.pack("<HHH", 0, 2, 0))
            elif algorithm == 3 and self.wpa3:
                self.exchange(sender, step, status, body[6:])
        elif kind in (0x00, 0x20):
            self.mac, self.connected, self.pn = sender, True, 0
            self.card.note("associated " + self.ssid.decode())
            self.manage(0x10 + kind, sender, struct.pack("<HHH", self.capability(), 0, 0xc001) + self.rates())
            if self.password:
                self.anonce, self.replay = os.urandom(32), self.replay + 1
                self.key_frame(0x88 if self.wpa3 else 0x8a, self.anonce, b"", None)
            else:
                self.open = True
        elif kind in (0xc0, 0xa0) and self.connected:
            self.connected = self.open = False
            self.card.note("left " + self.ssid.decode())

    def exchange(self, sender, step, status, body):
        c = Curve
        if step == 1:
            group = struct.unpack("<H", body[:2])[0]
            assert group == 19 and status == 126, (group, status)
            peer_scalar = int.from_bytes(body[2:34], "big")
            peer = int.from_bytes(body[34:66], "big"), int.from_bytes(body[66:98], "big")
            assert (peer[1] ** 2 - c.curve(peer[0])) % c.p == 0
            high, low = max(self.bssid, sender), min(self.bssid, sender)
            value = int.from_bytes(hmac.new(bytes(32), high + low, hashlib.sha256).digest(), "big") % (c.q - 1) + 1
            element = c.mul(value, password_token(self.password, self.ssid))
            secret, mask = (int.from_bytes(os.urandom(32), "big") % (c.q - 2) + 2 for _ in range(2))
            scalar = (secret + mask) % c.q
            x, y = c.mul(mask, element)
            mine = x, c.p - y
            shared = c.mul(secret, c.add(c.mul(peer_scalar, element), peer))
            seed = hmac.new(bytes(32), n32(shared[0]), hashlib.sha256).digest()
            total = n32((scalar + peer_scalar) % c.q)
            keys = kdf(seed, b"SAE KCK and PMK", total, 512)
            self.kck, self.pmk, self.pmkid = keys[:32], keys[32:], total[:16]
            self.mine = n32(scalar), n32(mine[0]) + n32(mine[1])
            self.theirs = body[2:34], body[34:98]
            self.manage(0xb0, sender, struct.pack("<HHHH", 3, 1, 126, 19) + b"".join(self.mine))
        else:
            count = body[:2]
            expected = hmac.new(self.kck, count + b"".join(self.theirs) + b"".join(self.mine), hashlib.sha256).digest()
            good = expected == body[2:34]
            self.card.note("sae " + ("confirmed" if good else "refused"))
            reply = hmac.new(self.kck, b"\1\0" + b"".join(self.mine) + b"".join(self.theirs), hashlib.sha256).digest()
            self.manage(0xb0, sender, struct.pack("<HHH", 3, 2, 0 if good else 1) + (b"\1\0" + reply if good else b""))

    def mic(self, frame):
        if self.wpa3:
            return cmac(self.ptk[:16], frame)
        return hmac.new(self.ptk[:16], frame, hashlib.sha1).digest()[:16]

    def key_frame(self, info, nonce, data, kek):
        if kek:
            data += b"\xdd" + bytes(-(len(data) + 1) % 8) if len(data) % 8 else b""
            data = key_wrap(kek, data)
        body = struct.pack(">BHHQ", 2, info, 16, self.replay) + nonce + bytes(16 + 8 + 8)
        frame = struct.pack(">BBH", 2, 3, len(body) + 18 + len(data)) + body
        mic = self.mic(frame + bytes(16) + struct.pack(">H", len(data)) + data) if self.ptk else bytes(16)
        self.data(b"\x88\x8e", frame + mic + struct.pack(">H", len(data)) + data, self.bssid)

    def handshake(self, frame):
        info, length, replay = struct.unpack(">HHQ", frame[5:17])
        nonce, mic, data = frame[17:49], frame[81:97], frame[99:]
        if info & 8 and not info & 0x200:
            ordered = min(self.bssid, self.mac) + max(self.bssid, self.mac) + min(nonce, self.anonce) + max(nonce, self.anonce)
            self.ptk = (kdf(self.pmk, b"Pairwise key expansion", ordered, 384) if self.wpa3
                        else prf(self.pmk, b"Pairwise key expansion", ordered, 48))
            if self.mic(frame[:81] + bytes(16) + frame[97:]) != mic:
                self.card.note("wrong password")
                self.ptk = None
                return
            self.replay += 1
            keys = self.rsn() + bytes([0xdd, 22, 0, 0x0f, 0xac, 1, 1, 0]) + self.gtk
            if self.wpa3:
                keys += bytes([0xdd, 28, 0, 0x0f, 0xac, 9]) + struct.pack("<H", 4) + bytes(6) + self.igtk
            self.key_frame(0x13c8 if self.wpa3 else 0x13ca, self.anonce, keys, self.ptk[16:32])
        elif info & 0x200:
            if self.mic(frame[:81] + bytes(16) + frame[97:]) != mic:
                self.card.note("bad final message")
                return
            self.open = True
            self.card.note("keys agreed")

    def data(self, kind, payload, source, to=None):
        to = to or self.mac
        group = to[0] & 1
        protect = self.open and self.password
        control = 0x208 | (0x4000 if protect else 0)
        self.sequence += 1
        header = struct.pack("<HH", control, 0) + to + self.bssid + source + struct.pack("<H", self.sequence << 4 & 0xffff)
        body = b"\xaa\xaa\x03\0\0\0" + kind + payload
        if protect and group:
            self.gtk_pn += 1
            self.card.radio(header + ccmp(self.gtk, header, self.gtk_pn, body), self)
        elif protect:
            self.pn += 1
            self.card.radio(header + iv(self.pn, 0) + body, self, decrypted=True)
        else:
            self.card.radio(header + body, self)

    def received(self, frame, key):
        control = struct.unpack("<H", frame[:2])[0]
        if control & 0x0c == 0:
            self.management(control & 0xfc, frame[:24], frame[24:])
            return
        if control & 0x0c != 8 or control & 0x40:
            return
        size = 26 if control & 0x80 else 24
        body = frame[size:]
        if control & 0x4000:
            assert self.ptk and key == self.ptk[32:48], "frame encrypted with the wrong key"
            body = body[8:]
        if body[:3] != b"\xaa\xaa\x03":
            return
        kind, payload = body[6:8], body[8:]
        if kind == b"\x88\x8e":
            self.handshake(payload)
        elif self.open and (control & 0x4000 or not self.password):
            self.card.uplink(frame[16:22] + frame[10:16] + kind + payload)


class Card:
    def __init__(self, stations, network=None, mac=bytes.fromhex("0200000926aa"), resp_v3=True, asleep=False, forgets=False):
        self.R = Names()
        self.mac, self.resp_v3, self.forgets = mac, resp_v3, forgets
        self.stations = [Station(self, *s) for s in stations]
        self.network = network
        self.events, self.commands = [], []
        self.memory = []
        self.host, self.sock = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        self.intr = self.resample = None
        self.config = bytearray(256)
        self.config[0:4] = struct.pack("<HH", 0x8086, 0x2526)
        self.config[6] = 0x10
        self.config[8:12] = struct.pack("<I", 0x02800029)
        self.config[0x10:0x18] = struct.pack("<Q", 4)
        self.config[0x2c:0x30] = struct.pack("<HH", 0x8086, 0x0014)
        self.config[0x34], self.config[0x3d] = 0xc8, 1
        self.config[0xc8:0xce] = struct.pack("<HHH", 0x4001, 3, 3 if asleep else 0)
        self.config[0x40:0x44] = struct.pack("<I", 0x00020010)
        self.reset()

    def start(self):
        threading.Thread(target=self.run, daemon=True).start()

    def note(self, text):
        self.events.append(text)

    def reset(self):
        self.registers, self.prph, self.sram = {}, {}, {}
        self.asserted, self.ict, self.ict_at = False, 0, 0
        self.pending, self.taken, self.free = [], 0, 0
        self.read_at = {}
        self.timers = []
        self.booted = False

    def find(self, address, size):
        for base, length, view in self.memory:
            if base <= address and address + size <= base + length:
                return view, address - base
        raise ValueError(f"device access to {address:#x}+{size}")

    def load(self, address, size):
        view, at = self.find(address, size)
        return view[at:at + size]

    def store(self, address, data):
        view, at = self.find(address, len(data))
        view[at:at + len(data)] = data

    def interrupt(self, bits=0):
        R, r = self.R, self.registers
        r[R.CSR_INT] = r.get(R.CSR_INT, 0) | bits
        pending = r[R.CSR_INT] & r.get(R.CSR_INT_MASK, 0)
        if not pending:
            self.asserted = False
            return
        if self.asserted:
            return
        self.asserted = True
        if self.ict:
            self.store(self.ict + self.ict_at * 4, struct.pack("<I", pending & 0xff | pending >> 16 & 0xff00))
            self.ict_at = (self.ict_at + 1) % 1024
        os.write(self.intr, struct.pack("<Q", 1))

    def packet(self, code, payload, group=0, idx=0, qid=0x80):
        self.pending.append(struct.pack("<IBBBB", len(payload) + 4, code, group, idx, qid) + payload)
        self.flush()

    def flush(self):
        R = self.R
        ring, status = (self.prph.get(at & 0xfffff, 0) | self.prph.get(at + 4 & 0xfffff, 0) << 32
                        for at in (R.RFH_Q0_FRBDCB_BA_LSB, R.RFH_Q0_URBD_STTS_WPTR_LSB))
        moved = False
        while self.pending and ring and (self.free - self.taken) % 512:
            address, = struct.unpack("<Q", self.load(ring + self.taken * 8, 8))
            data = self.pending.pop(0)
            assert len(data) <= 4000
            self.store(address & ~0xfff, data + bytes(-len(data) % 64) + struct.pack("<I", R.FH_RSCSR_FRAME_INVALID))
            self.taken = (self.taken + 1) % 512
            self.store(status, struct.pack("<H", self.taken))
            moved = True
        if moved:
            self.registers[R.CSR_FH_INT_STATUS] = self.registers.get(R.CSR_FH_INT_STATUS, 0) | R.CSR_FH_INT_RX_MASK
            self.interrupt(R.CSR_INT_BIT_FH_RX)

    def radio(self, frame, station, decrypted=False):
        R = self.R
        status = R.RX_MPDU_RES_STATUS_CRC_OK | R.RX_MPDU_RES_STATUS_OVERRUN_OK
        if decrypted:
            status |= R.RX_MPDU_RES_STATUS_SEC_CCM_ENC | R.RX_MPDU_RES_STATUS_DEC_DONE | R.RX_MPDU_RES_STATUS_MIC_OK
        now = int(time.monotonic() * 1e6)
        first = struct.pack("<HBBBHBHHHBBI", len(frame), 0, 12, 0, 0, 0, 0, 0, status, 0, 0, 0)
        second = struct.pack("<IIIBBBBIQ", 0, 0, 0x4000 | 13, 50, 52, station.channel, 0, now & 0xffffffff, now)
        self.packet(R.REPLY_RX_MPDU_CMD, first + second + frame)

    def uplink(self, frame):
        if self.network:
            try:
                self.network[0].sendto(frame, self.network[1])
            except (ConnectionRefusedError, FileNotFoundError, BlockingIOError):
                pass

    def alive(self):
        self.booted = True
        payload = struct.pack("<HHIIBBBBI", 0xcafe, 0, 0, 46, 0, 0, 0, 0, 0)
        payload += struct.pack("<IIIIIIIIIIII", 0x800000, 0x801000, 0, 0, 0, 0xa02c00, 0, 0, 0, 46, 0x802000, 0)
        self.packet(self.R.ALIVE, payload)

    def section(self, kind):
        R = self.R
        if kind == R.NVM_SECTION_TYPE_SW:
            return struct.pack("<HHHH", 0xe41, 0, 0, 1) + bytes(24)
        if kind == R.NVM_SECTION_TYPE_REGULATORY:
            flags = R.NVM_CHANNEL_VALID | R.NVM_CHANNEL_ACTIVE | R.NVM_CHANNEL_WIDE
            return struct.pack("<H", flags) * 51 + bytes(400)
        if kind == R.NVM_SECTION_TYPE_HW_8000:
            return bytes(64)
        if kind == R.NVM_SECTION_TYPE_PHY_SKU:
            return struct.pack("<II", 3 << 24 | 3 << 28, 15) + bytes(24)
        return None

    def command(self, code, group, idx, qid, body):
        R = self.R
        self.commands.append((group, code))
        reply = struct.pack("<I", 0)
        after = []
        if (group, code) == (0, R.NVM_ACCESS_CMD):
            _, _, kind, offset, length = struct.unpack("<BBHHH", body[:8])
            data = self.section(kind)
            part = data[offset:offset + length] if data else b""
            reply = struct.pack("<HHHH", offset, len(part), kind, 0 if data else 1) + part
        elif (group, code) == (0, R.PHY_CONFIGURATION_CMD):
            if self.first_image:
                for kind in (1, 2):
                    after.append((R.CALIB_RES_NOTIF_PHY_DB, struct.pack("<HH", kind, 16) + bytes(16)))
                after.append((R.INIT_COMPLETE_NOTIF, b""))
        elif group == 0 and code in (R.ADD_STA, R.ADD_STA_KEY):
            reply = struct.pack("<I", 1)
        elif (group, code) == (0, R.MCC_UPDATE_CMD):
            reply = struct.pack("<IHBBHHI", 0, 0x5a5a, 0, 0, 0, 0, 0) if self.resp_v3 else struct.pack("<IHBBI", 0, 0x5a5a, 0, 0, 0)
        elif (group, code) == (0, R.TIME_EVENT_CMD):
            color, _, event = struct.unpack("<III", body[:12])
            reply = struct.pack("<IIII", 0, event, 77, color)
            self.timers.append((time.monotonic() + 0.5, lambda: self.packet(
                R.TIME_EVENT_NOTIFICATION, struct.pack("<IIIIII", 0, 0, 77, color, R.TE_V2_NOTIF_HOST_EVENT_END, 1))))
        elif (group, code) == (0, R.SCD_QUEUE_CFG):
            reply = bytes([0, body[1], body[2], body[3]])
        elif (group, code) == (1, R.SCAN_REQ_UMAC):
            self.timers.append((time.monotonic() + 0.2, self.scan))
        self.packet(code, reply, group, idx, qid)
        for kind, payload in after:
            self.packet(kind, payload)

    def scan(self):
        for station in self.stations:
            if station.present:
                station.beacon()
        self.packet(self.R.SCAN_COMPLETE_UMAC, struct.pack("<IBBBBII", 0, 1, 1, 1, 0, 0, 0))

    def transmit(self, idx, qid, body):
        R = self.R
        length, _, flags = struct.unpack("<HHI", body[:8])
        secure, key = body[17], body[20:36]
        frame = body[56:]
        control = struct.unpack("<H", frame[:2])[0]
        size = 24 if control & 0x0c == 0 else 26 if control & 0x80 else 24
        pad = -size % 4 if flags & R.TX_CMD_FLG_MH_PAD else 0
        frame = frame[:size] + frame[size + pad:]
        resp = struct.pack("<BBBBIHB9sHHIHHBBH", 1, 0, 0, 0, 0x4000 | 13, 0, 0, bytes(9), 0, 0, 0, 0, len(frame), 0, 0, 0)
        self.packet(R.TX_CMD, resp + struct.pack("<HBBI", R.TX_STATUS_SUCCESS, 0, 0, (idx + 1) & 0xff), 0, idx, qid)
        for station in self.stations:
            if frame[4:10] == station.bssid and station.present:
                station.received(frame, key if secure & 7 == R.TX_CMD_SEC_CCM else None)

    def doorbell(self, value):
        R = self.R
        qid, end = value >> 8 & 0xff, value & 0xff
        at = self.read_at.setdefault(qid, end)
        ring = self.registers.get(self.queue_register(qid), 0) << 8
        if not self.booted:
            self.read_at[qid] = end
            return
        while at != end:
            descriptor = self.load(ring + at * 128, 128)
            data = b""
            for i in range(descriptor[3] & 0x1f):
                low, high = struct.unpack("<IH", descriptor[4 + i * 6:10 + i * 6])
                data += self.load(low | (high & 15) << 32, high >> 4)
            at = (at + 1) % 256
            self.read_at[qid] = at
            code, group, idx, queue = data[:4]
            if qid == 0:
                self.command(code, group, idx, queue, data[8 if group else 4:])
            elif code == R.TX_CMD:
                self.transmit(idx, queue, data[4:])

    def queue_register(self, qid):
        R = self.R
        if qid < 16:
            return R.FH_MEM_CBBC_0_15_LOWER_BOUND + qid * 4
        return R.FH_MEM_CBBC_16_19_LOWER_BOUND + (qid - 16) * 4 if qid < 20 else R.FH_MEM_CBBC_20_31_LOWER_BOUND + (qid - 20) * 4

    def read(self, address):
        R, r = self.R, self.registers
        value = r.get(address, 0)
        if address == R.CSR_HW_REV:
            return 0x321
        if address == R.CSR_GP_CNTRL:
            return value | 1 << 27 | (R.CSR_GP_CNTRL_REG_FLAG_MAC_CLOCK_READY if value & R.CSR_GP_CNTRL_REG_FLAG_INIT_DONE else 0)
        if address == R.CSR_RESET and value & R.CSR_RESET_REG_FLAG_STOP_MASTER:
            return value | R.CSR_RESET_REG_FLAG_MASTER_DISABLED
        if address == R.HBUS_TARG_PRPH_RDAT:
            at = r.get(R.HBUS_TARG_PRPH_RADDR, 0) & 0xfffff
            if at == R.WFMP_MAC_ADDR_0 & 0xfffff:
                return int.from_bytes(self.mac[:4], "big")
            if at == R.WFMP_MAC_ADDR_1 & 0xfffff:
                return int.from_bytes(self.mac[4:], "big")
            if at == R.SCD_SRAM_BASE_ADDR & 0xfffff:
                return 0xa02c00
            return self.prph.get(at, 0)
        if address == R.HBUS_TARG_MEM_RDAT:
            at = r.get(R.HBUS_TARG_MEM_RADDR, 0)
            r[R.HBUS_TARG_MEM_RADDR] = at + 4
            return self.sram.get(at, 0)
        if R.FH_TSSR_TX_STATUS_REG == address or address == R.FH_MEM_RSSR_RX_STATUS_REG:
            return 0xffffffff
        return value

    def write(self, address, value, size):
        R, r = self.R, self.registers
        if size < 4:
            shift = (address & 3) * 8
            whole = r.get(address & ~3, 0)
            value = whole & ~((1 << size * 8) - 1 << shift) | value << shift
            address &= ~3
        value &= 0xffffffff
        if address == R.CSR_INT:
            r[address] = r.get(address, 0) & ~value
            self.interrupt()
            return
        if address == R.CSR_FH_INT_STATUS:
            r[address] = r.get(address, 0) & ~value
            return
        r[address] = value
        if address == R.CSR_INT_MASK:
            self.interrupt()
        elif address == R.CSR_DRAM_INT_TBL_REG:
            self.ict = (value & 0x7ffffff) << 12 if value & R.CSR_DRAM_INT_TBL_ENABLE else 0
            self.ict_at = 0
        elif address == R.CSR_RESET and value & R.CSR_RESET_REG_FLAG_SW_RESET:
            self.reset()
            for station in self.stations:
                station.connected = station.open = False
        elif address == R.HBUS_TARG_PRPH_WDAT:
            self.prph[r.get(R.HBUS_TARG_PRPH_WADDR, 0) & 0xfffff] = value
        elif address == R.HBUS_TARG_MEM_WDAT:
            at = r.get(R.HBUS_TARG_MEM_WADDR, 0)
            self.sram[at] = value
            r[R.HBUS_TARG_MEM_WADDR] = at + 4
        elif address == R.HBUS_TARG_WRPTR:
            self.doorbell(value)
        elif address == R.RFH_Q0_FRBDCB_WIDX_TRG:
            self.free = value & 511
            self.flush()
        elif address == self.load_control and value & R.FH_TCSR_TX_CONFIG_REG_VAL_DMA_CHNL_ENABLE and not self.booted:
            source = r[self.load_control + self.source_offset] | (r[self.load_control + self.source_offset + 4] >> 28) << 32
            count = r[self.load_control + self.source_offset + 4] & 0xfffff
            self.image.update(self.load(source, count))
            self.loaded += count
            r[R.CSR_FH_INT_STATUS] = r.get(R.CSR_FH_INT_STATUS, 0) | R.CSR_FH_INT_TX_MASK
            self.interrupt(R.CSR_INT_BIT_FH_TX)
        elif address == R.FH_UCODE_LOAD_STATUS and value == 0xffffffff:
            self.note(f"firmware {self.loaded} {self.image.hexdigest()}")
            self.first_image = len([e for e in self.events if e.startswith("firmware ")]) % 2 == 0 or self.boots == 0
            self.boots += 1
            self.restart()
            self.timers.append((time.monotonic() + 0.01, self.alive))

    boots = 0
    first_image = True

    def restart(self):
        self.image, self.loaded = hashlib.sha256(), 0

    def message(self):
        data, ancillary, _, _ = self.sock.recvmsg(16, socket.CMSG_SPACE(64))
        if not data:
            return False
        fds = array.array("i")
        for level, kind, payload in ancillary:
            if (level, kind) == (socket.SOL_SOCKET, socket.SCM_RIGHTS):
                fds.frombytes(payload[:len(payload) - len(payload) % 4])
        while len(data) < 16:
            data += self.sock.recv(16 - len(data))
        command, size = struct.unpack("<i4xQ", data)
        body = b""
        while len(body) < size:
            body += self.sock.recv(size - len(body))
        if command == 0:
            for _, _, view in self.memory:
                view.close()
            self.memory = []
            words = struct.unpack("<24Q", body[:192])
            for i, fd in enumerate(fds):
                view = mmap.mmap(fd, words[8 + i], offset=words[16 + i])
                self.memory.append((words[i], words[8 + i], view))
                os.close(fd)
            return True
        if command == 6:
            self.intr, self.resample = fds
            return True
        reply = 0
        if command in (2, 3):
            address, value, length = struct.unpack("<IIi", body[:12])
            if command == 3:
                reply = int.from_bytes(self.config[address:address + length], "little")
            else:
                self.configure(address, value.to_bytes(4, "little")[:length])
        elif command in (4, 5):
            address, value, length = struct.unpack("<QQI", body[:20])
            address -= struct.unpack("<Q", self.config[0x10:0x18])[0] & ~15
            if self.config[0xcc] & 3:
                reply = (1 << length * 8) - 1 if command == 5 else 0
            elif command == 5:
                reply = self.read(address & ~3) >> (address & 3) * 8 & (1 << length * 8) - 1
            else:
                self.write(address, value & (1 << length * 8) - 1, length)
        elif command == 7:
            self.reset()
        self.sock.sendall(struct.pack("<i4xQQ", 1, 8, reply))
        return True

    def configure(self, address, data):
        for i, value in enumerate(data):
            at = address + i
            if 0x10 <= at < 0x18:
                self.config[at] = value & (0xff if at >= 0x12 else 0xc0 if at == 0x11 else 0) | (4 if at == 0x10 else 0)
            elif at == 0xcc:
                if self.config[at] & 3 and not value & 3:
                    self.config[4:6] = bytes(2)
                    self.config[0x10:0x18] = struct.pack("<Q", 4)
                self.config[at] = value
            elif at == 4 and value & 2 and self.forgets:
                self.forgets = False
                self.config[0x10:0x18] = struct.pack("<Q", 4)
            elif at in (4, 5, 0x3c) or at >= 0x40:
                self.config[at] = value

    def run(self):
        R = self.R
        self.restart()
        self.load_control = R.FH_TCSR_LOWER_BOUND + 0x20 * 9
        self.source_offset = R.FH_TFDIB_LOWER_BOUND + 8 * 9 - self.load_control
        beat = time.monotonic()
        while True:
            sources = [self.sock]
            if self.resample:
                sources.append(self.resample)
            if self.network:
                sources.append(self.network[0])
            ready, _, _ = select.select(sources, [], [], 0.05)
            if self.resample in ready:
                os.read(self.resample, 8)
                self.asserted = False
                self.interrupt()
            if self.sock in ready:
                try:
                    if not self.message():
                        return
                except ConnectionResetError:
                    return
            if self.network and self.network[0] in ready:
                self.downlink(self.network[0].recv(2048))
            now = time.monotonic()
            due = [t for t in self.timers if t[0] <= now]
            self.timers = [t for t in self.timers if t[0] > now]
            for _, action in due:
                action()
            if now - beat > 0.5:
                beat = now
                for station in self.stations:
                    if station.connected and station.present:
                        station.beacon()
                        station.missed = 0
                    elif station.connected:
                        station.missed += 5
                        self.packet(R.MISSED_BEACONS_NOTIFICATION, struct.pack("<5I", 0, station.missed, station.missed, 5, 0))

    def downlink(self, frame):
        for station in self.stations:
            if station.open and (frame[0] & 1 or frame[:6] == station.mac):
                station.data(frame[12:14], frame[14:], frame[6:12], frame[:6])

    def arguments(self):
        return ["-device", "pci-bridge,id=slot,chassis_nr=1", "-device", f"x-pci-proxy-dev,bus=slot,addr=1,fd={self.host.fileno()}"]
