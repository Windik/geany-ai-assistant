#!/usr/bin/env python3
"""Generate resources.h from html_bundle files."""
import os, sys

def gen_var(name, data):
    out = f"static const unsigned char _{name}_data[] = {{\n  "
    cols = 0
    for b in data:
        out += f"0x{b:02x}, "
        cols += 1
        if cols >= 16:
            out += "\n  "
            cols = 0
    out += "\n};\n"
    out += f"static const guint {name}_len = {len(data)};\n\n"
    return out

with open("html_bundle/highlight.min.js", "rb") as f:
    js = f.read()
with open("html_bundle/atom-one-dark.min.css", "rb") as f:
    css = f.read()

h = "#ifndef RESOURCES_H\n#define RESOURCES_H\n\n"
h += gen_var("highlight_js", js)
h += gen_var("highlight_css", css)
h += "#endif\n"

with open("resources.h", "w") as f:
    f.write(h)
print(f"Generated resources.h: {len(js)}+{len(css)} bytes embedded")