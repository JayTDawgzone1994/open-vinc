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
PROBE = "names"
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


def check_path(path, *, before_generation=False):
    require(path.is_absolute() and ".." not in path.parts and path.parent != path,
            f"Expected an absolute path below a filesystem root: {path}")
    for parent in reversed(path.parents):
        # A generator expression can be part of a component. Only its parents
        # are known at configure time, and they retain ancestor mount semantics.
        if before_generation and "$<CONFIG>" in parent.name:
            return None
        info = inspect(parent, ancestor=True)
        require(not info or stat.S_ISDIR(info.st_mode), f"Not a directory: {parent}")
    if before_generation and "$<CONFIG>" in path.name:
        return None
    return inspect(path)


def preflight(app, plan, output):
    # No plan contents, locks or recovery here. Build and Install must inspect
    # the final paths again, even if every existing component is valid now.
    errors = []
    for label, path, expected, hint in (
        ("Build plan", plan, stat.S_ISREG, "Choose a new build directory."),
        ("App output", output, stat.S_ISDIR, "Choose an App output directory at a different location."),
    ):
        try:
            info = check_path(path, before_generation=True)
            require(not info or expected(info.st_mode), f"Unexpected file type: {path}")
        except (OSError, ValueError) as error:
            errors.append(f"{label}: {path}\n{error}\n{hint}")
    if errors:
        details = "\n".join(errors)
        raise ValueError(
            f"Cannot deploy App {app}.\n{details}\n"
            "If CMake rewrote a path through a link, upgrade CMake or choose a location without aliases.")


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
    # Unicode canonical caseless matching (D145). Never deploy this spelling.
    decomposed = unicodedata.normalize("NFD", name)
    return unicodedata.normalize("NFD", decomposed.casefold())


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
        self.register(name, directory)

    def register(self, name, directory=False):
        while name:
            folded = key(name)
            other = self.entries.get(folded)
            if other:
                require(other == (name, directory), f"Deployment paths collide: {name} and {other[0]}")
                break
            self.entries[folded] = (name, directory)
            name = name.rpartition("/")[0]
            directory = True

    def check_existing(self, root, *, required=False, enumerated=()):
        # Lookup may accept a spelling that enumeration never returns. Compare
        # strings, not Path equality or inode equality (hard links are distinct).
        listings = {}
        missing = set()
        for name, directory in sorted(self.entries.values()):
            if name in enumerated:
                continue
            path = root / name
            parent, _, leaf = name.rpartition("/")
            info = inspect(path)
            if info is None:
                require(not required, f"Missing Python Module source: {path}")
                missing.add(name)
                continue
            if parent not in listings:
                listings[parent] = set(os.listdir(path.parent))
            require(leaf in listings[parent],
                    f"Deployment paths collide: {name!r} is an alias in {path.parent}")
            require(stat.S_ISDIR(info.st_mode) == directory, f"Deployment path changed type: {path}")
        return missing


def check_sources(declaration):
    # Only read names. Configuration must not import the user's Module.
    root, *names = declaration.read_text(encoding="utf-8").split("\n")
    if names and not names[-1]:
        names.pop()
    require(Path(root).is_absolute() and names, "Invalid Python Module source list")
    paths = Paths(None)
    seen = set()
    for name in names:
        portable(name)
        require(name not in seen, f"Python Module paths collide: {name}")
        seen.add(name)
        paths.register(name)
    paths.check_existing(Path(root), required=True)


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
    # Compare at the shorter path's depth. resolve() can preserve an alias
    # even for existing directories, and the destination may not yet exist.
    left = a.resolve()
    right = b.resolve()
    depth = min(len(left.parts), len(right.parts))
    left = Path(*left.parts[:depth])
    right = Path(*right.parts[:depth])
    if key(str(left)) != key(str(right)):
        try:
            if not left.samefile(right):
                return
        except (FileNotFoundError, NotADirectoryError):
            return
    raise ValueError(f"Overlapping deployment paths: {a}, {b}")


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
        require(LOCK in os.listdir(root), f"Aliased deployment lock: {path}")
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


def check_root_names(root, exe):
    # Check spellings before trusting recovery markers or reading the tree.
    entries = set(os.listdir(root))
    for name in (exe, "runtime", *METADATA, WORK, PENDING, PENDING + ".tmp", CLEANUP):
        if name not in entries:
            require(not inspect(root / name), f"Aliased App path: {root / name}")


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


def probe_names(root, missing):
    # Hashed staging slots cannot reveal collisions between *new* siblings.
    # Only create empty entries in our journalled workspace, one parent at
    # a time. Verify actual targets again because directory policies can differ.
    groups = {}
    for name in sorted(missing):
        parent, _, leaf = name.rpartition("/")
        groups.setdefault(parent, []).append(leaf)

    probe = root / WORK / PROBE
    for parent, names in groups.items():
        if len(names) < 2:
            continue
        probe.mkdir()
        created = []
        try:
            for name in names:
                path = probe / name
                try:
                    path.touch(exist_ok=False)
                except FileExistsError as error:
                    other = next((p.name for p in created if p.samefile(path)), None)
                    raise ValueError(
                        f"Deployment paths collide in {root / parent}: {name!a} and {other!a}") from error
                created.append(path)
        finally:
            for path in created:
                path.unlink()
            probe.rmdir()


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
    workspace = root / WORK
    if inspect(workspace) and inspect(workspace / PROBE):
        # A retired file already missing before publication has no backup
        # slot. Only the intact old manifest can attest its preflight name.
        old = journal["before"].get(MANIFEST)
        if old and inspect(root / MANIFEST) and record(root / MANIFEST) == old:
            for name in read_record(root / MANIFEST)["files"]:
                paths.add(name)
    # Validate every parent before looking at a journal leaf. A stale record
    # cannot grant access to a sibling, a mount or an extension directory.
    missing = paths.check_existing(root)
    slots = {stage_path(root, role, name).name for role, group in (("b", "before"), ("n", "after"))
             for name in journal[group]}
    if inspect(workspace):
        for path in workspace.iterdir():
            if path.name == PROBE:
                # A killed preflight can leave only empty, declared probe files.
                names = {name.rpartition("/")[2] for name in missing}
                require(stat.S_ISDIR(inspect(path).st_mode), f"Invalid name probe: {path}")
                for child in path.iterdir():
                    require(child.name in names and regular(child).st_size == 0,
                            f"Unknown name probe: {child}")
                continue
            require(path.name in slots, f"Unknown recovery file: {path}")
            regular(path)
    return missing


def remove_checked_probe(root):
    probe = root / WORK / PROBE
    if inspect(probe):
        for child in probe.iterdir():
            child.unlink()
        probe.rmdir()


def clean(root, marker):
    if inspect(root / WORK):
        remove_checked_probe(root)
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
        (root / name).mkdir()


def restore(root, journal, missing):
    before = journal["before"]
    after = journal["after"]
    exe = journal["exe"]
    # Validate the entire rollback before removing even the first new file.
    # A retry can find some of the original files already restored.
    backups = {}
    replaced = set()
    added = []
    for name in before.keys() | after.keys():
        path = root / name
        backup = stage_path(root, "b", name)
        if inspect(backup):
            verify(backup, before[name])
            if inspect(path):
                verify(path, after[name])
                replaced.add(name)
            backups[name] = backup
        elif name in before:
            verify(path, before[name])
        elif inspect(path):
            verify(path, after[name])
            added.append(path)

    # A pending tree may have moved to a different volume. Two distinct backup
    # slots must never restore to the same absent file or parent directory.
    create = missing.intersection(journal["before_dirs"])
    remove_checked_probe(root)
    probe_names(root, create | (missing & backups.keys()))
    for path in added:
        path.unlink()
    change_dirs(root, journal["after_dirs"], create)
    # Only a replacement positively identified above may already exist.
    for name in sorted(backups, key=lambda name: name == exe):
        require(name in replaced or not inspect(root / name), f"Recovery paths collide at {root / name}")
        os.replace(backups[name], root / name)


def recover(root, owner, exe):
    check_root_names(root, exe)
    pending = root / PENDING
    committed = root / CLEANUP
    tmp = root / (PENDING + ".tmp")
    if inspect(tmp):
        check_journal(root, read_record(tmp), owner, exe)
        tmp.unlink()
    if inspect(pending):
        require(not inspect(committed), f"Conflicting recovery markers: {root}")
        journal = read_record(pending)
        missing = check_journal(root, journal, owner, exe)
        restore(root, journal, missing)
        clean(root, pending)
    if inspect(committed):
        check_journal(root, read_record(committed), owner, exe)
        verified_build(root, previous(root, owner, exe, committed=True), exe)
        clean(root, committed)


def switch(root, sources, metadata, journal, missing):
    exe = journal["exe"]
    before = journal["before"]
    after = journal["after"]
    (root / WORK).mkdir()
    probe_names(root, missing)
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
        require(not inspect(root / name), f"Deployment paths collide at {root / name}")
        os.replace(stage_path(root, "n", name), root / name)
    slot = "b" if before.get(exe) == after[exe] else "n"
    require(not inspect(root / exe), f"Deployment paths collide at {root / exe}")
    os.replace(stage_path(root, slot, exe), root / exe)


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
    # scan() already saw the exact names and types below runtime. The root
    # entries and names missing from enumeration still need lookup checks.
    enumerated = {name for name in before.keys() | old_dirs if "/" in name}
    missing = paths.check_existing(root, enumerated=enumerated)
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
        switch(root, sources, metadata, journal, missing)
        # Keep startup blocked and backups available through verification.
        verified_build(root, manifest, exe)
        os.replace(root / PENDING, root / CLEANUP)
    except Exception:
        recover(root, owner, exe)
        raise
    try:
        check_journal(root, journal, owner, exe)
        clean(root, root / CLEANUP)
    except OSError as error:
        raise OSError(f"App installed, cleanup pending at {root}. Retry deployment. {error}") from error


def verified_build(root, manifest, exe):
    check_root_names(root, exe)
    actual, directories, _ = inventory(root, exe, manifest)
    for name, expected in ((OWNER, manifest["owner"].encode()), (MANIFEST, encode(manifest))):
        require(actual.pop(name, None) and (root / name).read_bytes() == expected,
                f"Invalid App metadata: {root / name}. Rebuild the App.")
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
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--check-sources", type=Path)
    action.add_argument("--plan", type=Path)
    parser.add_argument("--output", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--install", type=Path)
    mode.add_argument("--preflight", metavar="APP")
    args = parser.parse_args()
    try:
        if args.check_sources:
            if args.output or args.install or args.preflight is not None:
                parser.error("--check-sources does not deploy files")
            check_sources(args.check_sources)
        else:
            if not args.output:
                parser.error("--plan requires --output")
            if args.preflight is not None:
                preflight(args.preflight, args.plan, args.output)
            else:
                deploy(args.plan, args.output, args.install)
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        if args.preflight is not None:
            sys.exit(str(error))
        sys.exit(f"App deployment failed: {error}")


if __name__ == "__main__":
    main()
