"""Editable glTF preview from the same rigid castings used for the IDPO bake."""

import json, struct
import numpy as np
from rigid_titan import fit


def quaternion(r):
    # Stable even for the half turns of the saw.
    a = np.array(
        [
            [r[0, 0], r[1, 0], r[2, 0], r[2, 1] - r[1, 2]],
            [r[0, 1], r[1, 1], r[2, 1], r[0, 2] - r[2, 0]],
            [r[0, 2], r[1, 2], r[2, 2], r[1, 0] - r[0, 1]],
            [0, 0, 0, np.trace(r)],
        ]
    )
    a = a + a.T - np.eye(4) * np.trace(r)
    q = np.linalg.eigh(a)[1][:, -1]
    from build_glacier_titan import quat_matrix

    assert np.allclose(quat_matrix(q), r)
    return q


def export(path, poses, faces, uv, parts, clips):
    doc = dict(
        asset=dict(version="2.0"),
        scene=0,
        scenes=[dict(nodes=list(range(len(parts))))],
        nodes=[],
        meshes=[],
        animations=[],
        accessors=[],
        bufferViews=[],
        images=[],
        textures=[],
        materials=[
            dict(
                pbrMetallicRoughness=dict(
                    baseColorTexture=dict(index=0),
                    metallicFactor=0.17,
                    roughnessFactor=0.64,
                ),
                emissiveTexture=dict(index=1),
                emissiveFactor=[1, 1, 1],
            )
        ],
    )
    blob = bytearray()

    def view(data):
        while len(blob) % 4:
            blob.append(0)
        idx = len(doc["bufferViews"])
        doc["bufferViews"].append(
            dict(buffer=0, byteOffset=len(blob), byteLength=len(data))
        )
        blob.extend(data)
        return idx

    def accessor(values, width=1, index=False):
        a = np.asarray(values, dtype="<u2" if index else "<f4").reshape(-1, width)
        idx = len(doc["accessors"])
        doc["accessors"].append(
            dict(
                bufferView=view(a.tobytes()),
                componentType=5123 if index else 5126,
                type=["", "SCALAR", "VEC2", "VEC3", "VEC4"][width],
                count=len(a),
                min=a.min(0).tolist(),
                max=a.max(0).tolist(),
            )
        )
        return idx

    for i, suffix in enumerate(["_0.png", "_0_glow.png"]):
        doc["images"].append(
            dict(
                bufferView=view(path.with_suffix(".mdl" + suffix).read_bytes()),
                mimeType="image/png",
            )
        )
        doc["textures"].append(dict(source=i))
    for name, (frames, dt) in clips.items():
        doc["animations"].append(dict(name=name, channels=[], samplers=[]))
    xyz = np.array([p[:, [0, 2, 1]] * [1, 1, -1] / 32 for _, p in poses])
    xyz[:, :, 1] -= xyz[0, :, 1].min()
    ends = [*list(parts.values())[1:], xyz.shape[1]]
    for j, ((name, start), end) in enumerate(zip(parts.items(), ends)):
        target = xyz[:, start:end]
        center = target.mean(1)
        local = target[0] - center[0]
        rot = np.stack([fit(local, p) for p in target])
        err = np.linalg.norm(local @ rot + center[:, None, :] - target, axis=2).max()
        if err > 0.001:
            raise ValueError(f"{name} is not rigid ({err}m)")
        q = np.array([quaternion(r.T) for r in rot])
        tri = faces[(faces[:, 0] >= start) & (faces[:, 0] < end)] - start
        assert tri.min() >= 0 and tri.max() < len(local)
        attrs = dict(POSITION=accessor(local, 3), TEXCOORD_0=accessor(uv[start:end], 2))
        doc["meshes"].append(
            dict(
                name=name,
                primitives=[
                    dict(
                        attributes=attrs, indices=accessor(tri, index=True), material=0
                    )
                ],
            )
        )
        doc["nodes"].append(dict(name=name, mesh=j, translation=center[0].tolist()))
        for anim, (frames, dt) in zip(doc["animations"], clips.values()):
            t = accessor(np.arange(len(frames)) * dt)
            for key, data in [("translation", center[frames]), ("rotation", q[frames])]:
                if key == "rotation":
                    for i in range(1, len(data)):
                        if data[i - 1] @ data[i] < 0:
                            data[i] *= -1
                anim["channels"].append(
                    dict(sampler=len(anim["samplers"]), target=dict(node=j, path=key))
                )
                anim["samplers"].append(
                    dict(input=t, output=accessor(data, data.shape[1]))
                )
    while len(blob) % 4:
        blob.append(0)
    doc["buffers"] = [dict(byteLength=len(blob))]
    raw = json.dumps(doc).encode()
    raw += b" " * (-len(raw) % 4)
    path.write_bytes(
        struct.pack(
            "<4sIII4s", b"glTF", 2, 28 + len(raw) + len(blob), len(raw), b"JSON"
        )
        + raw
        + struct.pack("<I4s", len(blob), b"BIN\0")
        + blob
    )
