"""Generate and decode-check mSBC notifications and test frames with the pinned IDF."""
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]
SBC = Path(os.environ["IDF_PATH"]) / "components/bt/host/bluedroid/external/sbc"
OUT = ROOT / "generated"
SHIMS = {
    "common/bt_target.h": """#include <stdbool.h>
#define TRUE 1
#define FALSE 0
#define SBC_ENC_INCLUDED TRUE
#define SBC_DEC_INCLUDED TRUE
#define APPL_TRACE_EVENT(...)
""",
    "stack/bt_types.h": """#include <stdint.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
""",
    "osi/allocator.h": "#include <stdlib.h>\n#define osi_malloc malloc\n",
}


def generate():
    if not (OUT / "silence.h").exists():
        raise SystemExit("Run prepare.py first")
    for name, body in SHIMS.items():
        path = OUT / "host" / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(body)
    cmd = ["clang", "-std=c11", "-O2", "-fwrapv", "-I", OUT / "host", "-I", OUT,
           "-I", ROOT / "main", ROOT / "tests/vectors.c", ROOT / "main/relay.c"]
    for codec in ("encoder", "decoder"):
        cmd += ["-I", SBC / codec / "include", *sorted((SBC / codec / "srce").glob("*.c"))]
    exe = OUT / "vectors.exe"
    subprocess.run([*cmd, "-o", exe], check=True)
    subprocess.run([exe], check=True, cwd=OUT)


if __name__ == "__main__":
    generate()
