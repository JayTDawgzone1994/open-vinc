"""Read one quiescent App's records without enumerating global epoch history."""

import os
from pathlib import Path
import re


def state_root(home):
    return Path(home) / ("open-vinc-state" if os.name == "nt" else ".open-vinc-state")


def check_owner(journal):
    app = journal.parent.name
    prefix = journal.parents[2] / "epochs" / journal.name
    marker = prefix / app
    if list(prefix.iterdir()) != [marker] or not marker.is_dir() or any(marker.iterdir()):
        raise AssertionError(f"Expected a single permanent owner at {marker}")


def current_journal(home, instance):
    parent = state_root(home) / "journals" / f"app-{instance}"
    entries = list(parent.iterdir())
    if len(entries) != 1 or not entries[0].is_dir() or not re.fullmatch("[0-9a-f]{12}", entries[0].name):
        raise AssertionError(f"Unexpected journal for {instance} in {parent}: {entries}")
    check_owner(entries[0])
    return entries[0]


def reservations(journal):
    names = set()
    for entry in journal.iterdir():
        if not re.fullmatch(r"[rn]" + journal.name + r"[0-9a-f]{11}", entry.name) or not entry.is_dir():
            raise AssertionError(f"Unexpected resource entry {entry}")
        names.add(entry.name)
    return names


def check_retired(home, instance):
    journal = current_journal(home, instance)
    remaining = reservations(journal)
    if remaining:
        raise AssertionError(f"{journal}: {len(remaining)} unretired records, first={min(remaining)}")
    return journal
