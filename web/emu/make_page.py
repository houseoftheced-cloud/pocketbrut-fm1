#!/usr/bin/env python3
"""web/emu/make_page.py SHOTS_DIR OUT.html: the simulator as one file (build/emu/x0x.wasm and four pictures inline)"""
import base64, io, json, sys
from PIL import Image
def img(p):
    b = io.BytesIO(); Image.open(p).convert('RGB').quantize(64).save(b, 'PNG'); return 'data:image/png;base64,' + base64.b64encode(b.getvalue()).decode()
s = open('web/emu/page.html').read()
s = s.replace('@@WASM@@', base64.b64encode(open('build/emu/x0x.wasm', 'rb').read()).decode())
s = s.replace('@@IMGS@@', json.dumps([img(f'{sys.argv[1]}/L{i}c.png') for i in range(4)]))
open(sys.argv[2], 'w').write(s)
