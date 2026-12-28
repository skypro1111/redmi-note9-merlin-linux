#!/usr/bin/env python3
"""Print kd_camera_hw pinctrl state -> pin node -> GPIO/mux from the decompiled stock DT."""
import re, sys
src = open(sys.argv[1]).read()
# phandle -> (node name, body)
nodes = {}
for m in re.finditer(r'\n\t\t(\S+) \{\n\t\t\tphandle = <(0x[0-9a-f]+)>;\n(.*?)\n\t\t\};', src, re.S):
    nodes[int(m.group(2), 16)] = (m.group(1), m.group(3))
kd = re.search(r'kd_camera_hw1@1a040000 \{(.*?)\n\t\};', src, re.S).group(1)
names = re.search(r'pinctrl-names = (.*?);', kd).group(1)
names = re.findall(r'"([^"]+)"', names)
for i, n in enumerate(names):
    ph = int(re.search(r'pinctrl-%d = <(0x[0-9a-f]+)>' % i, kd).group(1), 16)
    node, body = nodes.get(ph, ('?', ''))
    mux = re.search(r'pinmux = <(0x[0-9a-f]+)>', body)
    extra = ' '.join(re.findall(r'(output-high|output-low|drive-strength = <0x[0-9a-f]+>)', body))
    if mux:
        v = int(mux.group(1), 16)
        print(f'{n:24s} {node:40s} gpio{v >> 8:<3d} func{v & 0xff} {extra}')
    else:
        print(f'{n:24s} {node}')
