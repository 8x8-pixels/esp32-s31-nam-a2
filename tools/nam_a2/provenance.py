

import hashlib
import os
import subprocess
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))

def sha256_prefix(path, digits=16):

    if not os.path.isfile(path):
        return "missing"
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()[:digits]

def _git(*args):
    try:
        out = subprocess.run(("git",) + args, capture_output=True, text=True,
                             cwd=_HERE)
        return out.stdout.strip() or "unknown"
    except Exception:
        return "unknown"

def _dirty():
    try:
        out = subprocess.run(("git", "status", "--porcelain"),
                             capture_output=True, text=True, cwd=_HERE)
    except Exception:
        return False
    return bool(out.stdout.strip())

def stamp(model_path=None, extra_files=()):
    import numpy as np

    print("# provenance")
    print("#   commit      : %s%s" % (
        _git("rev-parse", "--short", "HEAD"),
        " (dirty)" if _dirty() else ""))
    print("#   command     : %s"
          % " ".join([os.path.basename(sys.argv[0])] + sys.argv[1:]))
    print("#   python      : %s" % sys.version.split()[0])
    print("#   numpy       : %s" % np.__version__)
    if model_path:
        print("#   model       : %s sha256:%s"
              % (os.path.basename(model_path), sha256_prefix(model_path)))
    for path in extra_files:
        print("#   file        : %-24s sha256:%s"
              % (os.path.basename(path), sha256_prefix(path)))
    print()
