"""Create or retire Python Module directories under the App deployment lock."""

import errno
from pathlib import Path
import stat
import sys


def checked_directory(root, relative):
    parts = relative.split("/")
    if (parts[:2] != ["modules", "python"] or len(parts) < 3
            or any(part in ("", ".", "..") for part in parts)
            or any(char in relative for char in "\\:;|\r\n")):
        raise ValueError(f"Invalid managed deployment path: {relative}")

    path = root
    for part in parts:
        path = path / part
        try:
            info = path.lstat()
        except FileNotFoundError:
            continue
        if (stat.S_ISLNK(info.st_mode)
                or getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError(f"Refusing managed symlink/junction: {path}")
        if not stat.S_ISDIR(info.st_mode):
            raise NotADirectoryError(path)
    return path


def create_directories(root, paths):
    # Parent paths sort first. Only a successful mkdir gives us ownership.
    (root / "modules" / "python").mkdir(parents=True, exist_ok=True)
    created = []
    try:
        for relative in sorted(paths):
            path = checked_directory(root, relative)
            try:
                path.mkdir()
            except FileExistsError:
                continue
            created.append(relative)
    except OSError:
        remove_directories(root, created)
        raise
    for relative in created:
        print(relative)


def remove_directories(root, paths):
    # rmdir combines the emptiness check with removal. Never sweep a tree:
    # even a file added after the last check must survive.
    for relative in sorted(paths, reverse=True):
        path = checked_directory(root, relative)
        try:
            path.rmdir()
        except OSError as error:
            if error.errno not in (errno.ENOENT, errno.ENOTEMPTY, errno.EEXIST):
                raise


def main(root, operation):
    paths = []
    for line in sys.stdin:
        action, relative = line.rstrip("\n").split("|")
        checked_directory(root, relative)
        if action == operation:
            paths.append(relative)
        elif action != "check":
            raise ValueError(f"Unexpected directory operation: {action}")
    if operation == "create" and paths:
        create_directories(root, paths)
    elif operation == "remove":
        remove_directories(root, paths)


if __name__ == "__main__":
    main(Path(sys.argv[1]), sys.argv[2])
