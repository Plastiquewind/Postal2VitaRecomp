"""Works with the Vita over Wi-Fi through the plugin vitacompanion (FTP on port 1337, commands on 1338).

usage: python tools/vita_remote.py [--ip ADDRESS] ACTION...
  cmd "press cross; wait 200ms; release cross"    any commands of the plugin
  log [FILE]          fetches the game's log (build/console/remote_log.txt)
  get REMOTE LOCAL    put LOCAL REMOTE    ls REMOTE       e.g. ux0:data/postal2
  shot FILE           the game's next picture
  update              puts build/vita/eboot.bin and build/ready/shaders.bin into the installed game, which must not run
The address is kept in build/vita_ip.txt.
"""
import ftplib
import io
import socket
import sys
import time
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
ADDRESS = ROOT / "build/vita_ip.txt"
TITLE = "PSTL00002"
PICTURE = "ux0:data/postal2/shots/now.bmp"


def command(ip, text, seconds=60):
    with socket.create_connection((ip, 1338), 8) as s:
        s.settimeout(seconds)
        s.sendall(text.encode() + b"\n")
        out = b""
        try:
            s.shutdown(socket.SHUT_WR)
            while part := s.recv(4096):
                out += part
        except (TimeoutError, OSError):
            pass
    return out.decode("utf-8", "replace").strip()


def connect(ip):
    for wait in (1, 2, 3, 0):                   # one client at a time: another of these tools may be busy
        try:
            f = ftplib.FTP()
            f.connect(ip, 1337, 15)
            f.login()
            f.voidcmd("TYPE I")
            return f
        except (EOFError, OSError):
            if not wait:
                raise
            time.sleep(wait)


def path(p):
    """ux0:data/x as the server wants it: /ux0:/data/x"""
    device, _, rest = p.partition(":")
    return f"/{device}:/{rest.lstrip('/')}"


def get(f, remote, local):
    Path(local).parent.mkdir(parents=True, exist_ok=True)
    with open(local, "wb") as out:
        f.retrbinary("RETR " + path(remote), out.write, 65536)
    return Path(local).stat().st_size


def listing(f, remote):
    rows = []
    f.cwd(path(remote))
    f.retrlines("LIST", rows.append)
    return rows


def main():
    words = sys.argv[1:]
    if words[:1] == ["--ip"]:
        ADDRESS.write_text(words[1])
        words = words[2:]
    if not words:
        sys.exit(__doc__)
    ip, action, rest = ADDRESS.read_text().strip(), words[0], words[1:]
    if action == "cmd":
        print(command(ip, rest[0]))
        return
    f = connect(ip)
    if action == "log":
        local = rest[0] if rest else ROOT / "build/console/remote_log.txt"
        print(get(f, "ux0:data/postal2/log.txt", local), "bytes in", local)
    elif action == "get":
        print(get(f, rest[0], rest[1]), "bytes")
    elif action == "put":
        with open(rest[0], "rb") as source:
            print(f.storbinary("STOR " + path(rest[1]), source, 65536))
    elif action == "ls":
        print("\n".join(listing(f, rest[0])))
    elif action == "shot":
        try:
            f.delete(path(PICTURE))
        except ftplib.error_perm:
            pass
        f.storbinary("STOR " + path("ux0:data/postal2/shot.txt"), io.BytesIO(b"1"))
        whole = 54 + 4 * 960 * 544
        for _ in range(60):
            time.sleep(1)
            try:
                if f.size(path(PICTURE)) == whole:
                    break
            except ftplib.error_perm:
                continue
        else:
            sys.exit("no picture came")
        raw = io.BytesIO()
        f.retrbinary("RETR " + path(PICTURE), raw.write, 65536)
        Image.open(raw).convert("RGB").save(rest[0])
    elif action == "update":
        for source in (ROOT / "build/vita/eboot.bin", ROOT / "build/ready/shaders.bin"):
            if not source.exists():
                continue
            began = time.time()
            there = path(f"ux0:app/{TITLE}/{source.name}")
            with open(source, "rb") as data:
                f.storbinary(f"STOR {there}", data, 65536)
            size = f.size(there)
            print(source.name, size, "bytes there,", source.stat().st_size, "here,", round(time.time() - began), "s")
            if size != source.stat().st_size:
                sys.exit("NOT the same size")
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
