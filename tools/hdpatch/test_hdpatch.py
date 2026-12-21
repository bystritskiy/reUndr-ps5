#!/usr/bin/env python3
"""hdpatch round trip without a disc: the disc lookup is replaced by a fixed source.
make -> apply gives the pack back byte for byte; another source (another disc) rebuilds nothing.
python3 tools/hdpatch/test_hdpatch.py"""
import argparse, hashlib, os, struct, sys, tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hdpatch  # noqa: E402

with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    pack, base, patch, out = t / 'pack', t / 'base', t / 'patch', t / 'out'
    pack.mkdir(); base.mkdir()
    names = [b'a' * 32 + b'.dxtc', b'b' * 32 + b'.rgba', b'a' * 32 + b'.dxtc', b'a' * 32 + b'.dxtc']
    row = lambda i, n: struct.pack('<9I48s', 0x0C, 4, 4, 8, i, 8, 8, 0, 0, n)
    manifest = lambda rows: struct.pack('<4sIII', b'NHDX', 1, len(rows), 84) + b''.join(rows)
    (pack / 'manifest.bin').write_bytes(manifest([row(i, n) for i, n in enumerate(names)]))
    (base / 'manifest.bin').write_bytes(manifest([row(1, b'c' * 32 + b'.rgba')]))   # the release's own art for record 1
    left = [names[0], names[2], names[3]]
    hd = os.urandom(5000)
    (pack / names[0].decode()).write_bytes(hd)
    (pack / names[1].decode()).write_bytes(b'an older copy of the release art')
    disc = {0: b'original', 1: b'another record of the same file'}   # of the records left; the third is not on the disc
    hdpatch.find_sources = lambda game, recs, only=None: disc
    ns = argparse.Namespace(game=t)
    hdpatch.make(argparse.Namespace(**vars(ns), base=base, pack=pack, out=patch))
    # index.bin as hd_textures.c reads it: the key in hand ^ wrap opens the file, from 1 disc / 0 cannot
    idx = (patch / 'index.bin').read_bytes()
    assert idx[:16] == struct.pack('<4sIII', b'NHDP', 1, len(left), 72) and len(idx) == 16 + 72 * len(left)
    rows = [struct.unpack_from('<32s32sII', idx, 16 + 72 * i) for i in range(len(left))]
    assert [r[3] for r in rows] == [1, 1, 0] and rows[0][0] == bytes(32)
    assert rows[0][1] == rows[1][1] == hashlib.sha256(hd).digest() and rows[0][2] == len(hd)
    enc = (patch / 'files' / names[0].decode()).read_bytes()
    k = hdpatch.xor(hdpatch.key(disc[1]), rows[1][0])
    assert hdpatch.xor(enc, hashlib.shake_256(k + names[0]).digest(len(enc))) == hd
    enc = (patch / 'files' / names[0].decode()).read_bytes()
    assert enc != hd and len(enc) == len(hd) and not (patch / 'files' / names[1].decode()).exists()
    hdpatch.apply(argparse.Namespace(**vars(ns), patch=patch, out=out))
    assert (out / names[0].decode()).read_bytes() == hd and not (out / names[1].decode()).exists()
    assert (out / 'manifest.bin').read_bytes() == manifest([row(0, names[0]), row(2, names[2]), row(3, names[3])])
    try:                                       # an existing pack is never written over
        hdpatch.apply(argparse.Namespace(**vars(ns), patch=patch, out=out))
        raise AssertionError('apply wrote over a pack')
    except SystemExit as e:
        assert 'already holds a pack' in str(e)
    disc[0] = b'0riginal'                      # another disc: one byte off
    try:
        hdpatch.apply(argparse.Namespace(**vars(ns), patch=patch, out=t / 'out2'))
        raise AssertionError('another disc rebuilt the pack')
    except SystemExit as e:
        assert '1 of 1 files could not be rebuilt' in str(e) and not (t / 'out2' / 'manifest.bin').exists()
    # a crafted patch cannot name a file outside --out, in patch.json or in the manifest
    disc[0] = b'original'
    meta, good = (patch / 'patch.json').read_text(), (patch / 'manifest.bin').read_bytes()
    evil = good.replace(names[0], b'../' + b'a' * 29 + b'.dxtc')
    for js, mf, why in ((meta.replace(names[0].decode(), '../evil.dxtc'), good, 'do not name the same files'),
                        (meta.replace(hdpatch.sha(good), hdpatch.sha(evil)), evil, 'bad file name')):
        (patch / 'patch.json').write_text(js); (patch / 'manifest.bin').write_bytes(mf)
        try:
            hdpatch.apply(argparse.Namespace(**vars(ns), patch=patch, out=t / 'out3'))
            raise AssertionError('a crafted patch was applied')
        except SystemExit as e:
            assert why in str(e), e
        assert not (t / 'evil.dxtc').exists() and not (t / 'out3').exists()
print('hdpatch: round trip byte for byte, release art left out; an existing pack is kept; another disc rebuilds nothing; '
      'paths in a patch refused')
