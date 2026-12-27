# SPDX-License-Identifier: GPL-3.0-or-later
"""Build short English display labels from the project's existing ID lists."""
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/data"))
import gen_constants


def render():
    yield "#pragma once"
    for group in ("species", "zones", "abilities", "natures", "moves", "items"):
        labels = {}
        for symbol, code in gen_constants.load(group).items():
            if not 0 <= code <= 4095:
                raise ValueError(f"Unexpected {group} ID {code}")
            words = symbol.split("_")[1:]
            label = " ".join(w if w.startswith(("TM", "HM")) and w[2:].isdigit()
                             else w if w in {"HP", "PP", "X", "Y"} else w.title() for w in words)
            labels.setdefault(code, label.encode("ascii", "replace").decode("ascii"))
        yield f"static const char *note_{group}(unsigned id) {{"
        yield "    static const char *const labels[] = {"
        for code, label in sorted(labels.items()):
            yield f"        [{code}] = {json.dumps(label)},"
        yield "    };"
        yield '    return id < sizeof labels / sizeof labels[0] && labels[id] ? labels[id] : "?";'
        yield "}"


if __name__ == "__main__":
    dest = Path(sys.argv[1])
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_text("\n".join(render()) + "\n", encoding="ascii")
