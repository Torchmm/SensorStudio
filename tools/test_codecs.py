"""Tests for our own trusted synthetic records. Run after installing requirements."""
import io, random, unittest
from pathlib import Path
import imagecodecs as ic
from slambin import decode,encode
from compact import rearrange,validate
from PIL import Image
import numpy as np

files=Path(__file__).resolve().parents[1]/'fixtures'
class RoundTrip(unittest.TestCase):
    def test_known_pattern(self):
        fmt=dict(width=3,height=2,point_step=2,row_step=8)
        self.assertEqual(rearrange(b'abcdef12ghijkl34',fmt),b'acebdf12gikhjl34')
        rng=random.Random(801)
        for width in (0,1,3,19,257):
            for step in (1,14,19,24,32):
                for pad in (0,1,8):
                    stride=width*step+pad
                    b=rng.randbytes(3*stride)
                    a=dict(width=width,height=3,point_step=step,row_step=stride)
                    self.assertEqual(b,rearrange(rearrange(b,a),a,True))
    def test_pixels_and_bytes(self):
        b=(files/'tunnel_demo.jpg').read_bytes()
        self.assertEqual(ic.jpegxl_decode_jpeg((files/'jxl/d0.jxl').read_bytes()),b)
        a=np.asarray(Image.open(io.BytesIO(b)))
        for d in [1,2,3]:
            img=ic.jpegxl_decode((files/f'jxl/d{d}.jxl').read_bytes())
            self.assertEqual(img.shape,a.shape)
    def test_flags(self):
        src=decode((files/'reference.sbin').read_bytes())
        for flag in (16,32,64,128):
            r=src[3][-1][0]
            src[3][-1][0]=(*r[:4],flag|7,r[5],r[6])
            with self.assertRaises(ValueError):decode(encode(src))
    def test_copy_slice(self):
        for stem in ['archive','compact']:
            original=decode((files/'reference.sbin').read_bytes())
            compressed=decode((files/f'reference_{stem}.sbin').read_bytes())
            def clip(streams):
                return [(name,k,m,[row for row in rows if 1700000000500000001<=row[1]<1700000001000000001])
                        for name,k,m,rows in streams]
            part=clip(compressed)
            rebuilt=validate(clip(original),io.BytesIO(encode(part)))
            self.assertEqual(rebuilt,part)
            self.assertEqual(sum(len(r) for n,k,m,r in rebuilt),127)
if __name__=='__main__':unittest.main()
