"""Pass Ninja's UTF-8 response files to MSVC LINK without modifying the build graph."""

import codecs
import os
from pathlib import Path, PureWindowsPath
import subprocess
import sys
import tempfile


def link(command: list[str], responses: set[str]) -> int:
    # A configuration-specific launcher can expand to an empty executable.
    # Empty arguments after the executable belong to the user's command.
    while command and not command[0]:
        command = command[1:]
    if not command:
        raise OSError("Missing linker command")

    # A user launcher, if present, precedes LINK. Its own @arguments and
    # other linkers (including lld-link) must keep their original encoding.
    for index, arg in enumerate(command):
        if PureWindowsPath(arg).name.lower() == "link.exe":
            break
    else:
        return subprocess.call(command)

    for pos in range(index + 1, len(command)):
        arg = command[pos]
        if not arg.startswith("@"):
            continue
        name = arg[1:].replace("\\", "/")
        if name not in responses:
            continue

        # Ninja emits a single target response per link. Leave any explicit
        # @files from the parent project alone, including missing ones.
        source = Path(name)
        data = source.read_bytes()
        if data.isascii() or data.startswith(
            (codecs.BOM_UTF8, codecs.BOM_UTF16_LE, codecs.BOM_UTF16_BE)
        ):
            break

        # Only the marker changes. In particular keep quoting, line endings
        # and object order intact. LINK resolves paths against the build cwd.
        data.decode("utf-8", errors="strict")
        with tempfile.TemporaryDirectory(dir=source.parent, prefix="vl-") as directory:
            marked = Path(directory) / "link.rsp"
            marked.write_bytes(codecs.BOM_UTF8 + data)
            forwarded = command.copy()
            forwarded[pos] = "@" + os.path.relpath(marked)
            return subprocess.call(forwarded)

    return subprocess.call(command)


def main() -> int:
    boundary = sys.argv.index("--")
    try:
        return link(sys.argv[boundary + 1:], set(sys.argv[1:boundary]))
    except (OSError, UnicodeError) as error:
        print(f"VINC MSVC link failed for {sys.argv[1]}: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
