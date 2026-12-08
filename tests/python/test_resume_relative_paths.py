#!/usr/bin/env python3
"""A dump written outside the current directory resumes.

Resume resolves the input paths a dump stores against the dump's own
directory.  Inputs given as relative paths used to be stored as typed, that
is relative to the current directory, so a dump written to another directory
pointed at files that were not there.  Now every stored path is relative to
the dump's directory, and the dump resumes from any current directory.
"""
from __future__ import annotations

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from test_support import locate_test_binary

TESTS = Path(__file__).resolve().parents[1]


def run(executable, options, cwd):
    return subprocess.run([executable, *options, "--no-bmp", "--no-status"],
                          capture_output=True, text=True, timeout=30, cwd=str(cwd))


def strings(node):
    if isinstance(node, str):
        yield node
    elif isinstance(node, dict):
        for value in node.values():
            yield from strings(value)
    elif isinstance(node, list):
        for value in node:
            yield from strings(value)


def main() -> int:
    executable = str(locate_test_binary().resolve())
    if "--inspeccy" in sys.argv:
        executable = str(Path(sys.argv[sys.argv.index("--inspeccy") + 1]).resolve())
    with tempfile.TemporaryDirectory(prefix="inspeccy_resume_relative_") as directory:
        work = Path(directory)
        project = work / "project"
        dumps = work / "elsewhere" / "dumps"
        other = work / "other"
        for folder in (project / "data", dumps, other):
            folder.mkdir(parents=True)
        shutil.copy(TESTS / "data/nex/trace_workload.nex", project / "data" / "program.nex")
        (project / "keys.txt").write_text("10 tap SPACE\n")

        made = run(executable, ["--machine", "next50", "--nex", "data/program.nex",
                                "--input", "keys.txt", "--until-frame", "30",
                                "--dump-out", str(dumps / "a.json")], project)
        if made.returncode not in (0, 2):
            print("FAIL: the first run: " + made.stdout + made.stderr, file=sys.stderr)
            return 1
        stored = set(strings(json.loads((dumps / "a.json").read_text())))
        for expected in ("../../project/data/program.nex", "../../project/keys.txt"):
            if expected not in stored:
                print(f"FAIL: the dump does not store {expected}", file=sys.stderr)
                return 1
        print("PASS: relative inputs are stored relative to the dump's directory")

        for name, cwd in (("the original", project), ("another", other)):
            resumed = run(executable, ["--resume", str(dumps / "a.json"), "--until-frame", "10",
                                       "--dump-out", str(dumps / "b.json")], cwd)
            if resumed.returncode not in (0, 2) or not (dumps / "b.json").is_file():
                print(f"FAIL: resume from {name} directory: " + resumed.stdout + resumed.stderr,
                      file=sys.stderr)
                return 1
            (dumps / "b.json").unlink()
        print("PASS: the dump resumes from the original directory and from another")

        # A dump in the current directory keeps the short form it always had.
        run(executable, ["--machine", "next50", "--nex", "data/program.nex",
                         "--until-frame", "5", "--dump-out", "local.json"], project)
        if "data/program.nex" not in set(strings(json.loads((project / "local.json").read_text()))):
            print("FAIL: a dump in the current directory changed its stored path", file=sys.stderr)
            return 1
        print("PASS: a dump in the current directory stores the path as before")
    return 0


if __name__ == "__main__":
    sys.exit(main())
