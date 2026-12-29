#!/usr/bin/env python3
"""web/pb_installer.py PKG.fwsc VERSION OUT.html [en]: PocketBrut's installer, one file with the firmware in it (opens from the disk in Chrome or Edge)"""
import base64, json, re, sys
sys.path.insert(0, 'web')
from make_site import strip_module, product_of
raw = open(sys.argv[1], 'rb').read()
lib = strip_module(open('web/fm1pkg.js').read()) + '\n' + strip_module(open('web/fm1ota.js').read())
s = open('web/pb_installer.html').read()
s = s.replace('/*LIB*/', lib).replace('@@PKG@@', base64.b64encode(raw).decode()).replace('@@PRODUCT@@', product_of(raw)).replace('@@VER@@', sys.argv[2])
if sys.argv[4:] == ['en']:
    for a, b in json.load(open('web/pb_installer_en.json')):
        assert a in s, a
        s = s.replace(a, b)
open(sys.argv[3], 'w').write(s)
