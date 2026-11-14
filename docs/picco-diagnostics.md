# Picco USB diagnostics

This interface is for a Picco running this project's firmware. It is disabled
by default. Enable **Settings → System → Developer → USB diagnostics**, or use
`on` below; both change the same saved setting. `off` stops CrossPoint serial logging,
diagnostic snapshots and injected input. Crash-report error history remains
enabled. ROM, ESP-IDF and SDK messages outside CrossPoint's logger can still
appear, particularly during boot. The regular on-device screenshot feature is
independent of this setting.

The USB connection has no authentication. Anyone with serial access can enable
diagnostics and send input, including input that changes settings or files.
Keep the cable and host under your control. USB Drive mode and the storage
recovery loop suspend this interface. The tool never flashes firmware.

From this checkout, with the existing `.venv` dependencies installed:

```sh
PICCO_PORT=/dev/cu.usbmodem21101  # Replace with the verified device port.
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" status
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" on
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" state
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" stats
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" key next
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" tap 240 400
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" swipe 350 400 100 400
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" frame /private/tmp/picco-frame.pbm
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" off
```

`state` reports the current activity, orientation, logical screen dimensions,
and whether input can be accepted. Tap and swipe coordinates use those logical
dimensions. Key, tap and swipe responses mean an event was queued, not that a
particular action succeeded. Wait for the resulting screen and inspect it before
issuing the next action. A busy response means retry after the screen settles.
No automatic retry is made after a timeout: the action might have happened.
Synthetic input bypasses physical sensors, so it cannot verify calibration,
button wiring, holds, multi-touch, drag paths or power-button behavior.

The framebuffer capture is a single black-and-white firmware buffer, copied
under the render lock into temporary PSRAM. It does not capture grayscale panel
planes, physical display quality, or the actual state of the glass. The PBM is
in native 800×480 panel coordinates; the response records orientation. Capture
allocates one framebuffer-sized PSRAM block until `D END`, disabling diagnostics,
or 60 seconds of inactivity. The host verifies a checksum before creating the
output and refuses to overwrite an existing file.

For a baseline, return to Home and run:

```sh
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" restart
```

This requests the same software restart to Home as the existing Settings
restart action. It does not erase storage or restore settings. It is rejected
away from a settled Home screen so it does not interrupt a book or transfer.
Reconnect after the device boots; a lost acknowledgment does not prove the
restart failed. A software restart is not a cold power cycle, and caches and
settings on the SD card survive it. The UI restart action is under Settings →
System → Developer.

If the on-device USB download restart fails after closing the serial transport,
the device drops any queued reply and discards input through the next newline.
The supplied device tool sends a NUL byte followed by a newline before each
command to discard any incomplete line safely. Other clients should do the same,
especially after an interrupted session. If USB was busy
and the transport was not closed, the existing session continues normally.


## Measuring an input

After installing a build with this command, use one connection to inject an input
and sample until a later render completes:

```sh
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" \
  --trace /private/tmp/picco-turn.jsonl measure key next --repeat 5
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" measure tap 150 140 --until-activity EpubReader
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" measure swipe 350 400 100 400
```

`--repeat` performs up to 100 sequential inputs on the same connection; it stops
on the first error without retrying. Use it only when repeated input is intended.
The result reports the before/after snapshots, lowest sampled free and largest
blocks, elapsed device time, average per-core busy estimates, and the render
task's stack low-water since boot. Elapsed time and busy estimates bracket the
input and include serial processing and sampling; they are not input-to-photon
timing or task-specific CPU use. The 0.1-second default sample interval can
miss brief allocation peaks. The interval, input, logs and diagnostics change
timing; repeat comparisons under the same settings. The reported completion is
a later completed render, not proof of a particular page or physical panel
state. `--until-activity EpubReader` can wait for a reader activity when opening
a book, but still cannot prove which page was drawn. Check the activity or
framebuffer separately; if no matching render follows an input the command times out and the input may still have been applied. The
minimum-free figures in each snapshot are since boot, not operation-local peaks.
Page-render log phases can help locate costly stages, but serial output is not a
lossless or function-level CPU profile.

## Recording and analysis

```sh
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" \
  --trace /private/tmp/picco-session.jsonl sample --seconds 60 --interval 2
.venv/bin/python tools/picco/device.py analyze /private/tmp/picco-session.jsonl
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" monitor --seconds 30
```

`monitor` is passive and can observe older firmware. `sample` requests stats;
the diagnostic protocol requires this firmware and must be enabled. Traces can
include book names, paths, settings and other private data. Keep them local,
do not commit them, and remove them when no longer needed. Trace files are
created exclusively and never overwritten.

Stats include uptime, CPU clock, internal RAM and PSRAM free/total/minimum and
largest contiguous block, main-loop maximum elapsed time since boot, loop-task
stack low-water mark, and current activity. Per-core busy estimates use the
change in ESP-IDF idle-task runtime counters divided by elapsed timer time;
they include measurement and scheduling effects and are not hardware cycle
profiles. The first sample has no utilization estimate. One counter wrap is
handled; a restart, an interval of at least 2³² microseconds, or an idle delta
greater than the elapsed time invalidates a sample pair. Sampling, serial logs,
screenshots and input all perturb timing; compare runs with the same diagnostic
settings and sampling rate. Serial log lines can be dropped while a diagnostic
response is being sent or when the USB transport is congested, so a trace is
not a lossless execution record. SDK and ROM output bypasses the response lock
and can interrupt a response; treat a timeout or malformed response as an
unknown outcome for an input or restart. The maximum loop time includes time spent
waiting in an activity and is not a CPU utilization measurement.

The serial client deliberately avoids pyserial DTR/RTS ioctls because they can
reset the ESP32. The operating system and USB driver may still change control
lines when a port is opened or closed; reset-free attach is not guaranteed.
Opening the monitor once on the connected device produced a USB serial reset
before this precaution was added. Do not assume attach is non-disruptive until
it has been verified on the target host and firmware.

## Page-turn tracing

Enable **Settings → System → Developer → Page-turn tracing**, or use
`perf on` below. This saved setting is independent of USB diagnostics; turn on
USB diagnostics to retrieve the results. Both settings default to off.

```sh
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" perf on
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" perf status
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" perf clear
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" perf get
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" --trace /private/tmp/turns.jsonl perf watch --seconds 60
.venv/bin/python tools/picco/device.py analyze /private/tmp/turns.jsonl
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" measure key next --page-trace
.venv/bin/python tools/picco/device.py --port "$PICCO_PORT" perf off
```

The firmware retains the latest 16 turn samples in fixed RAM; no file is
created on the reader. `perf get --sequence N` reads a retained sample and zero
selects the newest. `watch` reports gaps if it falls behind. Turning tracing off
stops collection; enabling it again clears the old history. A sample marked
`rendered: false` means the render did not report a completed page. Replaced
input events are counted because rapid turns can be coalesced.
`perf clear` resets the trace history and any in-flight sample without writing
settings or other files.
Automatic turns and chapter skips are also captured; samples do not label the
input source or distinguish a skip from a one-page turn. Keep a measurement run
to one kind of action when comparing its timings.

The input timestamp is device uptime in microseconds, using the same clock as
the stats response. The duration fields divide the time from the reader recognizing a page-turn
input into input-to-accept, accept-to-render, and render duration. The latter
includes file reads, seeks, writes, display calls, scheduling and other work;
these subtotals overlap the render duration and must not be added to it. File
calls are the reader's instrumented `HalFile` reads, seeks, and writes. They
include lock waits and filesystem caching, not just physical SD transfer.
Call counts include failed attempts; byte counts include only bytes returned by
the calls. Only the render task's calls during that page are counted. Other
tasks, file operations and operations that bypass `HalFile` are not counted.
Display-call time includes data transfer and any driver wait, but a driver can
return before the panel finishes a waveform. This is not a measurement of
physical switch contact, Bluetooth transmission, or visible ink settling.
Individual duration and counter fields wrap at 2³²; an operation lasting
approximately 71 minutes cannot be represented faithfully.

When tracing is off, Picco file calls check whether a trace is active but do
not read the timer or allocate buffers. When on, timed calls read the clock and
update counters, which adds overhead; compare runs with identical settings.
The separately available `measure` command samples heap and CPU through a
completed render, and its polling adds further overhead and can miss brief peaks.
With `--page-trace`, it also returns the newest turn sample recorded during the
measurement, if one is available. Other input during the same window can produce
that sample; avoid concurrent input when attributing it to the injected action.
`analyze` summarizes completed turns with minimum, median, nearest-rank p95 and
maximum values, and counts unsuccessful renders, coalesced input and known
history gaps separately. A percentile from only a few turns is not a reliable
estimate of a device's typical behavior.
