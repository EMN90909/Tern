"""Verify required source assets in either SDK-supported Nodule container."""
import hashlib
from pathlib import Path
import struct
import sys
import tarfile

archive = Path(sys.argv[1])
data = archive.read_bytes()
required = ["src/tern.noqeri","native/gateway.c","native/policy.zig","native/wasm/luma.zig",
            "native/dependencies.toml","tools/ssg.py","examples/routes.tern","styles/tern-motion.css"]
if data.startswith(b"NDL\x01"):
    _, _, _, mo, ml, table, count, payload, length = struct.unpack_from("<4sHH6I", data)
    assert mo == 72 and table == mo+ml and payload == table+56*count
    assert payload+length == len(data)
    contents = {}
    for i in range(count):
        offset = table+56*i
        po, pl, do, dl, _, _ = struct.unpack_from("<6I",data,offset)
        assert po+pl <= length and do+dl <= length
        name = data[payload+po:payload+po+pl].decode()
        body = data[payload+do:payload+do+dl]
        assert hashlib.sha256(body).digest() == data[offset+24:offset+56]
        contents[name] = body
else:
    with tarfile.open(archive,"r:gz") as tf:
        contents = {m.name.removeprefix("./"):tf.extractfile(m).read() for m in tf.getmembers() if m.isfile()}
for name in required:
    assert contents.get(name) == Path(name).read_bytes(), "missing or incorrect asset: "+name
assert not any(n.startswith("build/") or n.startswith(".git/") for n in contents)
print("verified Noqeri and native sources in Nodule:", len(data), "bytes")
