#!/usr/bin/env python3
"""Ask a BLACK server for its name, map and players without joining it.

    python3 server/query.py 189.126.105.191        # port 1508
    python3 server/query.py 192.168.1.20:1600

Prints one line, or exits 1 when the server does not answer in two seconds.
Only the standard library: it runs anywhere, from a monitoring cron job too.
"""
import socket
import struct
import sys
import time

MAGIC = 0x424C4143
INFO_REQUEST, INFO = 20, 21
HEADER = struct.Struct("<IBBHI")  # magic, type, player_id, sequence, timestamp_ms
INFO_BODY = struct.Struct("<HBBB32s24s")  # version, players, max_players, flags, name, map


def query(host, port, timeout=2.0):
    request = HEADER.pack(MAGIC, INFO_REQUEST, 255, 1, 0) + bytes(64)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.settimeout(timeout)
        started = time.monotonic()
        sock.sendto(request, (host, port))
        while True:
            data, _ = sock.recvfrom(512)
            if len(data) < HEADER.size + INFO_BODY.size:
                continue
            magic, kind, *_ = HEADER.unpack_from(data)
            if magic != MAGIC or kind != INFO:
                continue
            version, players, capacity, flags, name, level = INFO_BODY.unpack_from(data, HEADER.size)
            return {
                "ping_ms": round((time.monotonic() - started) * 1000),
                "version": version,
                "players": players,
                "max_players": capacity,
                "dedicated": bool(flags & 1),
                "password": bool(flags & 2),
                "name": name.split(b"\0", 1)[0].decode("utf-8", "replace"),
                "map": level.split(b"\0", 1)[0].decode("utf-8", "replace"),
            }


def main(argv):
    if len(argv) != 2:
        print(__doc__.strip())
        return 2
    host, _, port = argv[1].partition(":")
    try:
        info = query(host, int(port or 1508))
    except (socket.timeout, OSError) as error:
        print(f"{argv[1]}: no answer ({error})")
        return 1
    extras = ", ".join(x for x in ("dedicated" if info["dedicated"] else "", "password" if info["password"] else "") if x)
    print(f'{info["name"]} | {info["map"]} | {info["players"]}/{info["max_players"]} players | '
          f'{info["ping_ms"]} ms | protocol {info["version"]}' + (f" | {extras}" if extras else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
