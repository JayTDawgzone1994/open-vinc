"""Exercise the full request boundary, including loss of an already-executed reply."""

import argparse
from pathlib import Path
import shutil
from app_control import TYPE, expect_error, live_app, success, shutdown
from control_fixture import check, deployment, running, use_client, wait_for

# The Host watchdog and Manager reach their grace deadlines independently.
HOST_STOP_DEADLINE_EXPIRED = 73


def check_module_pages(app, child):
    from vinc_pytools import connect

    def short_job():
        started = success(app.start(TYPE, ["short"]))
        return wait_for(lambda: next(app.modules(mid=started.mid, state="stopped"), None),
                        child, "Manual completion")

    # Exercise two cursor continuations (four rows per page), all for one
    # logical name. Pause consumption after the first page has been requested.
    initial = [short_job().mid for _ in range(9)]
    first_page = app.modules_page(name="controlled", state="stopped")
    check(first_page["next"] is not None, "single page unexpectedly consumed all history")
    pages = app.modules(name="controlled", state="stopped")
    first = next(pages)
    added = short_job()
    rows = [first, *pages]
    seen = [module.mid for module in rows]
    check(seen == initial, ("cursor included a later MID or lost an earlier one", seen, initial))
    # A continuation belongs to an App generation and the exact filters, not a connection.
    page = first_page
    manual = [m["mid"] for m in page["modules"]]
    with connect(app.name, app_instance_id=app.app_instance_id) as other:
        expect_error(lambda: other.modules_page(state="stopped", cursor=page["next"]), "invalid_cursor")
        for _ in range(len(initial)):
            if page["next"] is None:
                break
            page = other.modules_page(name="controlled", state="stopped", cursor=page["next"])
            manual.extend(m["mid"] for m in page["modules"])
    check(page["next"] is None and manual == initial, ("manual pagination drifted", manual))
    for module in rows:
        check(module.info["health"] == "healthy" and "reason" not in module.info, module.info)
    report = first.health()
    check(report["state"] == "stopped" and not report["current"] and report["reason"] == "s" * 256, report)
    fresh = [module.mid for module in app.modules(name="controlled", state="stopped")]
    check(fresh == [*initial, added.mid], ("new enumeration missed the later MID", fresh))


def check_topic_pages(app):
    success(app.start(TYPE, ["catalog"]))
    tail = "fixture/1512"
    page = app.topics_page(search=tail)
    check(not page["topics"] and page["next"], ("unbounded substring scan", page))
    expect_error(lambda: app.topics_page(prefix=tail, cursor=page["next"]), "invalid_cursor")
    rows = list(app.topics(search=tail))
    check([r["name"] for r in rows] == [tail], "lost the match beyond an empty page")
    check(app.topics_page(prefix=tail) == {"topics": rows, "next": None}, "prefix did not seek")

    first = app.topics_page(prefix="fixture/")
    cursor = first["next"]
    check(cursor and len(first["topics"]) == 16, first)
    expect_error(lambda: app.topics_page(prefix="fixture/1", cursor=cursor), "invalid_cursor")
    expect_error(lambda: app.topics_page(prefix="fixture/", schema=rows[0]["schema"], cursor=cursor),
                 "invalid_cursor")
    names = [r["name"] for r in app.topics(prefix="fixture/")]
    check(names == [f"fixture/{n}" for n in range(1000, 1513)], "range skipped or repeated a key")
    details = app.topic(tail).describe()
    check(not details["subscribers"] and not details["publishers"][0]["ringActive"], details)
    success(app.module("controlled").stop())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--fixture", type=Path, required=True)
    parser.add_argument("--transport", type=Path)
    parser.set_defaults(installed=False)
    options = parser.parse_args()
    use_client(options)
    name = "open-vinc"
    with deployment(options.app, name) as binary:
        files = list((binary.parent / "runtime/modules/native" / TYPE).iterdir())
        check(len(files) == 1, files)
        shutil.copy2(options.fixture, files[0])
        with running(binary, "--control") as child, live_app(name, child) as app:
            check_module_pages(app, child)
            check_topic_pages(app)
            stubborn = success(app.start(TYPE, ["ignore-stop"]))
            wait_for(lambda: (binary.parent / "ignoring-stop").exists(), child, "uncooperative Manual")
            forced = success(app.module("controlled").stop()).result
            observed = forced["exit"]
            check(observed and observed["mid"] == stubborn.mid, forced)
            watchdog = observed["kind"] == "code" and observed["value"] == HOST_STOP_DEADLINE_EXPIRED
            check(forced["terminationRequested"] or watchdog, forced)
            success(app.start(TYPE))
            module = app.module("controlled")
            check(module.describe()["commands"] == [], "invented a command description")
            report = module.health()
            check(report["health"] == "unknown" and not report["current"] and report["ready"]
                  and report["reason"] is None and report["changedAgoMs"] is None, report)
            args = ["controlled", "sub", "verb", "中文 句子", '"', "", "x\ny"]
            echo = success(module.command(*args))
            check(echo.data["args"] == [module.name, *args] and echo.data["max"] == str(2**64 - 1), echo.data)
            slow = module.command("hold")
            wait_for(lambda: (binary.parent / "entered").exists(), child, "controlled hook")
            # The Hook is still blocked. Both reads must be served from the central snapshot.
            report = module.health()
            check(report["health"] == "degraded" and report["current"] and report["reason"] == "holding", report)
            check(app.module("controlled").info["health"] == "degraded", "stale summary during command")
            first = slow.wait()
            check(first.state == "outcome_unknown" and first.return_code is None, first.result)
            blocked = module.command("blocked").wait()
            check(blocked.state == "failed" and blocked.error["data"]["reason"] == "busy", blocked.result)
            check(app.info()["state"] == "running", "control dispatcher blocked")
            (binary.parent / "release").touch()

            def after_release():
                op = module.command("after").wait()
                if op.state == "failed" and op.error["data"]["reason"] == "busy":
                    return None
                check(op.state == "succeeded" and op.data["args"] == ["controlled", "after"], op.result)
                return op

            third = wait_for(after_release, child, "late reply retired")
            check(third.data["count"] == 3, "unexpected duplicate execution")
            report = module.health()
            check(report["health"] == "healthy" and report["current"] and report["reason"] is None, report)
            check(app.operation(slow.operation_id).state == "outcome_unknown", "late reply changed terminal result")
            big = module.command("oversize", operation_id="large").wait()
            check(big.state == "outcome_unknown" and big.return_code is None, big.result)
            check(module.command("oversize", operation_id="large").state == "outcome_unknown", "retry")
            check(success(module.command("count")).data["count"] == 5, "oversized reply caused replay")
            report = module.health()
            check(report["health"] == "unhealthy" and report["ready"] and report["current"], report)
            denied = module.command("unprivileged").wait()
            check(denied.state != "succeeded", denied.result)
            wait_for(lambda: list(app.modules(mid=module.mid, state="failed")), child, "role rejected")
            report = module.health()
            check(report["state"] == "failed" and not report["current"] and report["health"] == "unhealthy", report)
            check(not (binary.parent / "unauthorized").exists(), "forged management role")
            shutdown(app, child)


if __name__ == "__main__":
    main()
