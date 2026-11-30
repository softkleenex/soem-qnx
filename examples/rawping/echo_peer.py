#!/usr/bin/env python3
"""Echo peer for rawping: answers Ethernet frames tunnelled over UDP.

Wire it to a QEMU NIC with
    -netdev dgram,id=n1,local.type=inet,local.host=127.0.0.1,local.port=6000,
                       remote.type=inet,remote.host=127.0.0.1,remote.port=6001
and run:  python3 echo_peer.py --listen 127.0.0.1:6001

Every frame with EtherType 0x88B5 is sent back with destination := source
and source := 02:00:00:00:00:02. Everything else (IPv6 ND, DHCP...) is ignored.
"""
import argparse
import socket
import struct

ap = argparse.ArgumentParser()
ap.add_argument("--listen", default="127.0.0.1:6001")
a = ap.parse_args()
host, port = a.listen.rsplit(":", 1)
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind((host, int(port)))
print(f"echo_peer listening on udp://{a.listen}", flush=True)
n = 0
while True:
    frame, src = s.recvfrom(2048)
    if len(frame) < 14 or struct.unpack_from("!H", frame, 12)[0] != 0x88B5:
        continue
    reply = frame[6:12] + b"\x02\x00\x00\x00\x00\x02" + frame[12:]
    s.sendto(reply, src)
    n += 1
    if n % 100 == 1:
        print(f"echoed {n} frame(s)", flush=True)
