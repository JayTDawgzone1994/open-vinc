"""Run the deployed cost fixture in a fresh location with ephemeral loopback ports."""

import json
from pathlib import Path
import shutil
import sys
import tempfile
import urllib.parse
import urllib.request

sys.path.insert(0, str(Path(__file__).resolve().parents[4] / "sdk/tests"))
from multi_app_runtime import IO_SECONDS, RunningApp

INITIAL = 128
EXPANDED = 257
TARGET = "cost/t99"
MAX_JSON_BYTES = 256 * 1024
# These short, single-Publisher rows all fit the normal page budget.
SPARSE_PAGE_ROWS = 16


def require(ok, evidence):
    if not ok:
        raise RuntimeError(str(evidence))


class Queries:
    def __init__(self, port):
        self.topic_pages = 0
        self.base = f"http://127.0.0.1:{port}/api/"
        self.client = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        self.headers = {"X-Vinc-UI": "1"}
        self.headers["Authorization"] = "Bearer " + self.get("session")["token"]

    def get(self, path, **arguments):
        suffix = "?" + urllib.parse.urlencode(arguments) if arguments else ""
        request = urllib.request.Request(self.base + path + suffix, headers=self.headers)
        with self.client.open(request, timeout=IO_SECONDS) as response:
            body = response.read(MAX_JSON_BYTES + 1)
        require(len(body) <= MAX_JSON_BYTES, path)
        return json.loads(body)

    def traverse(self, path, field, **arguments):
        rows = []
        cursor = ""
        seen = set()
        # Even single-record pages must finish for this stable registry.
        for _ in range(EXPANDED + 2):
            page = self.get(path, cursor=cursor, **arguments)
            require(page["apiVersion"] == arguments["api"], page)
            if path == "topics":
                self.topic_pages += 1
                require(len(page[field]) <= SPARSE_PAGE_ROWS, page)
                for row in page[field]:
                    self.check_summary(row)

            rows.extend(page[field])
            cursor = page["next"]
            require(page["complete"] == (cursor == ""), cursor)
            if not cursor:
                return rows
            require(cursor not in seen, cursor)
            seen.add(cursor)
        raise RuntimeError(f"Traversal did not finish for {field}")

    @staticmethod
    def check_summary(row):
        require(row["known_type"] and row["type"] == "CostSample", row)
        require(row["publisher_count"] == len(row["publishers"]) == 1, row)
        publisher = row["publishers"][0]
        require(isinstance(publisher["id"], str) and int(publisher["id"]) > 0, row)
        require(publisher["collisions"] == "0" and "mid" not in publisher, row)
        require(row["status"] == "green" and row["lost"] == row["oversized"] == "0", row)
        # Each Publisher sent once before this scan. A cold rate has no baseline.
        require(row["hz"] is None or row["hz"] == 0, row)

    def registry(self, count):
        expected = sorted(f"cost/t{index}" for index in range(count))
        before = self.topic_pages
        topics = self.traverse("topics", "topics", api=4, visibility="all")
        pages = self.topic_pages - before
        require(pages == (count + SPARSE_PAGE_ROWS - 1) // SPARSE_PAGE_ROWS, pages)
        require([row["name"] for row in topics] == expected, topics)
        require(len({row["publishers"][0]["id"] for row in topics}) == count, "Publisher identity")
        print(f"Verified {count} summaries in {pages} HTTP pages")
        connections = self.traverse("graph", "connections", api=6, visibility="all", kind="connections")
        published = [row["topic"] for row in connections if row["role"] == "publish"]
        require(sorted(published) == expected, published)

    def preview(self):
        response = self.get("topics/preview", api=4, topic=TARGET)
        require(response["state"] == "ready" and "sequence: 99" in response["text"], response)


def verify(executable, work):
    root = work / "moved"
    shutil.copytree(executable.parent, root)
    params = root / "vinc_data/topic-cost/params.toml"
    params.parent.mkdir(parents=True, exist_ok=True)
    # Only this temporary copy is changed. Never bind a shared development port.
    params.write_text("format = 1\n[params.'ui.port']\ndefault = 31411\ntype = 'uint16'\nvalue = 0\n",
                      encoding="utf-8")
    app = RunningApp(root / executable.name, sys.executable, work / "app.log")
    try:
        app.connect()
        port = app.wait_log(r"Web UI listening on http://127\.0\.0\.1:(\d+)/")
        queries = Queries(port)
        app.command("costSource")
        app.wait_log(f"COST_READY topics={INITIAL} ")
        queries.registry(INITIAL)
        queries.preview()

        app.command("param set vinc.message_bus_max_shared_bytes 1")
        app.command("costPublisher expand")
        app.wait_log("EXPAND_FAILED .*Message Bus resources exhausted")
        queries.registry(INITIAL)
        queries.preview()

        app.command("param set vinc.message_bus_max_shared_bytes 0")
        app.command("costPublisher expand")
        app.wait_log(f"COST_READY topics={EXPANDED} ")
        queries.registry(EXPANDED)
        before = queries.topic_pages
        matches = queries.traverse("topics", "topics", api=4, visibility="all", search=TARGET)
        print(f"Filtered scan completed in {queries.topic_pages - before} HTTP pages")
        require([row["name"] for row in matches] == [TARGET], matches)
        queries.preview()
        reply = app.command("costPublisher ping")
        require("OK" in reply, reply)
    except Exception:
        print(app.log.read_text(encoding="utf-8", errors="replace"))
        raise
    finally:
        app.stop()

    require(app.process.returncode == 0, app.process.returncode)
    require("All module processes exited" in app.log.read_text(encoding="utf-8"), "shutdown")
    print("PASS: budget rejection and retry, 257 Topics, Graph, search, preview and shutdown")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        verify(Path(sys.argv[1]).resolve(strict=True), Path(directory))
