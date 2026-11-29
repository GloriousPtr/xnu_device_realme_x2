#!/usr/bin/env python3
"""Prints, one per line, the preprocessor flags Meson used to compile Mesa's own NIR code (-D, -I, -isystem, -include).

The driver includes Mesa's headers, and their struct layouts depend on these macros (HAVE_FUNC_ATTRIBUTE_*, NDEBUG, ...):
objects compiled with a different set disagree with libnir about where fields are (a nir_instr 8 bytes larger crashed
nir_instr_insert). usage: mesa_cflags.py <meson build dir>"""
import json, os, shlex, sys

build = os.path.abspath(sys.argv[1])
entries = json.load(open(os.path.join(build, "compile_commands.json")))
want = "src/compiler/nir/nir.c"
entry = next((e for e in entries if e["file"].replace("\\", "/").endswith(want)), None)
if entry is None:
    sys.exit("mesa_cflags.py: no compile command for " + want)
cwd = os.path.join(build, entry.get("directory", ".")) if not os.path.isabs(entry.get("directory", ".")) else entry["directory"]
toks = shlex.split(entry["command"]) if "command" in entry else list(entry["arguments"])

def absdir(p):
    return p if os.path.isabs(p) else os.path.normpath(os.path.join(cwd, p))

out, i = [], 0
while i < len(toks):
    t = toks[i]
    if t.startswith("-D") and len(t) > 2:
        out.append(t)
    elif t == "-D" and i + 1 < len(toks):
        i += 1; out.append("-D" + toks[i])
    elif t.startswith("-I") and len(t) > 2:
        out.append("-I" + absdir(t[2:]))
    elif t == "-I" and i + 1 < len(toks):
        i += 1; out.append("-I" + absdir(toks[i]))
    elif t in ("-isystem", "-iquote") and i + 1 < len(toks):
        i += 1; out += [t, absdir(toks[i])]
    elif t == "-include" and i + 1 < len(toks):
        i += 1; out += [t, toks[i]]
    i += 1
print("\n".join(out))
