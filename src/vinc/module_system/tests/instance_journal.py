"""Exercise Instance admission with separate processes and a disposable state root."""

import argparse
from contextlib import contextmanager
import os
from pathlib import Path
from statistics import median
import subprocess
import tempfile
import time

WORKER_TIMEOUT = 12
GATE_POLL_SECONDS = 0.005
HISTORY_COUNTS = (0, 3613, 65537)
SAMPLES = 5
STATE_DIR = "open-vinc-state" if os.name == "nt" else ".open-vinc-state"


def require(condition, message):
    if not condition:
        raise AssertionError(message)


class Fixture:
    def __init__(self, worker, directory):
        self.worker = worker
        self.directory = directory
        self.root = directory / STATE_DIR
        (directory / "journal.fixture").touch()
        self.env = dict(os.environ, HOME=str(directory), TEMP=str(directory), TMP=str(directory))

    def launch(self, app, phase="none", reserve=False):
        action = "reserve" if reserve else "empty"
        return subprocess.Popen(
            [self.worker, app, phase, action],
            cwd=self.directory,
            env=self.env,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
        )

    def finish(self, process):
        try:
            output, _ = process.communicate(timeout=WORKER_TIMEOUT)
        except subprocess.TimeoutExpired:
            process.kill()
            output, _ = process.communicate(timeout=WORKER_TIMEOUT)
            raise AssertionError(f"timeout pid={process.pid} {output}") from None

        print(f"app={process.args[1]} pid={process.pid} exit={process.returncode} {output.strip()}", flush=True)
        return process.returncode, output

    def run(self, app, reserve=False):
        return self.finish(self.launch(app, reserve=reserve))

    @contextmanager
    def paused(self, app, phase, reserve=False):
        marker = self.directory / "paused"
        resume = self.directory / "resume"
        process = self.launch(app, phase, reserve)
        try:
            deadline = time.monotonic() + WORKER_TIMEOUT
            while not marker.exists():
                if process.poll() is not None:
                    self.finish(process)
                    raise AssertionError(f"{phase} not reached")
                require(time.monotonic() < deadline, f"timeout waiting for {phase}")
                time.sleep(GATE_POLL_SECONDS)
            yield process
        finally:
            if process.poll() is None:
                process.kill()
            if process.stdout and not process.stdout.closed:
                self.finish(process)
            if marker.exists():
                marker.rmdir()
            resume.unlink(missing_ok=True)

    def release(self, process):
        (self.directory / "resume").touch()
        return self.finish(process)


def measure(fixture):
    # Model retired, empty prefix directories. Only Instance::create is timed.
    epochs = fixture.root / "epochs"
    samples = []
    for count in HISTORY_COUNTS:
        # A successful sample retains one additional prefix. Top up each new cohort.
        existing = sum(1 for _ in epochs.iterdir()) if count else 0
        for index in range(existing, count):
            (epochs / f"{index:012x}").mkdir()
        costs = []
        for sample in range(SAMPLES):
            code, output = fixture.run(f"bench-{count}-{sample}")
            if code:
                break
            costs.append(int(output.splitlines()[0].split()[1]))
        print(f"history={count} successful_us={costs} median_us={median(costs) if costs else 'n/a'}",
              flush=True)
        samples.append(len(costs))
    require(all(size == SAMPLES for size in samples), "admission rejected with retained history")


def one_epoch(fixture, app):
    journals = fixture.root / "journals" / f"app-{app}"
    entries = list(journals.iterdir())
    require(len(entries) == 1, f"{app} expected one current journal, got {entries}")
    return entries[0]


def admission_crash(fixture, phase):
    # Stop before any OS resource can exist. A partial admission burns the
    # prefix forever, even if the creator never published an App journal.
    with fixture.paused("alpha", phase) as creator:
        prefixes = list((fixture.root / "epochs").iterdir())
        require(len(prefixes) == 1, "expected one prefix before interruption")
        prefix = prefixes[0]
        marker = prefix / "app-alpha"
        journal = fixture.root / "journals" / "app-alpha" / prefix.name
        marked = phase != "prefix-reserved"
        require(marker.is_dir() == marked, f"wrong marker state at {phase}")
        require(journal.is_dir() == (phase == "admitted"), f"wrong journal state at {phase}")
        if journal.is_dir():
            require(not any(journal.iterdir()), "admission already reserved a resource")
        require(creator.poll() is None, "creator exited before interruption")
        creator.kill()
        fixture.finish(creator)

    require(fixture.run("alpha")[0] == 0, f"restart failed after {phase}")
    fresh = one_epoch(fixture, "alpha")
    require(fresh.name != prefix.name and prefix.is_dir(), "abandoned prefix removed or reused")
    require(marker.is_dir() == marked, "recovery changed prior ownership")
    require(not journal.exists(), "retired journal still exists")


def recovery(fixture):
    with fixture.paused("alpha", "admitted", reserve=True) as holder:
        code, output = fixture.run("alpha")
        require(code == 1 and "rejected same-name" in output.splitlines(), "same-name lock was not enforced")
        require(fixture.run("beta", reserve=True)[0] == 0, "unrelated admission failed")
        require(holder.poll() is None, "lock holder exited before simulated crash")
        holder.kill()
        fixture.finish(holder)

    journal = one_epoch(fixture, "alpha")
    marker = fixture.root / "epochs" / journal.name / "app-alpha"
    records = list(journal.iterdir())
    require(len(records) == 2 and marker.is_dir(), "missing crash reservations or owner")
    other = list(one_epoch(fixture, "beta").iterdir())
    require(len(other) == 2, "missing beta reservations")

    unexpected = journal / "unexpected"
    unexpected.touch()
    reject_invalid(fixture)
    require(unexpected.exists() and all(p.exists() for p in records), "partial invalid cleanup")
    unexpected.unlink()

    with fixture.paused("alpha", "record-retired") as cleaner:
        require(sum(p.exists() for p in records) == 1, "wrong interruption point")
        require(cleaner.poll() is None, "cleanup exited before simulated crash")
        cleaner.kill()
        fixture.finish(cleaner)

    require(fixture.run("alpha")[0] == 0, "retry failed")
    require(one_epoch(fixture, "alpha") != journal, "reused old epoch")
    require(not journal.exists() and marker.is_dir(), "retry left journal or removed permanent owner")
    require(all(p.exists() for p in other), "cleanup touched beta")
    require(fixture.run("beta")[0] == 0, "beta retry failed")
    require(not any(p.exists() for p in other), "beta reservations not retired")


def reject_invalid(fixture):
    code, output = fixture.run("alpha")
    require(code == 1 and "rejected invalid-journal" in output.splitlines(),
            "bad journal accepted or misclassified")


def overlap(fixture, phase):
    # Run the peer both while retirement is paused and while the other App
    # holds its live journal. No owner file exists to gate in the new layout.
    require(fixture.run("alpha", reserve=True)[0] == 0, "failed to seed alpha")
    require(fixture.run("beta", reserve=True)[0] == 0, "failed to seed beta")
    previous = one_epoch(fixture, "alpha")
    with fixture.paused("alpha", phase) as active:
        require(fixture.run("beta", reserve=True)[0] == 0, "peer blocked or failed")
        require(active.poll() is None, "peer waited for alpha to exit")
        if phase == "record-retired":
            require(len(list(previous.iterdir())) == 1, "peer changed alpha's interrupted cleanup")
        else:
            require(not previous.exists(), "old journal survived admission")
        require(fixture.release(active)[0] == 0, "alpha failed after beta recovered")
    require(len(list(one_epoch(fixture, "beta").iterdir())) == 2, "alpha changed beta's records")


def launch_group(fixture, apps, reserve):
    # Start the whole group before waiting. Reap even the later workers if
    # an earlier admission fails or the group can only be partially spawned.
    workers = []
    try:
        for app in apps:
            workers.append(fixture.launch(app, reserve=reserve))
        for process in workers:
            require(fixture.finish(process)[0] == 0, f"{process.args[1]} admission failed")
    finally:
        for process in workers:
            if process.poll() is None:
                process.kill()
            if not process.stdout.closed:
                fixture.finish(process)


def stress(fixture):
    peer_count = 8
    generations_with_records = 4
    peers = [f"peer-{index}" for index in range(peer_count)]
    require(fixture.run("alpha", reserve=True)[0] == 0, "failed to seed interrupted recovery")
    old = one_epoch(fixture, "alpha")
    history = {old.name: "alpha"}
    previous = {}

    with fixture.paused("alpha", "record-retired") as cleaner:
        pending = list(old.iterdir())
        require(len(pending) == 1, "wrong cleanup boundary")
        for generation in range(generations_with_records + 1):
            # The final group recovers the last outstanding reservations.
            reserve = generation < generations_with_records
            launch_group(fixture, peers, reserve)
            require(cleaner.poll() is None, "recovery gate expired during parallel admission")
            require(list(old.iterdir()) == pending, "another App changed the interrupted journal")
            for app in peers:
                current = one_epoch(fixture, app)
                if app in previous:
                    require(not previous[app].exists(), f"{app} left its old journal behind")
                require(current.name not in history, f"reused prefix {current}")
                history[current.name] = app
                previous[app] = current
                records = list(current.iterdir())
                expected = ["n", "r"] if reserve else []
                require(sorted(item.name[0] for item in records) == expected, f"bad records in {current}")
                require(all(item.name[1:].startswith(current.name) for item in records), "foreign record")

        code, output = fixture.run("alpha")
        require(code == 1 and "rejected same-name" in output.splitlines(), "same-name admission")
        require(fixture.release(cleaner)[0] == 0, "interrupted recovery failed")

    fresh = one_epoch(fixture, "alpha")
    require(not old.exists() and fresh.name not in history, "alpha did not change generation")
    history[fresh.name] = "alpha"
    for app, journal in {**previous, "alpha": fresh}.items():
        require(one_epoch(fixture, app) == journal and not any(journal.iterdir()), f"bad final state {app}")
    prefixes = fixture.root / "epochs"
    require({path.name for path in prefixes.iterdir()} == set(history), "unexpected prefix history")
    for epoch, app in history.items():
        marker = prefixes / epoch / f"app-{app}"
        require(list(marker.parent.iterdir()) == [marker] and not any(marker.iterdir()), f"bad owner {epoch}")


def cold_start(fixture):
    with fixture.paused("alpha", "root-ready") as creator:
        if os.name != "nt":
            mode = fixture.root.stat().st_mode & 0o777
            require(mode == 0o700, f"unsafe initial permissions {mode:o}")
        peer_code, _ = fixture.run("beta")
        require(creator.poll() is None, "first creator stopped before beta was admitted")
        creator_code, _ = fixture.release(creator)
    require(peer_code == creator_code == 0, "concurrent first admission failed")


def corrupt_owner(fixture):
    require(fixture.run("alpha", reserve=True)[0] == 0, "seed alpha failed")
    journal = one_epoch(fixture, "alpha")
    prefix = fixture.root / "epochs" / journal.name
    marker = prefix / "app-alpha"
    records = list(journal.iterdir())
    marker.rmdir()
    reject_invalid(fixture)
    foreign = prefix / "app-beta"
    foreign.mkdir()
    reject_invalid(fixture)
    marker.mkdir()
    reject_invalid(fixture)
    foreign.rmdir()
    (marker / "unexpected").touch()
    reject_invalid(fixture)
    (marker / "unexpected").unlink()
    # A duplicate journal cannot grant alpha ownership of beta's reserved names.
    require(fixture.run("beta", reserve=True)[0] == 0, "beta blocked by foreign history")
    beta = one_epoch(fixture, "beta")
    foreign_journal = journal.parent / beta.name
    foreign_journal.mkdir()
    for entry in beta.iterdir():
        (foreign_journal / entry.name).mkdir()
    # Keep the valid alpha epoch out of this single-epoch rejection check.
    saved = fixture.directory / "saved"
    journal.rename(saved)
    reject_invalid(fixture)
    require(len(list(foreign_journal.iterdir())) == 2, "wrong-owner journal changed")
    require(len(list(beta.iterdir())) == 2, "foreign recovery touched beta")
    saved.rename(journal)
    require(all(p.exists() for p in records), "corrupt owner allowed partial cleanup")


def make_link(link, target):
    if os.name == "nt":
        import _winapi
        _winapi.CreateJunction(str(target), str(link))
    else:
        link.symlink_to(target, target_is_directory=True)


def unsafe_link(fixture, kind):
    require(fixture.run("alpha", reserve=True)[0] == 0, "seed alpha failed")
    journal = one_epoch(fixture, "alpha")
    prefix = fixture.root / "epochs" / journal.name
    record = next(journal.iterdir())
    leaf = {"prefix": prefix, "marker": prefix / "app-alpha", "journal": journal, "record": record}[kind]
    target = fixture.directory / "outside"
    leaf.rename(target)
    make_link(leaf, target)
    reject_invalid(fixture)
    require(target.is_dir() and leaf.is_dir(), f"changed {kind} link or target")
    require(fixture.run("beta")[0] == 0, f"{kind} prevented unrelated admission")


def unsafe_root(fixture):
    # Pre-existing permissions must never be broadened or silently repaired.
    fixture.root.mkdir()
    if os.name != "nt":
        fixture.root.chmod(0o755)
    code, output = fixture.run("alpha")
    require(code == 1 and "rejected unsafe-root" in output.splitlines(), "unsafe root accepted")
    require(not any(fixture.root.iterdir()), "created descendants in unsafe root")
    if os.name != "nt":
        require(fixture.root.stat().st_mode & 0o777 == 0o755, "unsafe root modified")


def linked_app_root(fixture):
    require(fixture.run("alpha", reserve=True)[0] == 0, "seed alpha failed")
    app = one_epoch(fixture, "alpha").parent
    target = fixture.directory / "outside"
    app.rename(target)
    make_link(app, target)
    code, output = fixture.run("alpha")
    require(code == 1 and "rejected unsafe-root" in output.splitlines(), "linked App root accepted")
    require(len(list(target.glob("*/*"))) == 2, "linked App records changed")
    require(fixture.run("beta")[0] == 0, "unrelated App tried to use linked root")


def retired_layout(fixture):
    old = fixture.directory / f"{STATE_DIR}-v1"
    owner = old / "epochs" / "123456789abc" / "owner"
    owner.parent.mkdir(parents=True, mode=0o700)
    owner.write_bytes(b"alpha\n")
    require(fixture.run("alpha")[0] == 0, "old state blocked new admission")
    require(fixture.run("alpha")[0] == 0, "restart failed")
    require(owner.read_bytes() == b"alpha\n", "old state was migrated or removed")
    require(not (one_epoch(fixture, "alpha") / "owner").exists(), "legacy owner file in new journal")


def foreign_damage(fixture):
    require(fixture.run("alpha", reserve=True)[0] == 0, "seed alpha failed")
    journal = one_epoch(fixture, "alpha")
    bad = journal / "unknown"
    bad.touch()
    require(fixture.run("beta")[0] == 0, "damaged alpha journal blocked beta")
    reject_invalid(fixture)
    require(bad.exists(), "removed unexpected entry")
    # Device basenames must be safe because every App component is prefixed.
    require(fixture.run("con")[0] == 0, "reserved basename not escaped")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("worker", type=Path)
    parser.add_argument("suite", choices=("recovery", "admission_crash", "races", "integrity", "history", "stress"))
    parser.add_argument("--repeat", type=int, default=1)
    args = parser.parse_args()
    if args.repeat < 1:
        parser.error("--repeat must be positive")

    cases = {"recovery": recovery, "history": measure, "stress": stress}
    if args.suite == "races":
        selected = {
            "during-recovery": lambda fixture: overlap(fixture, "record-retired"),
            "after-admission": lambda fixture: overlap(fixture, "admitted"),
            "cold-start": cold_start,
        }
    elif args.suite == "admission_crash":
        selected = {}
        for phase in ("prefix-reserved", "owner-marked", "admitted"):
            selected[phase] = lambda fixture, phase=phase: admission_crash(fixture, phase)
    elif args.suite == "integrity":
        selected = {
            "ownership": corrupt_owner,
            "unsafe-root": unsafe_root,
            "foreign-damage": foreign_damage,
            "linked-app-root": linked_app_root,
            "retired-layout": retired_layout,
        }
        for kind in ("prefix", "marker", "journal", "record"):
            selected[f"link-{kind}"] = lambda fixture, kind=kind: unsafe_link(fixture, kind)
    else:
        selected = {args.suite: cases[args.suite]}

    failures = 0
    for attempt in range(args.repeat):
        for name, case in selected.items():
            with tempfile.TemporaryDirectory(prefix="vinc-journal-") as directory:
                print(f"case={name} attempt={attempt + 1} directory={directory}", flush=True)
                try:
                    case(Fixture(args.worker.resolve(strict=True), Path(directory).resolve()))
                except AssertionError as error:
                    failures += 1
                    print(f"FAIL {name} {error}", flush=True)
                else:
                    print(f"PASS {name}", flush=True)

    print(f"cases={len(selected) * args.repeat} failures={failures}", flush=True)
    return int(failures != 0)


if __name__ == "__main__":
    raise SystemExit(main())
