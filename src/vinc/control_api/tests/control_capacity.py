"""Check the listener's boundaries while the caller keeps one live connection."""

from contextlib import closing, ExitStack
import json
import time

from control_fixture import check

CLIENTS = 16
PIPELINE = 8
PARTIAL_TIMEOUT = 5
HELLO = b'{"jsonrpc":"2.0","id":0,"method":"control.discover"}\n'


def check_capacity(app):
    from vinc_control.client import _announcement
    from vinc_control.protocol import decode
    from vinc_control.transport import deadline_after, open_stream

    endpoint = _announcement(app.name)["endpoint"]

    def read_replies(stream, count):
        pending = bytearray()
        deadline = deadline_after(12)
        while pending.count(b"\n") < count:
            part = stream.recv(8192, deadline)
            check(part and len(pending) < 128 * 1024 * count, "missing or oversized reply")
            pending.extend(part)
        lines = pending.split(b"\n")
        check(len(lines) == count + 1 and not lines[-1], "unexpected reply")
        return [decode(line) for line in lines[:-1]]

    with ExitStack() as stack:
        streams = []
        for _ in range(CLIENTS - 1):
            deadline = deadline_after(10)
            stream = stack.enter_context(closing(open_stream(endpoint, deadline)))
            stream.sendall(HELLO, deadline)
            hello, = read_replies(stream, 1)
            check(hello["result"]["appInstanceId"] == app.app_instance_id, hello)
            streams.append(stream)

        deadline = deadline_after(5)
        try:
            with closing(open_stream(endpoint, deadline)) as excess:
                excess.sendall(HELLO, deadline)
                check(excess.recv(1, deadline) == b"", "listener accepted an extra client")
        except ConnectionError:
            pass  # Closing a full listener's new peer may instead produce a reset.

        # All clients reuse IDs. Each remains associated with its own reply.
        # A fast system might complete some jobs before the next batch arrives.
        # Overload can only be a structured rejection, not a missing reply.
        requests = b"".join(json.dumps({"jsonrpc": "2.0", "id": index, "method": "app.info"}).encode()
                            + b"\n" for index in range(PIPELINE))
        for stream in streams:
            stream.sendall(requests, deadline_after(10))
        busy = 0
        for stream in streams:
            responses = read_replies(stream, PIPELINE)
            check({r["id"] for r in responses} == set(range(PIPELINE)), responses)
            for response in responses:
                if "error" in response:
                    check(response["error"]["data"]["reason"] == "busy", response)
                    busy += 1
                else:
                    check(response["result"]["appInstanceId"] == app.app_instance_id, response)
        check(busy < PIPELINE * len(streams), "no progress at capacity")

        # No more traffic on this connection. A partial frame must expire
        # without timing out an idle peer or waiting for another client wakeup.
        start = time.monotonic()
        streams[0].sendall(b"{", deadline_after(5))
        check(app.info()["state"] == "running", "partial frame blocked another client")
        try:
            check(streams[0].recv(1, deadline_after(10)) == b"", "unexpected reply to half frame")
        except ConnectionError:
            pass
        check(time.monotonic() - start >= PARTIAL_TIMEOUT - 0.1, "partial timeout fired early")
        streams[1].sendall(HELLO, deadline_after(5))
        check(read_replies(streams[1], 1)[0]["id"] == 0, "idle client dropped")
        check(app.info()["state"] == "running", "capacity test disrupted the App")
        print(f"Control: {CLIENTS} clients, {(CLIENTS - 1) * PIPELINE} requests, {busy} busy, "
              "extra peer rejected, half-frame timeout isolated")
