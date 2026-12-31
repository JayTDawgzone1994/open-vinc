# Control API test entry points

Run from the repository root. The [client guide](../../../../tools/vinc-pytools/README.md) maps all
19 methods to Python and CLI calls. See the [protocol](../README.md) for the
meaning of operation results. See [vinc-pytools validation](../PYTOOLS_VALIDATION.md)
and the [original 1.0 report](../VALIDATION.md) for measured results.

## Unit, installation and App tests

```sh
python -B src/vinc/control_api/tests/test_client.py
python -B src/vinc/control_api/tests/test_client_pages.py
python -B src/vinc/control_api/tests/app_control.py --app /absolute/path/to/Vinc
python -B src/vinc/control_api/tests/app_control.py --app /path/to/python-enabled/Vinc --module-python /usr/bin/python3
python -B src/vinc/control_api/tests/app_lifecycle.py --app /absolute/path/to/Vinc
ctest --test-dir BUILD -C Release -R '^(control_api[.].*|module[.]management|app[.]control_.*|message_bus[.]topic_queries)$' --no-tests=error --output-on-failure
ctest --test-dir BUILD -C Release -R '^sdk[.]installed_(application|consumer)$' --no-tests=error --output-on-failure
```

Enable `BUILD_TESTING` and `VINC_INSTALL_SDK` for the CTest runs. The installed
application fixture requires exclusive access to the default UI port 31411.
On Windows, use `Vinc.exe` and add `--transport PATH_TO_vinc_control_socket.dll`
for source-based integration. Install from a writable SDK copy using the client
guide. To repeat the two unit scripts, `app_control.py` and `app_lifecycle.py`
with the installed package, add `--installed` and omit `--transport`. Remove any
source-tree `PYTHONPATH` and `VINC_CONTROL_TRANSPORT` overrides first.

- `test_client.py` drives a recorded byte stream. It covers fragmented replies,
  exact argument forwarding, pagination, stale identities, type handling,
  malformed replies and ambiguous writes without automatic replay. It also
  checks that a 1.0 App receives no unsupported health request and that
  the CLI preserves an unhealthy response as a successful query.
- `test_client_pages.py` checks the six single-page readers, exact MID queries,
  cursor and identity validation, and shared deadlines across automatic pages.
  The App tests also check explicit continuation through another connection to the
  same generation, even when a new Module has reused the name.
- `module.management` fills the operation table, checks that a failed
  startup has no report, then forgets that MID and repeats the query.
- `app_control.py` requires the standard example App including `userExampleModule`.
  It copies the deploy manifest into an isolated directory and starts an App
  with ephemeral Shell/UI ports. It uses the Control API to verify 19 methods,
  request errors, connection limits, concurrent deduplication, MID isolation,
  persisted opt-in, generation changes and process exit. It checks the C++
  Module's initial wait, first frame and retained report. Console text is
  retained for failure diagnosis only. With `--module-python`, the script copies
  a Python test Module to the isolated App, checks the required instance name,
  checks all four health levels, reads its description, exercises structured success, application rejection
  and unencodable data, then confirms recovery and shutdown.
- `app_replies.py` substitutes a test Plugin in the isolated deployment. It
  exercises short Manual completion, a blocked stop that reaches the Host
  watchdog or Manager termination, unlisted commands, late and oversized
  replies, and rejection of an ordinary Host claiming management authority.
  It reads health during a blocked command and checks the last report
  after failure and across multiple pages of short-lived Modules.
- `app_lifecycle.py` starts two copies of that App with separate local state
  roots. It checks startup success, failure and cancellation, later `srun`
  isolation, cross-instance rejection and default-off behavior. After
  `module.start` returns a nonterminal result, the test terminates only
  the target copy's Control Host. Re-discovery must lead to a different
  endpoint and MID under the same central ID. The replacement returns
  the original operation's result without starting another Module.
  The test does not presume that startup is still pending at the exact
  instant the OS terminates the Host.
- `app.control_replies` places a match beyond four 128-entry scans. It checks
  bounded empty pages, prefix seeking, cursor isolation and an idle Lazy ring.
- `message_bus.topic_queries` covers central scans, endpoint pagination and
  exact statistics on the real Bus worker. The 4,365 lazy Publisher case scans
  the entire directory at baseline, after each set of 14 subscriptions and
  after each of two panel exits. It samples 15 exact names including a
  never-requested control and compares journal allocations before and after
  the reads. This measures the Bus integration independently of JSON.
- Script-owned deployments, test settings, logs and state live only for that run.
  Save the command output and any failure diagnostics before retiring the build.

## Cost probe

Use paired builds of the same compiler, configuration and example selection.
Run one case at a time on the same otherwise idle host. On Windows the enabled
cases need an installed client or `--transport`. The script prints one JSON
record per run. Keep the raw records with the host description and build logs.

```sh
python -B src/vinc/control_api/tests/control_cost.py --mode baseline --app OLD_APP
python -B src/vinc/control_api/tests/control_cost.py --mode off      --app NEW_APP
python -B src/vinc/control_api/tests/control_cost.py --mode idle     --app NEW_APP
python -B src/vinc/control_api/tests/control_cost.py --mode query    --app NEW_APP
```

`baseline` and `off` use identical startup arguments. `idle` and `query` add
`--control`. A client in `query` repeatedly reads App info, Module list and Topic
stats through one connection with no think time. This is one continuous observer.
The separate capacity test covers simultaneous clients.

| Field | Measurement |
| --- | --- |
| `centralBytes` / `deployedBytes` | Executable and staged App bytes, excluding build-only artifacts. Build time must be measured separately. |
| `startupMs` / `shutdownMs` | Process launch to the first Tcl gate, then final gate release to observed process exit. Includes gate scheduling. |
| `cpuPercentOneCore` | Process CPU over the pre-workload observation window (default two seconds), 100% for one fully busy core. |
| `rssBytes` / `handlesOrFD` | Before and after observation and after the workload, separately for central and enabled Control Host. Windows uses working set and Handle count, Linux uses RSS and FD count. These are snapshots. |
| `commandUs` | Tcl dispatch through a live Module command Hook and return, using `probePub stats`. |
| `pushAndLastUs` | Tcl calls `push` in a Publisher Host and `last` in a second Subscriber Host. Check the returned sequence for each pair. Includes two command round trips and formatting, so do not attribute the full interval to Bus latency. |
| `controlRequests` / `threeQueryUs` | Total read requests and latency of the first up to 4,096 three-query cycles, including client transport. |

Latencies use nearest-rank p50 and p99. Tcl measures per-command intervals
with `clock microseconds` after ten warm-ups. The probe rejects clock reversals
and missing or reordered values. Its use of the same Tcl example and its
printed sequences is confined to the cross-version benchmark. The management
client needs neither Shell nor Tcl. For standalone callback latency use a
separate native Bus benchmark with the same publisher cadence and callback.
