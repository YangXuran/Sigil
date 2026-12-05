#!/usr/bin/env python3
"""Merge public MIFARE Classic key lists without executing them against a card."""
from collections import Counter
from pathlib import Path
import argparse
import json
import re

ROOT = Path(__file__).resolve().parents[1]
KEY = re.compile(r"^[0-9A-Fa-f]{12}$")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=ROOT / "keys/mfc-merged.keys")
    parser.add_argument("--stats", type=Path, default=ROOT / "keys/mfc-merged.json")
    args = parser.parse_args()
    sources = [
        ROOT / "keys/mct-extended-std.keys",
        ROOT / "keys/chameleon-union-20250902.txt",
        ROOT / "keys/chameleon-20260316.txt",
        ROOT / "keys/chameleon-key.txt",
    ]
    ordered = ["FFFFFFFFFFFF"]
    seen = set(ordered)
    report = {"format": "sigil-mfc-key-merge-1", "priority": ["known working key", "MCT public keys", "Chameleon public lists"], "sources": []}
    for source in sources:
        counts = Counter()
        for raw in source.read_text(encoding="utf-8").splitlines():
            candidate = raw.strip()
            if not candidate:
                counts["empty"] += 1
            elif candidate.startswith(("#", ";")):
                counts["comments"] += 1
            elif KEY.fullmatch(candidate):
                counts["valid"] += 1
                candidate = candidate.upper()
                if candidate not in seen:
                    seen.add(candidate)
                    ordered.append(candidate)
            else:
                counts["invalid"] += 1
        report["sources"].append({"file": source.name, **counts, "lines": sum(counts.values())})
    args.output.write_text("\n".join(ordered) + "\n", encoding="ascii")
    report["unique_keys"] = len(ordered)
    args.stats.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
