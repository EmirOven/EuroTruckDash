#!/usr/bin/env python3
"""
Minimal Classic Bluetooth HID (HIDP) Joystick server for EuroTruckDash.

Uses only Python 3 stdlib:
  - Raw AF_UNIX D-Bus wire client to register the 0x1124 HID SDP record with
    BlueZ's org.bluez.ProfileManager1 (keeps the socket open for lifetime).
  - Raw AF_BLUETOOTH / BTPROTO_L2CAP SEQPACKET sockets on PSM 17 (control) and
    PSM 19 (interrupt).
  - Local UDP socket 127.0.0.1:25556 receiving 4-byte HID joystick reports from
    eurotruck-dash and sending them as HIDP DATA|INPUT (0xA1) packets.
"""

import os
import select
import signal
import socket
import struct
import sys

HID_UUID = "00001124-0000-1000-8000-00805f9b34fb"
PROFILE_PATH = "/org/eurotruck/hid"
PSM_CTRL = 17
PSM_INTR = 19
UDP_HOST = "127.0.0.1"
UDP_PORT = 25556

# Exact 39-byte generic Joystick descriptor matching src/hid_gamepad.c:
#   Byte 0-1: 16 generic buttons (Button 1..16)
#   Byte 2:   X axis (-127..127)
#   Byte 3:   Y axis (-127..127)
REPORT_DESC_HEX = (
    "0501"  # Usage Page (Generic Desktop)
    "0904"  # Usage (Joystick)
    "A101"  # Collection (Application)
    "0509"  #   Usage Page (Button)
    "1901"  #   Usage Minimum (1)
    "2910"  #   Usage Maximum (16)
    "1500"  #   Logical Minimum (0)
    "2501"  #   Logical Maximum (1)
    "7501"  #   Report Size (1)
    "9510"  #   Report Count (16)
    "8102"  #   Input (Data, Var, Abs)
    "0501"  #   Usage Page (Generic Desktop)
    "0930"  #   Usage (X)
    "0931"  #   Usage (Y)
    "1581"  #   Logical Minimum (-127)
    "257F"  #   Logical Maximum (127)
    "7508"  #   Report Size (8)
    "9502"  #   Report Count (2)
    "8102"  #   Input (Data, Var, Abs)
    "C0"    # End Collection
)

SDP_RECORD_XML = f"""<?xml version="1.0" encoding="UTF-8" ?>
<record>
  <attribute id="0x0001">
    <sequence>
      <uuid value="0x1124" />
    </sequence>
  </attribute>
  <attribute id="0x0004">
    <sequence>
      <sequence>
        <uuid value="0x0100" />
        <uint16 value="0x0011" />
      </sequence>
      <sequence>
        <uuid value="0x0011" />
      </sequence>
    </sequence>
  </attribute>
  <attribute id="0x0005">
    <sequence>
      <uuid value="0x1002" />
    </sequence>
  </attribute>
  <attribute id="0x0006">
    <sequence>
      <uint16 value="0x656e" />
      <uint16 value="0x006a" />
      <uint16 value="0x0100" />
    </sequence>
  </attribute>
  <attribute id="0x0009">
    <sequence>
      <sequence>
        <uuid value="0x1124" />
        <uint16 value="0x0100" />
      </sequence>
    </sequence>
  </attribute>
  <attribute id="0x000d">
    <sequence>
      <sequence>
        <sequence>
          <uuid value="0x0100" />
          <uint16 value="0x0013" />
        </sequence>
        <sequence>
          <uuid value="0x0011" />
        </sequence>
      </sequence>
    </sequence>
  </attribute>
  <attribute id="0x0100">
    <text value="ETS Dashboard" />
  </attribute>
  <attribute id="0x0101">
    <text value="Generic HID Joystick" />
  </attribute>
  <attribute id="0x0102">
    <text value="EuroTruckDash" />
  </attribute>
  <attribute id="0x0201">
    <uint16 value="0x0111" />
  </attribute>
  <attribute id="0x0202">
    <uint8 value="0x04" />
  </attribute>
  <attribute id="0x0203">
    <uint8 value="0x00" />
  </attribute>
  <attribute id="0x0204">
    <boolean value="true" />
  </attribute>
  <attribute id="0x0205">
    <boolean value="true" />
  </attribute>
  <attribute id="0x0206">
    <sequence>
      <sequence>
        <uint8 value="0x22" />
        <text encoding="hex" value="{REPORT_DESC_HEX}" />
      </sequence>
    </sequence>
  </attribute>
  <attribute id="0x0207">
    <sequence>
      <sequence>
        <uint16 value="0x0409" />
        <uint16 value="0x0100" />
      </sequence>
    </sequence>
  </attribute>
  <attribute id="0x0209">
    <boolean value="true" />
  </attribute>
  <attribute id="0x020a">
    <boolean value="true" />
  </attribute>
  <attribute id="0x020b">
    <uint16 value="0x0100" />
  </attribute>
  <attribute id="0x020c">
    <uint16 value="0x0c80" />
  </attribute>
  <attribute id="0x020d">
    <boolean value="true" />
  </attribute>
  <attribute id="0x020e">
    <boolean value="true" />
  </attribute>
</record>
"""


# ---- Minimal AF_UNIX D-Bus wire encoder (little-endian) ----

def _pad(buf: bytearray, align: int) -> None:
    rem = len(buf) % align
    if rem:
        buf.extend(b"\x00" * (align - rem))


def _enc_str(buf: bytearray, s: str) -> None:
    _pad(buf, 4)
    b = s.encode("utf-8")
    buf.extend(struct.pack("<I", len(b)))
    buf.extend(b)
    buf.append(0)


def _enc_sig(buf: bytearray, sig: str) -> None:
    b = sig.encode("ascii")
    buf.append(len(b))
    buf.extend(b)
    buf.append(0)


def _enc_variant(buf: bytearray, sig: str, val) -> None:
    _enc_sig(buf, sig)
    if sig == "s":
        _enc_str(buf, val)
    elif sig == "b":
        _pad(buf, 4)
        buf.extend(struct.pack("<I", 1 if val else 0))
    else:
        raise ValueError(f"unsupported variant sig: {sig}")


def _enc_header_field(buf: bytearray, code: int, sig: str, val: str) -> None:
    _pad(buf, 8)
    buf.append(code)
    _enc_sig(buf, sig)
    if sig in ("o", "s"):
        _enc_str(buf, val)
    elif sig == "g":
        _enc_sig(buf, val)


def _dbus_call(sock: socket.socket, serial: int, dest: str, path: str,
               iface: str, member: str, body: bytes, body_sig: str) -> None:
    hdr_fields = bytearray()
    _enc_header_field(hdr_fields, 1, "o", path)      # PATH
    _enc_header_field(hdr_fields, 2, "s", iface)     # INTERFACE
    _enc_header_field(hdr_fields, 3, "s", member)    # MEMBER
    _enc_header_field(hdr_fields, 6, "s", dest)      # DESTINATION
    if body_sig:
        _enc_header_field(hdr_fields, 8, "g", body_sig)  # SIGNATURE

    msg = bytearray()
    msg.extend(struct.pack("<BBBBII", ord("l"), 1, 0, 1, len(body), serial))
    msg.extend(struct.pack("<I", len(hdr_fields)))
    msg.extend(hdr_fields)
    _pad(msg, 8)
    msg.extend(body)
    sock.sendall(msg)


def _dbus_recv_reply(sock: socket.socket) -> tuple[int, bytes]:
    while True:
        hdr = b""
        while len(hdr) < 16:
            chunk = sock.recv(16 - len(hdr))
            if not chunk:
                raise RuntimeError("D-Bus closed")
            hdr += chunk
        endian, mtype, _flags, _ver, body_len, _serial, fields_len = struct.unpack("<BBBBIII", hdr)
        if endian != ord("l"):
            raise RuntimeError(f"unexpected D-Bus endian: {endian}")
        pad = (8 - (fields_len % 8)) % 8
        total_rest = fields_len + pad + body_len
        rest = b""
        while len(rest) < total_rest:
            chunk = sock.recv(total_rest - len(rest))
            if not chunk:
                raise RuntimeError("D-Bus truncated")
            rest += chunk
        if mtype == 4:
            # Skip asynchronous D-Bus signals (e.g. NameAcquired)
            continue
        return mtype, rest[fields_len + pad:]


def dbus_register_hid_profile() -> socket.socket:
    bus_path = "/var/run/dbus/system_bus_socket"
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    sock.connect(bus_path)

    # EXTERNAL auth using current UID (hex ASCII)
    uid_hex = str(os.getuid()).encode("ascii").hex().encode("ascii")
    sock.sendall(b"\x00AUTH EXTERNAL " + uid_hex + b"\r\n")
    resp = sock.recv(256)
    if not resp.startswith(b"OK "):
        raise RuntimeError(f"D-Bus AUTH failed: {resp!r}")
    sock.sendall(b"BEGIN\r\n")

    # 1. Hello
    _dbus_call(sock, 1, "org.freedesktop.DBus", "/org/freedesktop/DBus",
               "org.freedesktop.DBus", "Hello", b"", "")
    mtype, body = _dbus_recv_reply(sock)
    if mtype != 2:
        raise RuntimeError(f"D-Bus Hello failed: mtype={mtype} body={body!r}")

    # 2. RegisterProfile(o path, s uuid, a{sv} options)
    body_buf = bytearray()
    _enc_str(body_buf, PROFILE_PATH)
    _enc_str(body_buf, HID_UUID)

    opts_buf = bytearray()
    opts = [
        ("Name", "s", "ETS Dashboard"),
        ("ServiceRecord", "s", SDP_RECORD_XML),
        ("Role", "s", "server"),
        ("RequireAuthentication", "b", False),
        ("RequireAuthorization", "b", False),
        ("AutoConnect", "b", True),
    ]
    for k, sig, val in opts:
        _pad(opts_buf, 8)
        _enc_str(opts_buf, k)
        _enc_variant(opts_buf, sig, val)

    _pad(body_buf, 4)
    body_buf.extend(struct.pack("<I", len(opts_buf)))
    _pad(body_buf, 8)
    body_buf.extend(opts_buf)

    _dbus_call(sock, 2, "org.bluez", "/org/bluez",
               "org.bluez.ProfileManager1", "RegisterProfile",
               bytes(body_buf), "osa{sv}")
    mtype, body = _dbus_recv_reply(sock)
    if mtype != 2:
        raise RuntimeError(f"RegisterProfile failed: mtype={mtype} body={body!r}")

    print("[bt-hid] registered SDP HID profile (0x1124)", flush=True)
    return sock


def main() -> int:
    running = True

    def _stop(_sig, _frame):
        nonlocal running
        running = False

    signal.signal(signal.SIGINT, _stop)
    signal.signal(signal.SIGTERM, _stop)

    dbus_sock = dbus_register_hid_profile()

    ctrl_srv = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    ctrl_srv.bind(("00:00:00:00:00:00", PSM_CTRL))
    ctrl_srv.listen(1)

    intr_srv = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    intr_srv.bind(("00:00:00:00:00:00", PSM_INTR))
    intr_srv.listen(1)

    udp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    udp_sock.bind((UDP_HOST, UDP_PORT))

    ctrl_conn = None
    intr_conn = None

    print(f"[bt-hid] listening on L2CAP PSM {PSM_CTRL}/{PSM_INTR}, UDP {UDP_HOST}:{UDP_PORT}", flush=True)

    try:
        while running:
            rlist = [dbus_sock, ctrl_srv, intr_srv, udp_sock]
            if ctrl_conn is not None:
                rlist.append(ctrl_conn)
            if intr_conn is not None:
                rlist.append(intr_conn)

            readable, _, _ = select.select(rlist, [], [], 1.0)
            for s in readable:
                if s is dbus_sock:
                    data = dbus_sock.recv(4096)
                    if not data:
                        print("[bt-hid] D-Bus connection closed", flush=True)
                        running = False
                        break
                elif s is ctrl_srv:
                    conn, addr = ctrl_srv.accept()
                    if ctrl_conn is not None:
                        ctrl_conn.close()
                    ctrl_conn = conn
                    print(f"[bt-hid] control connected from {addr[0]}", flush=True)
                elif s is intr_srv:
                    conn, addr = intr_srv.accept()
                    if intr_conn is not None:
                        intr_conn.close()
                    intr_conn = conn
                    print(f"[bt-hid] interrupt connected from {addr[0]}", flush=True)
                elif s is ctrl_conn:
                    data = ctrl_conn.recv(1024)
                    if not data:
                        print("[bt-hid] control disconnected", flush=True)
                        ctrl_conn.close()
                        ctrl_conn = None
                    else:
                        # Respond HANDSHAKE SUCCESS (0x00) to HIDP SET_PROTOCOL / SET_REPORT / etc.
                        msg_type = data[0] & 0xF0
                        if msg_type in (0x60, 0x70, 0x50):
                            try:
                                ctrl_conn.send(b"\x00")
                            except OSError:
                                pass
                elif s is intr_conn:
                    data = intr_conn.recv(1024)
                    if not data:
                        print("[bt-hid] interrupt disconnected", flush=True)
                        intr_conn.close()
                        intr_conn = None
                elif s is udp_sock:
                    pkt, _ = udp_sock.recvfrom(64)
                    if len(pkt) == 4 and intr_conn is not None:
                        try:
                            intr_conn.send(b"\xA1" + pkt)
                        except OSError as e:
                            print(f"[bt-hid] send error: {e}", flush=True)
                            try:
                                intr_conn.close()
                            except OSError:
                                pass
                            intr_conn = None
    finally:
        for sock in (ctrl_conn, intr_conn, udp_sock, intr_srv, ctrl_srv, dbus_sock):
            if sock is not None:
                try:
                    sock.close()
                except OSError:
                    pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
