"""Cross-check both implementations and physical storage, independent of SDK playback."""
from pathlib import Path
import json
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from slambin import CH, CD, D, H, R, T, crc, seal, decode, encode12

cli = Path(sys.argv[1]).resolve()


def run(*args, code=0):
    p = subprocess.run([cli, *args], capture_output=True, timeout=30)
    assert p.returncode == code, (args, p.stdout[:300], p.stderr[:300])
    return json.loads(p.stderr if code else p.stdout)


def test(tmp):
    for name in ['reference', 'reference_archive', 'reference_compact', 'reference_clip']:
        old = Path('fixtures') / (name + '.sbin')
        info = run('inspect', old, '--chunks')
        assert info['format'] == 'slambin.v1.1' and info['chunks'] == []
        streams = decode(old.read_bytes())
        path = tmp / old.name
        receipt = run('convert', old, '--format', 'sbin', '--output', path,
                      '--chunk-ns', '500000000', '--chunk-bytes', '4096')
        assert receipt['input_format'] == 'slambin.v1.1' and receipt['format'] == 'slambin.v1.2'
        assert run('verify', path, '--full')['chunk_count'] == receipt['chunk_count']
        result = decode(path.read_bytes())
        assert result == streams, name
        python = tmp / ('python-' + old.name)
        python.write_bytes(encode12(streams, 500000000, 4096))
        assert run('verify', python, '--full')['format'] == 'slambin.v1.2'
        assert run('inspect', python, '--chunks')['chunks'] == run('inspect', path, '--chunks')['chunks']
    print('PASS legacy migration, source data, ordinals, timestamps and independent Python writer')

    path = tmp / 'trial.sbin'
    receipt = run('convert', 'fixtures/trial.bag', '--format', 'sbin', '--output', path,
                  '--preset', 'original', '--mapping', 'examples/mapping.yaml')
    assert receipt['written'] == '517'
    info = run('inspect', path, '--chunks')
    assert info['chunking'] == dict(span_ns='1000000000', max_bytes=str(64 << 20))
    assert len(info['chunks']) == 2
    b = path.read_bytes()
    streams = decode(b)
    off = D.unpack_from(b, H.size)[6]
    go = H.unpack_from(b)[8]
    table = off + CH.size
    data = table + CD.size * len(info['chunks'])
    order = sorted((t, name, ordinal, row[-1]) for name, _, _, rows in streams
                   for row in rows for ordinal, t in [row[:2]])
    assert len({r[1] for r in order[:10]}) > 1
    assert b[data:].startswith(b''.join(row[-1] for row in order))
    clip = tmp / 'clip.sbin'
    run('clip', path, '--relative-ns', '500000000', '1000000000', '--output', clip,
        '--chunk-ns', '1', '--chunk-bytes', '16')
    assert run('verify', clip, '--full')['chunk_count'] == 127
    assert [s[-1] for s in decode(clip.read_bytes())] == [s[-1] for s in decode(
        Path('fixtures/reference_clip.sbin').read_bytes())]
    print('PASS physical bytes match time order, byte limit and oversized single frames, exact clip')
    bad = tmp / 'bad.sbin'
    for option in ['--chunk-ns', '--chunk-bytes']:
        run('convert', path, '--format', 'sbin', option, '0', '--output', bad, code=2)
        assert not bad.exists()
    job = json.loads(Path('examples/export.json').read_bytes())
    job.update(source=str(Path('fixtures/trial_db3').resolve()), format='slambin.v1.1',
               mapping=str(Path('examples/mapping.yaml').resolve()), output='legacy-job.sbin',
               chunking=dict(span_ns='500000000', max_bytes='67108864'))
    spec = tmp / 'job.json'
    spec.write_text(json.dumps(job))
    result = run('convert', '--job', spec)
    assert result['chunk_count'] == 4 and result['requested_format'] == 'slambin.v1.1'
    assert result['format'] == 'slambin.v1.2'
    print('PASS legacy job migration and custom chunking')

    def reject(value):
        bad.write_bytes(value)
        run('verify', bad, '--full', code=7)
        try:
            decode(value)
        except ValueError:
            return
        raise AssertionError('independent reader accepted corruption')

    def u32(buf, pos, value):
        struct.pack_into('<I', buf, pos, value)

    def directory(buf):
        u32(buf, 56, crc(buf[64:64+128*5]))
        buf[:64] = seal(buf[:64])

    for pos in [off, off+40, table, data, go]:
        x = bytearray(b)
        x[pos] ^= 1
        reject(x)
    # Recompute enclosing checksums so validation must check the layout itself.
    for delta in [0, 8, 16, 24, 32, 40, 48, 52]:
        x = bytearray(b)
        x[table+delta] ^= 1
        u32(x, off+40, crc(x[table:data]))
        x[off:table] = seal(x[off:table])
        reject(x)
    x = bytearray(b)
    u32(x, go+12, 1)
    u32(x, len(x)-8, crc(x[go:-24]))
    x[-24:] = seal(x[-24:])
    reject(x)
    for col, width, checksum, delta in [(8, R.size, 112, 32), (9, T.size, 116, 12)]:
        x = bytearray(b)
        d = D.unpack_from(x, 64)
        pos = d[col]
        x[pos+delta] ^= 1
        u32(x, 64+checksum, crc(x[pos:pos+width*d[3]]))
        directory(x)
        reject(x)
    print('PASS chunk CRCs, coverage, time bounds, resealed source, local and global index corruption')


with tempfile.TemporaryDirectory() as folder:
    test(Path(folder))
