"""Fetches vw's sources for packaging/vw/build.sh, verified before use.

  fetch.py lock FLAKE_LOCK INPUT        prints "REV YYYYMMDD" of a github input
  fetch.py flake FLAKE_LOCK INPUT DEST  unpacks that input, checked against its narHash
  fetch.py url URL SHA256 DEST          unpacks a tarball, checked against its sha256
"""

import base64
import datetime
import hashlib
import io
import json
import os
import stat
import struct
import sys
import tarfile
import urllib.request


def locked(lock_path, name):
    with open(lock_path, encoding="utf-8") as lock:
        node = json.load(lock)["nodes"][name]["locked"]
    if node.get("type") != "github":
        sys.exit(f"fetch.py: input {name} is not a github input")
    return node


def download(url):
    request = urllib.request.Request(url, headers={"User-Agent": "zwwm-packaging"})
    with urllib.request.urlopen(request, timeout=120) as response:
        return response.read()


def unpack(data, dest):
    """Extracts a tarball whose entries share one top directory into dest."""
    os.makedirs(dest, exist_ok=True)
    with tarfile.open(fileobj=io.BytesIO(data)) as archive:
        members = archive.getmembers()
        top = members[0].name.split("/")[0]
        for member in members:
            parts = member.name.split("/")
            if parts[0] != top:
                sys.exit(f"fetch.py: unexpected entry {member.name}")
            member.name = "/".join(parts[1:])
        members = [member for member in members if member.name]
        if hasattr(tarfile, "data_filter"):
            archive.extractall(dest, members=members, filter="data")
        else:
            archive.extractall(dest, members=members)


def nar_string(data):
    return struct.pack("<Q", len(data)) + data + b"\0" * (-len(data) % 8)


def nar_node(path, out):
    """Nix's archive format, which narHash is the sha256 of."""
    info = os.lstat(path)
    out.update(nar_string(b"("))
    out.update(nar_string(b"type"))
    if stat.S_ISLNK(info.st_mode):
        out.update(nar_string(b"symlink"))
        out.update(nar_string(b"target"))
        out.update(nar_string(os.fsencode(os.readlink(path))))
    elif stat.S_ISDIR(info.st_mode):
        out.update(nar_string(b"directory"))
        for name in sorted(os.listdir(os.fsencode(path))):
            out.update(nar_string(b"entry"))
            out.update(nar_string(b"("))
            out.update(nar_string(b"name"))
            out.update(nar_string(name))
            out.update(nar_string(b"node"))
            nar_node(os.path.join(os.fsencode(path), name), out)
            out.update(nar_string(b")"))
    else:
        out.update(nar_string(b"regular"))
        if info.st_mode & stat.S_IXUSR:
            out.update(nar_string(b"executable"))
            out.update(nar_string(b""))
        out.update(nar_string(b"contents"))
        with open(path, "rb") as file:
            contents = file.read()
        out.update(nar_string(contents))
    out.update(nar_string(b")"))


def nar_hash(path):
    digest = hashlib.sha256()
    digest.update(nar_string(b"nix-archive-1"))
    nar_node(path, digest)
    return "sha256-" + base64.b64encode(digest.digest()).decode()


def main(argv):
    if len(argv) == 3 and argv[0] == "lock":
        node = locked(argv[1], argv[2])
        day = datetime.datetime.fromtimestamp(node["lastModified"], datetime.timezone.utc)
        print(node["rev"], day.strftime("%Y%m%d"))
    elif len(argv) == 4 and argv[0] == "flake":
        node = locked(argv[1], argv[2])
        url = f"https://github.com/{node['owner']}/{node['repo']}/archive/{node['rev']}.tar.gz"
        unpack(download(url), argv[3])
        actual = nar_hash(argv[3])
        if actual != node["narHash"]:
            sys.exit(f"fetch.py: {url} has narHash {actual}, flake.lock pins {node['narHash']}")
    elif len(argv) == 4 and argv[0] == "url":
        data = download(argv[1])
        actual = hashlib.sha256(data).hexdigest()
        if actual != argv[2]:
            sys.exit(f"fetch.py: {argv[1]} has sha256 {actual}, expected {argv[2]}")
        unpack(data, argv[3])
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
