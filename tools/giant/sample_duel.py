"""Extract upper body joint directions from Explosive LLC's MIT sample."""

import sys, struct, json
from pathlib import Path
import numpy as np
from build_glacier_titan import quat_matrix


def sample(raw, clip):
    size = struct.unpack_from("<I", raw, 12)[0]
    obj = json.loads(raw[20 : 20 + size])
    nodes = obj["nodes"]
    parents = {c: i for i, n in enumerate(nodes) for c in n.get("children", [])}
    anim = next(a for a in obj["animations"] if a["name"] == clip)

    def values(i):
        a = obj["accessors"][i]
        v = obj["bufferViews"][a["bufferView"]]
        assert a["componentType"] == 5126 and "byteStride" not in v
        return np.frombuffer(
            raw,
            dtype="<f4",
            count=a["count"] * {"SCALAR": 1, "VEC3": 3, "VEC4": 4}[a["type"]],
            offset=size + 28 + v.get("byteOffset", 0) + a.get("byteOffset", 0),
        ).reshape(a["count"], -1)

    tracks = {}
    for ch in anim["channels"]:
        s = anim["samplers"][ch["sampler"]]
        tracks[ch["target"]["node"], ch["target"]["path"]] = (
            values(s["input"]).ravel(),
            values(s["output"]),
        )
    for t in np.linspace(0, max(ts[-1] for ts, _ in tracks.values()), 21):
        world = {}

        def visit(i):
            if i not in world:

                def get(key, default):
                    if (i, key) not in tracks:
                        return nodes[i].get(key, default)
                    ts, vs = tracks[i, key]
                    return vs[max(0, ts.searchsorted(t, side="right") - 1)]

                m = np.eye(4)
                m[:3, :3] = quat_matrix(get("rotation", [0, 0, 0, 1])) @ np.diag(
                    get("scale", [1] * 3)
                )
                m[:3, 3] = get("translation", [0] * 3)
                world[i] = visit(parents[i]) @ m if i in parents else m
            return world[i]

        p = {n["name"][2:]: visit(i)[:3, 3] for i, n in enumerate(nodes)}

        def unit(v):
            return v / np.linalg.norm(v)

        left = unit(p["L_Thigh"] - p["R_Thigh"])
        up = np.array([0, 1, 0])
        forward = unit(np.cross(up, left))
        if forward.dot(p["L_Toe0"] - p["L_Foot"]) < 0:
            forward = -forward
        # glTF +X forward, +Y up. Align lateral sign to the target rig.
        basis = np.array([forward, up, left])
        arms = [
            unit(basis @ (p[s + b] - p[s + a])).round(4).tolist()
            for s in ("L_", "R_")
            for a, b in [("UpperArm", "Forearm"), ("Forearm", "Hand")]
        ]
        yield arms


if __name__ == "__main__":
    raw = Path(sys.argv[1]).read_bytes()
    result = {}
    for clip, groups in [
        ("UnarmedAttackR2", {"charge": [2, 5, 8], "strike": [10, 12, 16]}),
        ("UnarmedAttackR1", {"rise": [2, 5, 8, 9, 10, 14]}),
        ("UnarmedAttackR3", {"sweep": [2, 5, 7, 9, 12, 16]}),
        ("UnarmedGetHitF1", {"recoil": [6, 12, 18]}),
    ]:
        frames = list(sample(raw, clip))
        for key, ids in groups.items():
            result[key] = [frames[i] for i in ids]
    Path(__file__).with_name("duel_motion.json").write_text(json.dumps(result) + "\n")
