"""Publish a stopped VINC App or install its sealed build. Python 3.11+, no SDK imports."""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import sys
import time
import unicodedata

OWNER = ".vinc-app-owner"
MANIFEST = ".vinc-owned-files"
PENDING = ".vinc-app-pending"
CLEANUP = ".vinc-app-cleanup"
LOCK = ".vinc-app-deploy.lock"
WORK = ".vinc-app-stage"
LOCK_SECONDS = 30
METADATA = (OWNER, MANIFEST)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def encode(value):
    return (json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(",", ":")) + "\n").encode()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def mounted_directories():
    # ismount cannot distinguish same-device bind mounts on Linux.
    if not sys.platform.startswith("linux"):
        return set()
    result = set()
    for line in Path("/proc/self/mountinfo").read_text(errors="surrogateescape").splitlines():
        name = re.sub(r"\\([0-7]{3})", lambda m: chr(int(m[1], 8)), line.split(" ")[4])
        result.add(name)
    return result


MOUNTS = mounted_directories()


def inspect(path, *, ancestor=False):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return None
    require(not stat.S_ISLNK(info.st_mode)
            and not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
            f"Refusing link or junction: {path}")
    require(stat.S_ISDIR(info.st_mode) or stat.S_ISREG(info.st_mode), f"Unexpected file type: {path}")
    if ancestor:
        return info
    require(str(path) not in MOUNTS, f"Refusing mount point: {path}")
    if sys.platform == "darwin" and stat.S_ISDIR(info.st_mode):
        require(not path.is_mount(), f"Refusing mount point: {path}")
    return info


def check_path(path):
    require(path.is_absolute() and ".." not in path.parts and path.parent != path,
            f"Expected an absolute path below a filesystem root: {path}")
    for parent in reversed(path.parents):
        info = inspect(parent, ancestor=True)
        require(not info or stat.S_ISDIR(info.st_mode), f"Not a directory: {parent}")
    return inspect(path)


def regular(path):
    info = inspect(path)
    require(info and stat.S_ISREG(info.st_mode), f"Expected regular file: {path}")
    return info


def read_record(path):
    regular(path)
    try:
        data = json.loads(path.read_bytes())
    except (ValueError, UnicodeError) as error:
        raise ValueError(f"Unreadable deployment record: {path}. Preserve it and rebuild in a clean directory.") from error
    require(isinstance(data, dict), f"Invalid deployment record: {path}")
    return data


def record(path):
    info = regular(path)
    with path.open("rb") as stream:
        sha = hashlib.file_digest(stream, "sha256").hexdigest()
    # Windows infers execute bits from the suffix, including for staging files.
    mode = 0 if os.name == "nt" else info.st_mode & 0o111
    return {"sha256": sha, "size": info.st_size, "mode": mode}


def portable(name):
    for part in name.split("/"):
        require(part and part[-1] not in ". " and not re.search(r'[\x00-\x1f<>:"\\|?*]', part)
                and not re.fullmatch(r"(con|prn|aux|nul|com[1-9]|lpt[1-9])(\..*)?", part, re.I),
                f"Invalid managed deployment path: {name}")


def key(name):
    return unicodedata.normalize("NFC", name).casefold()


def allowed(name, exe, directory=False):
    portable(name)
    require((name == exe and not directory) or name.startswith("runtime/")
            or (name == "runtime" and directory), f"Invalid managed deployment path: {name}")


class Paths:
    """Reject parent aliases and file/directory conflicts across old and new sets."""
    def __init__(self, exe):
        self.exe = exe
        self.entries = {}

    def add(self, name, directory=False):
        allowed(name, self.exe, directory)
        while name:
            entry = (name, directory)
            other = self.entries.setdefault(key(name), entry)
            require(other == entry, f"Deployment paths collide: {name} and {other[0]}")
            name = name.rpartition("/")[0]
            directory = True


def scan(root, directory, files, dirs, paths):
    info = inspect(root / directory)
    if not info:
        return
    require(stat.S_ISDIR(info.st_mode), f"Expected directory: {root / directory}")
    paths.add(directory, True)
    dirs.add(directory)
    for child in (root / directory).iterdir():
        name = child.relative_to(root).as_posix()
        if stat.S_ISDIR(inspect(child).st_mode):
            scan(root, name, files, dirs, paths)
        else:
            paths.add(name)
            files[name] = record(child)


def separate(a, b):
    # Resolve existing aliases (including Windows short names) for comparison
    # only. Operations use the original, independently link-checked paths.
    left = Path(key(str(a.resolve())))
    right = Path(key(str(b.resolve())))
    require(not left.is_relative_to(right) and not right.is_relative_to(left),
            f"Overlapping deployment paths: {a}, {b}")


def read_plan(plan):
    check_path(plan)
    raw = plan.read_bytes()
    header, *lines = raw.decode().splitlines()
    marker, app, identity, config, exe = header.split("\t")
    portable(exe)
    require(marker == "VINC-PLAN-2" and re.fullmatch(r"[A-Za-z_][A-Za-z0-9_-]*", app)
            and key(app) not in ("extensions", "vinc_data", "runtime")
            and re.fullmatch("[a-z0-9_-]{1,48}", identity) and config
            and exe == app + (".exe" if os.name == "nt" else ""), f"Invalid App plan: {plan}")
    return exe, {"version": 2, "owner": f"VINC-APP-2|{app}|{identity}\n",
                 "config": config, "plan": digest(raw)}, lines


def collect(lines, exe):
    sources = {}
    paths = Paths(exe)

    def add(dst, source, expected=None):
        paths.add(dst)
        require(dst not in sources, f"Deployment paths collide: {dst}")
        regular(source)
        if expected is not None:
            require(record(source)["sha256"] == expected, f"UI asset differs from inventory: {source}")
        sources[dst] = source

    def tree(dst, source, inventory=None):
        require(stat.S_ISDIR(inspect(source).st_mode), f"Expected source directory: {source}")
        for child in source.iterdir():
            child_name = f"{dst}/{child.name}"
            if stat.S_ISDIR(inspect(child).st_mode):
                tree(child_name, child, inventory)
            elif inventory is not None:
                require(child_name in inventory, f"Unlisted UI file: {child}")
                add(child_name, child, inventory.pop(child_name))
            else:
                add(child_name, child)

    for line in lines:
        kind, src, dst = line.split("\t")
        source = Path(src)
        require(check_path(source), f"Missing deployment source: {source}")
        if kind == "file":
            add(dst, source)
        elif kind == "tree":
            tree(dst, source)
        elif kind == "ui":
            index = source / "sdk-ui.sha256"
            regular(index)
            inventory = {}
            for row in index.read_text(encoding="utf-8").splitlines():
                sha, name = row.split(" ", 1)
                portable(name)
                require(name.startswith(("app/", "plugins/")), f"Invalid UI path: {name}")
                target = f"{dst}/{name}"
                require(target not in inventory, f"Duplicate UI file: {name}")
                inventory[target] = sha
            require(f"{dst}/app/index.html" in inventory, f"Missing UI entry: {index}")
            for directory in ("app", "plugins"):
                tree(f"{dst}/{directory}", source / directory, inventory)
            if inventory:
                raise ValueError(f"Missing UI file: {next(iter(inventory))}")
        else:
            raise ValueError(f"Unknown deployment input: {kind}")
    require(exe in sources, f"Missing executable: {exe}")
    return sources


@contextlib.contextmanager
def lock(root):
    check_path(root)
    root.mkdir(parents=True, exist_ok=True)
    path = root / LOCK
    if inspect(path):
        regular(path)
    with path.open("a+b") as handle:
        deadline = time.monotonic() + LOCK_SECONDS
        while True:
            try:
                if os.name == "nt":
                    import msvcrt
                    handle.seek(0)
                    msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError:
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"App deployment busy: {root}")
                time.sleep(0.05)
        yield


def previous(root, owner, exe, *, committed=False):
    # Nothing in an adjacent extension or data tree is a cleanup candidate.
    reserved = (exe, "runtime", LOCK, *METADATA)
    if committed:
        reserved += (WORK, CLEANUP)
    for item in root.iterdir():
        if key(item.name) in (key(exe), "runtime") or key(item.name).startswith(".vinc-"):
            require(item.name in reserved,
                    f"Unknown App layout or spelling: {item}. Use a clean directory.")
    if not inspect(root / OWNER):
        for name in (exe, "runtime", MANIFEST):
            require(not inspect(root / name), f"Unowned App content: {root / name}. Use a clean directory.")
        return {}
    regular(root / OWNER)
    require((root / OWNER).read_bytes() == owner.encode(), f"{root} belongs to another App")
    data = read_record(root / MANIFEST)
    require(data.get("version") == 2 and data.get("owner") == owner
            and isinstance(data.get("files"), dict) and exe in data["files"],
            f"Invalid App ownership: {root}. Use a clean directory.")
    return data


def inventory(root, exe, previous_data):
    paths = Paths(exe)
    for name in previous_data.get("files", {}):
        paths.add(name)
    files = {}
    dirs = set()
    scan(root, "runtime", files, dirs, paths)
    for name in (exe, *METADATA):
        if inspect(root / name):
            files[name] = record(root / name)
    return files, dirs, paths


def atomic(path, content):
    tmp = path.with_name(path.name + ".tmp")
    if inspect(tmp):
        regular(tmp)
        tmp.unlink()
    with tmp.open("xb") as stream:
        stream.write(content)
    os.replace(tmp, path)


def verify(path, expected):
    require(record(path) == expected, f"App file differs from the successful build: {path}. Rebuild the App.")


def stage_path(root, role, name):
    return root / WORK / (role + digest(name.encode()))


def check_journal(root, journal, owner, exe):
    require(journal["owner"] == owner and journal["exe"] == exe, f"Unrelated recovery at {root}")
    # An update never replaces the identity. Only a first installation can
    # have a pending journal without an owner file, including during rollback.
    require(OWNER not in journal["before"], f"Invalid recovery identity: {root}")
    if inspect(root / OWNER) or OWNER not in journal["after"]:
        regular(root / OWNER)
        require((root / OWNER).read_bytes() == owner.encode(), f"{root} belongs to another App")
    paths = Paths(exe)
    for label in ("before", "after"):
        for name in journal[label]:
            if name not in METADATA:
                paths.add(name)
        for name in journal[label + "_dirs"]:
            paths.add(name, True)
    # Validate every parent before looking at a journal leaf. A stale record
    # cannot grant access to a sibling, a mount or an extension directory.
    for name, directory in sorted(paths.entries.values()):
        info = inspect(root / name)
        require(not info or stat.S_ISDIR(info.st_mode) == directory, f"Recovery path changed: {root / name}")
    slots = {stage_path(root, role, name) for role, group in (("b", "before"), ("n", "after"))
             for name in journal[group]}
    if inspect(root / WORK):
        for path in (root / WORK).iterdir():
            require(path in slots, f"Unknown recovery file: {path}")
            regular(path)


def clean(root, marker):
    if inspect(root / WORK):
        for path in (root / WORK).iterdir():
            regular(path)
            path.unlink()
        (root / WORK).rmdir()
    marker.unlink()


def change_dirs(root, remove, create):
    for name in sorted(remove, reverse=True):
        if inspect(root / name):
            (root / name).rmdir()
    for name in sorted(create):
        (root / name).mkdir(exist_ok=True)


def restore(root, journal):
    before = journal["before"]
    after = journal["after"]
    exe = journal["exe"]
    # Validate the entire rollback before removing even the first new file.
    # A retry can find some of the original files already restored.
    backups = {}
    added = []
    for name in before.keys() | after.keys():
        path = root / name
        backup = stage_path(root, "b", name)
        if inspect(backup):
            verify(backup, before[name])
            if inspect(path):
                verify(path, after[name])
            backups[name] = backup
        elif name in before:
            verify(path, before[name])
        elif inspect(path):
            verify(path, after[name])
            added.append(path)

    for path in added:
        path.unlink()
    change_dirs(root, journal["after_dirs"], journal["before_dirs"])
    entry = backups.pop(exe, None)
    for name, backup in backups.items():
        os.replace(backup, root / name)
    if entry:
        os.replace(entry, root / exe)


def recover(root, owner, exe):
    pending = root / PENDING
    committed = root / CLEANUP
    tmp = root / (PENDING + ".tmp")
    if inspect(tmp):
        check_journal(root, read_record(tmp), owner, exe)
        tmp.unlink()
    if inspect(pending):
        require(not inspect(committed), f"Conflicting recovery markers: {root}")
        journal = read_record(pending)
        check_journal(root, journal, owner, exe)
        restore(root, journal)
        clean(root, pending)
    if inspect(committed):
        check_journal(root, read_record(committed), owner, exe)
        verified_build(root, previous(root, owner, exe, committed=True), exe)
        clean(root, committed)


def switch(root, sources, metadata, journal):
    exe = journal["exe"]
    before = journal["before"]
    after = journal["after"]
    (root / WORK).mkdir()
    for name, expected in after.items():
        if before.get(name) == expected:
            continue
        staged = stage_path(root, "n", name)
        if name in metadata:
            staged.write_bytes(metadata[name])
        else:
            shutil.copyfile(sources[name], staged)
            if os.name != "nt":
                # Preserve the destination umask for read/write permissions.
                staged.chmod((staged.stat().st_mode & 0o666) | expected["mode"])
        verify(staged, expected)

    # Withdraw the entry first. Even an unchanged entry stays unavailable
    # throughout the switch. Its old bytes are simply renamed back last.
    if exe in before:
        os.replace(root / exe, stage_path(root, "b", exe))
    for name in before.keys() - {exe}:
        os.replace(root / name, stage_path(root, "b", name))
    change_dirs(root, journal["before_dirs"], journal["after_dirs"])
    for name in after.keys() - {exe}:
        os.replace(stage_path(root, "n", name), root / name)
    slot = "b" if before.get(exe) == after[exe] else "n"
    os.replace(stage_path(root, slot, exe), root / exe)
    os.replace(root / PENDING, root / CLEANUP)


def parent_directories(files):
    directories = set()
    for name in files:
        while "/" in name:
            name = name.rpartition("/")[0]
            directories.add(name)
    return directories


def publish(root, exe, manifest, sources):
    owner = manifest["owner"]
    old = previous(root, owner, exe)
    before, old_dirs, paths = inventory(root, exe, old)
    after = manifest["files"].copy()
    for name in after:
        paths.add(name)
    new_dirs = parent_directories(after)
    metadata = {OWNER: owner.encode(), MANIFEST: encode(manifest)}
    for name, data in metadata.items():
        after[name] = {"sha256": digest(data), "mode": 0, "size": len(data)}
    changed = {name for name in before.keys() | after.keys() if before.get(name) != after.get(name)}
    if not changed and old_dirs == new_dirs:
        return
    changed.add(exe)
    journal = {"owner": owner, "exe": exe,
               "before": {k: before[k] for k in changed & before.keys()},
               "after": {k: after[k] for k in changed & after.keys()},
               "before_dirs": sorted(old_dirs - new_dirs), "after_dirs": sorted(new_dirs - old_dirs)}
    atomic(root / PENDING, encode(journal))
    try:
        switch(root, sources, metadata, journal)
    except Exception:
        recover(root, owner, exe)
        raise
    try:
        check_journal(root, journal, owner, exe)
        clean(root, root / CLEANUP)
    except OSError as error:
        raise OSError(f"App installed, cleanup pending at {root}. Retry deployment. {error}") from error


def verified_build(root, manifest, exe):
    actual, directories, _ = inventory(root, exe, manifest)
    for name in METADATA:
        actual.pop(name, None)
    for name, expected in manifest["files"].items():
        require(actual.pop(name, None) == expected,
                f"App file differs from the successful build: {root / name}. Rebuild the App.")
    if actual:
        raise ValueError(f"Unexpected App file: {root / next(iter(actual))}. Rebuild the App.")
    unexpected = directories - parent_directories(manifest["files"])
    if unexpected:
        raise ValueError(f"Unexpected App directory: {root / next(iter(unexpected))}. Rebuild the App.")


def check_destination(root):
    check_path(root)
    # Never create an App below another installation. Otherwise that parent
    # could legitimately retire this entire runtime during its own update.
    for parent in (root, *root.parents):
        for marker in (".vinc-sdk-install.json", ".vinc-sdk-export.lock", "lib/cmake/vinc/profile.txt"):
            if (parent / marker).exists():
                raise ValueError(f"App cannot be deployed inside an SDK: {parent}")
        if parent != root and any((parent / name).exists() for name in (OWNER, PENDING, CLEANUP)):
            raise ValueError(f"App cannot be deployed inside another App: {parent}")


def deploy(plan, output, install=None):
    exe, identity, lines = read_plan(plan)
    receipt = plan.with_suffix(".receipt")
    owner = identity["owner"]
    roots = [output]
    if install:
        separate(output, install)
        require(check_path(output), f"No successful build at {output}. Rebuild the App.")
        roots.append(install)
    # Installing under a tree input would make the next build package the
    # installed App and its live data. Source paths need not still exist.
    for line in lines:
        _, source, _ = line.split("\t")
        separate(install or output, Path(source))
    for root in roots:
        separate(root, plan)
        check_destination(root)
    with contextlib.ExitStack() as stack:
        for root in sorted(roots, key=lambda p: key(str(p))):
            stack.enter_context(lock(root))
            recover(root, owner, exe)
        if install:
            manifest = previous(output, owner, exe)
            require(manifest and all(manifest[k] == v for k, v in identity.items()),
                    f"Missing or outdated App build at {output}. Rebuild the App.")
            regular(receipt)
            require(receipt.read_text("ascii") == digest(encode(manifest))
                    and (output / MANIFEST).read_bytes() == encode(manifest),
                    f"Invalid build receipt for {output}. Rebuild the App.")
            verified_build(output, manifest, exe)
            sources = {name: output / name for name in manifest["files"]}
            publish(install, exe, manifest, sources)
        else:
            sources = collect(lines, exe)
            manifest = dict(identity, files={name: record(src) for name, src in sources.items()})
            publish(output, exe, manifest, sources)
            stamp = digest(encode(manifest)).encode()
            if not inspect(receipt) or receipt.read_bytes() != stamp:
                atomic(receipt, stamp)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plan", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--install", type=Path)
    args = parser.parse_args()
    try:
        deploy(args.plan, args.output, args.install)
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        sys.exit(f"App deployment failed: {error}")


if __name__ == "__main__":
    main()
