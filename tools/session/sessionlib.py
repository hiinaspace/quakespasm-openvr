"""Reading a playtest session folder (docs/telemetry.md): the MCAP files the engine wrote, also ones a
killed process left without their closing records.

A session folder is <gamedir>/sessions/<stamp>/ with server-<map>-<seed>.mcap per map,
client-<name>.mcap per client connection, <map>-<seed>-cave.glb / <map>-bsp.glb meshes and, with
tel_demo, client-<name>-NN.dem demos.
"""
from __future__ import annotations

import json
import struct
from dataclasses import dataclass, field
from pathlib import Path

from mcap.exceptions import McapError
from mcap.records import Channel, Footer, Message, Metadata, Schema
from mcap.stream_reader import StreamReader


@dataclass
class McapFile:
    path: Path
    kind: str  # "server" or "client"
    metadata: dict = field(default_factory=dict)
    topics: dict = field(default_factory=dict)  # topic -> [(log_time_ns, payload dict)]
    complete: bool = False  # the Footer was read (closed cleanly)
    error: str | None = None  # why reading stopped early
    bytes_read: int = 0

    @property
    def size(self) -> int:
        return self.path.stat().st_size

    def messages(self, topic: str):
        return self.topics.get(topic, [])

    def wall_span(self):
        times = [t for msgs in self.topics.values() for t, _ in msgs]
        return (min(times), max(times)) if times else (0, 0)


def read_mcap(path: Path) -> McapFile:
    """Every message of the file, in order. A file without DataEnd/Footer (the process was killed) is read up
    to its last whole record; `complete` says whether the end was reached cleanly."""
    path = Path(path)
    kind = "server" if path.name.startswith("server") else "client" if path.name.startswith("client") else "other"
    out = McapFile(path=path, kind=kind)
    channels: dict[int, str] = {}
    with open(path, "rb") as f:
        reader = StreamReader(f, skip_magic=False)
        try:
            for record in reader.records:
                if isinstance(record, Channel):
                    channels[record.id] = record.topic
                    out.topics.setdefault(record.topic, [])
                elif isinstance(record, Message):
                    topic = channels.get(record.channel_id)
                    if topic is None:
                        continue
                    try:
                        payload = json.loads(record.data)
                    except ValueError as exc:  # a message cut by the kill cannot be whole here (records are length-prefixed), but be safe
                        out.error = f"bad JSON in {topic}: {exc}"
                        continue
                    out.topics[topic].append((record.log_time, payload))
                elif isinstance(record, Metadata):
                    out.metadata[record.name] = dict(record.metadata)
                elif isinstance(record, Footer):
                    out.complete = True
                elif isinstance(record, Schema):
                    pass
        except (McapError, struct.error, EOFError, ValueError) as exc:
            out.error = f"{type(exc).__name__}: {exc}" or type(exc).__name__
        out.bytes_read = f.tell()
    return out


def session_files(folder: Path):
    folder = Path(folder)
    return sorted(folder.glob("server-*.mcap")), sorted(folder.glob("client-*.mcap"))


def mesh_for(server: McapFile) -> Path | None:
    """The level mesh written beside a server file: the cave for a drg* map, else the BSP faces."""
    start = next((p for _, p in server.messages("/server/events") if p.get("type") == "map_start"), {})
    exports = [p for _, p in server.messages("/server/events") if p.get("type") == "mesh_export" and p.get("file")]
    for e in exports:
        cand = server.path.parent / e["file"]
        if cand.exists() and "-end" not in e["file"] and "-now" not in e["file"]:
            return cand
    for e in exports:
        cand = server.path.parent / e["file"]
        if cand.exists():
            return cand
    return None


def read_glb(path: Path):
    """POSITION, NORMAL, COLOR_0 (uint8 RGBA) and indices of the engine's GLB (telemetry.c: one primitive)."""
    import numpy as np

    data = Path(path).read_bytes()
    magic, version, length = struct.unpack_from("<III", data, 0)
    if magic != 0x46546C67:
        raise ValueError("not a GLB")
    jlen, jtype = struct.unpack_from("<II", data, 12)
    gltf = json.loads(data[20 : 20 + jlen])
    boff = 20 + jlen
    blen, btype = struct.unpack_from("<II", data, boff)
    binary = data[boff + 8 : boff + 8 + blen]
    prim = gltf["meshes"][0]["primitives"][0]
    dtypes = {5126: np.float32, 5125: np.uint32, 5121: np.uint8}
    widths = {"VEC3": 3, "VEC4": 4, "SCALAR": 1}

    def accessor(i):
        a = gltf["accessors"][i]
        view = gltf["bufferViews"][a["bufferView"]]
        dt = dtypes[a["componentType"]]
        n = a["count"] * widths[a["type"]]
        arr = np.frombuffer(binary, dtype=dt, count=n, offset=view.get("byteOffset", 0))
        return arr.reshape(a["count"], widths[a["type"]]) if widths[a["type"]] > 1 else arr

    att = prim["attributes"]
    return accessor(att["POSITION"]), accessor(att["NORMAL"]), accessor(att["COLOR_0"]), accessor(prim["indices"]).reshape(-1, 3)


def expand_monsters(msgs):
    """/server/monsters messages carry only the monsters that changed (all of them when "full"); yields
    (log_time, t, {edict: state}) with every tracked monster's latest state at each tick."""
    state: dict[int, dict] = {}
    for log_time, p in msgs:
        if p.get("full"):
            listed = {m["e"] for m in p.get("m", [])}
            for e in list(state):
                if e not in listed:
                    del state[e]
        for e in p.get("gone", []):
            state.pop(e, None)
        for m in p.get("m", []):
            state[m["e"]] = m
        yield log_time, p.get("t", 0.0), state
