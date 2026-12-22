#!/usr/bin/env python3
"""Token-sequence overlap between C sources and a Ghidra decompilation (copied-code screen).

Each file is reduced to a token stream with identifiers -> I, numbers -> N, strings -> S,
keywords and operators kept, so renaming or reformatting does not hide a copy. Every run of
K tokens is hashed; the report gives, per file, the share of its runs that also occur in the
whole decompilation and in the named functions. Compare with unrelated drivers as controls:
an independent file scores like they do. This only screens for copied text and token order;
structure copied through a rewrite needs a side-by-side read.

usage: simcheck.py [-k K] [--funcs FUN_a,FUN_b] decompiled.c file.c... [-- control.c...]
"""
import argparse, hashlib, re, sys

KW = set("""if else for while do return break continue switch case default goto sizeof struct
union enum typedef const static inline void char short int long float double signed unsigned
bool true false NULL""".split())
TOKEN = re.compile(r"[A-Za-z_]\w*|0[xX][0-9a-fA-F]+[uUlL]*|\d+\.?\d*(?:[eE][-+]?\d+)?[fFuUlL]*"
                   r"|\.\d+[fF]?|->|<<|>>|<=|>=|==|!=|&&|\|\||\+\+|--|[-+*/%=<>!&|^~?:;,.(){}\[\]]")


def tokens(code):
    code = re.sub(r"/\*.*?\*/", " ", code, flags=re.S)
    code = re.sub(r"//[^\n]*", " ", code)
    code = re.sub(r"^\s*#[^\n]*", " ", code, flags=re.M)
    code = re.sub(r'"(\\.|[^"\\])*"', " S ", code)
    code = re.sub(r"'(\\.|[^'\\])*'", " S ", code)
    out = []
    for t in TOKEN.findall(code):
        if t in KW:
            out.append(t)
        elif t[0].isalpha() or t[0] == "_":
            out.append("I")
        elif t[0].isdigit() or t[0] == ".":
            out.append("N")
        else:
            out.append(t)
    return out


def grams(toks, k):
    return {hashlib.blake2b(" ".join(toks[i:i + k]).encode(), digest_size=8).digest()
            for i in range(len(toks) - k + 1)}


def split_functions(text):
    """Ghidra export from DecompileAll.java: '// ==== NAME @ ADDR' before each function."""
    parts = re.split(r"^// ==== (\S+) @ [0-9a-fA-F]+\n", text, flags=re.M)
    return {parts[i]: parts[i + 1] for i in range(1, len(parts) - 1, 2)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-k", type=int, default=10)
    ap.add_argument("--funcs", default="")
    ap.add_argument("decompiled")
    ap.add_argument("files", nargs="+")
    argv = sys.argv[1:]
    controls = argv[argv.index("--") + 1:] if "--" in argv else []
    a = ap.parse_args(argv[:argv.index("--")] if "--" in argv else argv)
    files = a.files

    funcs = split_functions(open(a.decompiled, errors="replace").read())
    whole = set()
    for body in funcs.values():
        whole |= grams(tokens(body), a.k)
    named = set()
    for name in filter(None, a.funcs.split(",")):
        named |= grams(tokens(funcs[name]), a.k)

    print(f"k = {a.k}; {len(funcs)} decompiled functions")
    print(f"{'file':48s} {'runs':>6s} {'in all':>8s} {'in named':>9s}")
    for label, group in (("", files), ("control: ", controls)):
        for path in group:
            g = grams(tokens(open(path, errors="replace").read()), a.k)
            n = len(g) or 1
            name = label + path.rsplit("/", 2)[-1]
            print(f"{name:48s} {len(g):6d} {100 * len(g & whole) / n:7.1f}% {100 * len(g & named) / n:8.1f}%")


if __name__ == "__main__":
    main()
