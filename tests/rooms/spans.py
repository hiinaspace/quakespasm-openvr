"""Compare empty space in BSP29/BSP2 world hulls and generated caves on a shared 64-unit grid.
Run with uv run --with scipy --with numpy python tests/rooms/spans.py PAK ... --maps NAME ...
For terrain, pass --probe /path/to/span_probe --seeds 18 32 63. Only aggregate measures leave the process.
"""
import argparse
import struct
import subprocess
from pathlib import Path

import numpy as np
from scipy.ndimage import distance_transform_edt

STEP = 64


def measure(name, air):
    # A disk must remain open on four horizontal slices 64 units apart.
    clear = air[:, :, :-3] & air[:, :, 1:-2] & air[:, :, 2:-1] & air[:, :, 3:]
    spans = []
    for layer in clear.transpose(2, 0, 1):
        if layer.any():
            distance = distance_transform_edt(np.pad(layer, 1))
            spans.append((distance.max() * 2 - 1) * STEP)
    sphere = (distance_transform_edt(np.pad(air, 1)).max() * 2 - 1) * STEP
    print(name, round(max(spans, default=0)), round(sphere), flush=True)


def sample(b):
    def lump(i):
        off, size = struct.unpack_from('<ii', b, 4 + i * 8)
        return memoryview(b)[off:off+size]

    assert b[:4] in (b'BSP2', b'\x1d\0\0\0')
    wide = b[:4] == b'BSP2'
    planes = np.frombuffer(lump(1), '<f4').reshape(-1, 5)
    stride = 44 if wide else 24
    nodes = np.ndarray(len(lump(5)) // stride, dtype='<i4', buffer=lump(5), strides=(stride,))
    children = np.ndarray((len(nodes), 2), dtype='<i4' if wide else '<i2', buffer=lump(5),
                          offset=4, strides=(stride, 4 if wide else 2))
    stride = 44 if wide else 28
    contents = np.ndarray(len(lump(10)) // stride, dtype='<i4', buffer=lump(10), strides=(stride,))
    bounds = struct.unpack_from('<6f', lump(14))
    root = struct.unpack_from('<i', lump(14), 36)[0]
    axes = [np.arange(lo + STEP/2, hi, STEP, dtype=np.float32) for lo, hi in zip(bounds[:3], bounds[3:])]
    shape = tuple(map(len, axes))
    if np.prod(shape) > 8000000:
        raise ValueError('map too large for this probe')
    points = np.stack(np.meshgrid(*axes, indexing='ij'), axis=-1).reshape(-1, 3)
    leaf = np.full(len(points), root, np.int32)
    for _ in range(256):
        i = np.flatnonzero(leaf >= 0)
        if not len(i):
            return (contents[-1-leaf] == -1).reshape(shape)
        p = planes[nodes[leaf[i]]]
        back = np.einsum('ij,ij->i', p[:, :3], points[i]) < p[:, 3]
        leaf[i] = children[leaf[i], back.astype(np.int32)]
    raise ValueError('unexpected BSP depth')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('packs', type=Path, nargs='*')
    parser.add_argument('--maps', nargs='+', default=[])
    parser.add_argument('--probe')
    parser.add_argument('--seeds', type=int, nargs='+', default=[18, 32, 63])
    args = parser.parse_args()
    print('map disk192 sphere')
    for path in args.packs:
        with path.open('rb') as f:
            magic, off, size = struct.unpack('<4sii', f.read(12))
            assert magic == b'PACK'
            f.seek(off)
            for raw, offset, n in struct.iter_unpack('<56sii', f.read(size)):
                name = raw.split(b'\0')[0].decode('ascii', errors='replace')
                if name in {f'maps/{m}.bsp' for m in args.maps}:
                    f.seek(offset)
                    measure(name, sample(f.read(n)))
    if args.probe:
        for seed in args.seeds:
            for mode in ['base', 'wide']:
                data = subprocess.check_output([args.probe, str(seed), mode])
                measure(f'{mode}-{seed}', np.frombuffer(data, dtype=np.uint8).reshape(80, 80, 40).astype(bool))


if __name__ == '__main__':
    main()
