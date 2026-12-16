# ChronoComm

ChronoComm is licensed under the [BSD 3-Clause License](LICENSE).
Copyright (c) 2026, The Ohio State University.

Build with an MPI C++17 compiler loaded:

```sh
make chronocomm
```

Reports are written to standard output; redirect the launch to save them:

```sh
srun -N 2 -n 2 ./chronocomm --window 8 --sizes 64:1048576 > results.out
```

`--sizes` accepts comma-separated sizes and geometric ranges, for example
`--sizes 1:64,130,1024:4194304`. Entries are sorted and deduplicated. A single
size remains exact; ranges use `[MIN]:MAX[:INCR]` with a default multiplier of 2.

`--mode one-to-one` is the default and includes multipair runs. With `2P` ranks,
sender `i` talks only to receiver `i+P`, giving P disjoint one-to-one connections.
Two ranks give one connection. Use graph mode for general directed traffic.

Star modes require at least two nodes and support multiple ranks per node.
Only the hub rank participates on its node; all ranks on other nodes participate.
With N nodes and T ranks per node:

| Mode | Traffic | Connections |
| --- | --- | --- |
| `one-to-many` | hub sends to every remote rank | `P = (N - 1) * T` |
| `many-to-one` | every remote rank sends to hub | `P = (N - 1) * T` |

Star modes always use world rank 0 as the hub. Use graph input to select a
different root rank. `--window W` means **W messages per
connection**, with `W >= 1`. Each iteration transfers `P*W*S` bytes;
the hub handles `P*W` payload requests. Star messages are posted in message-index
order, then ascending peer-rank order. The first peer therefore always has
posting priority; use graph input to rotate the hub or repeat experiments to
examine rank effects.

For example, inside a suitable four-node allocation:

```sh
srun -N 4 -n 32 --ntasks-per-node=8 --cpu-bind=cores ./chronocomm \
  --mode one-to-many --window 8 --sizes 64:1048576 --full
```

To sweep node count with a fixed connection count, submit from this directory
(override the account/partition for your site):

```sh
CONNECTION=8 MODE=one-to-many WINDOW=3 sbatch -N 9 chronocomm_star.batch
```

This runs eight steps, from two through nine nodes, with eight connections in
every step. Each step launches one hub rank and eight remote ranks. Connections
are split evenly across the participating remote nodes; when division is not
exact, the first remainder nodes receive one extra connection. For example,
eight connections across three remote nodes are distributed 3, 3, 2.
`CONNECTION` must be at least N-1. The exclusive allocation must have enough
CPUs for CONNECTION ranks on one remote node in the two-node step.

`ROOT` selects the fixed physical hub from the allocation's zero-based node
list; its first rank is the hub in every step. Remote nodes are added in that
list's order. Both `one-to-many` and `many-to-one` are supported.
The batch file also accepts `SIZES`, `ITERS`, `WARMUP`, `FULL=0|1`, and
`WAVEBENCH`. Each step writes `nodes-N.out` inside
`chronocomm_star-JOBID/` (override with `OUTPUT_DIR`), keeping different
topologies in separate files. The batch log records placement and output paths.

## Timing and output

Payload storage is page-aligned, and the per-message buffer stride is rounded
up to a page so every connection/window slot retains that alignment. Allocation
and initialization remain outside the timed iterations. A stderr diagnostic
records alignment and stride. This matters on Frontier: unaligned vector-backed
host buffers substantially reduced large-message completion rates in a controlled
comparison, while page-aligned buffers recovered the blocking OMB rate. Preserve
the buffer layout when comparing datasets; profiles collected before this change
describe a different memory layout. Allocation uses the padded stride rather
than just the maximum message size per slot.

Receivers post all incoming receives before a barrier on the active-rank communicator. Each sender then
records its own start and posts all its sends. Receivers timestamp each
`MPI_Waitany` completion into a retained block for each incoming connection.
All payload requests finish before the next iteration. No timestamp feedback is
exchanged between iterations. After the second clock sync, each receiver returns
one contiguous block per connection using nonblocking messages; all feedback
requests finish before correction and reporting.

`idx i` identifies message index i **within a connection**, not the ordinal
position in which it completed. It measures receiver-observed completion,
corrected into the sender's clock, relative to that sender's iteration start.
For one-to-many all connections share the hub's start; posting other connections
is part of their measured latency. For many-to-one each sender has its own start.
The barrier does not guarantee simultaneous exits, and timestamps are not NIC
arrival timestamps.

Clock calibration defaults to **one mapping per unordered node pair**. Active
ranks form shared-memory communicators; each node's lowest active rank is its
leader. Leaders run 128 minimum-RTT exchanges with **no discarded warmups**,
then broadcast the complete selected offset/timestamp/RTT tuple within both
nodes. Connections between the same nodes share that mapping; reverse-direction
connections use its inverse, with the anchor timestamp translated into the other
clock domain. Intra-node connections use zero offset and a local anchor timestamp.
Disjoint node pairs calibrate in parallel stages; pairs sharing a node are placed
in separate stages. The topology plan is created once, but every calibration
round selects fresh anchors. No anchors are reused across message sizes.

This mode requires a common `MPI_Wtime` clock domain across ranks on each host.
For a timer implementation with process-specific epochs, select per-connection
calibration at runtime. MPI itself does not guarantee this per-node timer property.

```sh
srun -N 2 -n 2 ./chronocomm --clock-calibration connection
srun -N 2 -n 2 ./chronocomm --clock-calibration node  # default
```

Both scopes use the same executable; no rebuild is needed. The connection scope
retains independent, directed
per-connection calibrations (also 128 exchanges, no clock warmups); disjoint rank
pairs run concurrently. A startup diagnostic on standard error records scope, probes, exchanges, and
stage count; standard output retains the existing measurement-table format.
Calibration, measurement, and reporting use only the active-rank communicator.
Inactive ranks proceed to MPI finalization without entering these collectives.
Each message size allocates and initializes timestamp storage, then runs a first
clock-sync round, payload warmups, measured iterations, a second clock-sync round,
and finally timestamp feedback and reporting. Warmups reuse the first measured
iteration's timestamp slots, which measurement overwrites; no allocation or
buffer clearing separates warmups from measured iterations.
`--warmup N` sets the payload warmup count for every size; `--warmup 0` disables
payload warmups. Per-size schedules such as `--warmup 64:10,1024:20` use the
same inclusive-bound rules as `--iters`. This option only affects payload
warmups. Each clock sync uses 128 exchanges with no discarded warmups and retains only the tuple with the minimum RTT, starting with a fresh
minimum for every mapping in every round.

For a selected tuple `(tm1, ts1, tm2)`, the sender-minus-receiver offset is
`tm1 + (tm2 - tm1)/2 - ts1`; its timestamp is `ts1` on the receiver's clock.
After the second sync, each receiver completion timestamp is corrected using
linear interpolation between that connection's two offset/timestamp anchors
(shared by node pair in the default scope).
Senders store start and post times during collection; receivers retain raw
completion timestamps in connection/iteration/index order. After feedback,
senders apply the interpolated offset directly to every receiver timestamp and
compute latency relative to that iteration's sender start. Statistics are
accumulated only after the second sync.

For I iterations and window W, each receiver retains `8*I*W` bytes per incoming
connection. Each sender receives the same-sized raw block per outgoing
connection, retains one corrected double per completion for exact medians, and
stores two doubles per iteration for its shared start/post times. Raw blocks are
reused across message sizes. Timestamp payload volume is unchanged, but feedback
uses one message per connection per size instead of one per iteration. Blocks
must fit an MPI `int` count (`I*W <= INT_MAX`). Medians use in-place selection
after correction; calibration selection uses constant storage and no median.
The midpoint estimate assumes symmetric path delay; interpolation accounts for
linear drift, but does not remove asymmetric-delay bias.

Summary reports pool raw samples across connections for `clock_offset` and
`idx`, and across **senders** for `all_posted`. With I iterations:

- `clock_offset` summarizes the two selected calibration offsets per connection:
  `2*P` samples in summary output, or 2 samples per connection in full output.
  Its median and STD describe those retained anchors, not all sync exchanges.
- Each summarized `idx` has `P*I` samples.
- One-to-many `all_posted` has `I` samples, covering the hub's entire `P*W` loop.
- Many-to-one `all_posted` has `P*I` samples, each covering a leaf's `W` sends.

`--full` reports each connection under `# [ Connection x ]`, including its
clock offset, sender posting time, and completion measurements. Endpoint lines
show hostnames only; multiple connections may have identical hostname pairs.

## CSV output

`--csv` writes a CSV table to standard output and implies `--full` for every
traffic mode. Diagnostics stay on standard error. For example:

```sh
srun -N 2 -n 8 ./chronocomm --csv --window 8 --sizes 64:1048576 > results.csv
```

There is one header per invocation, shared by all message sizes:

```text
mode,connections,window,size_bytes,connection_id,sender_rank,receiver_rank,sender_node,receiver_node,event,index,median_us,std_us,samples
```

Each measurement row identifies its P/W/S block, connection, and directed rank
and node endpoints. Rank IDs refer to the active communicator, as in the text
report; graph mode retains all launch ranks. Modes are `one-to-one`,
`one-to-many`, `many-to-one`, or `graph`; built-in stars use rank 0 as the hub.
Connection IDs follow the same order as the text report. Events are
`clock_offset`, `all_posted`, and `idx`. Only `idx` has a nonempty, zero-based
`index`. Median and sample standard deviation are in microseconds, written with
enough significant digits to round-trip a double. Node names use standard CSV
quoting, including doubled quotes inside quoted fields.

`all_posted` belongs to the sender and covers its entire posting loop. Its
measurement is repeated on each of that sender's connections; those rows are
not independent posting samples. Clock offsets remain the two retained
calibration anchors per connection, rather than all calibration exchanges.

For graph ranks with no edges, an additional `event=node` row per size preserves
the rank-to-node mapping in `sender_rank` and `sender_node`. Such rows retain
mode/P/W/S and leave connection ID, receiver fields, index, and measurements
empty. They are metadata, not samples.

Read this format directly with a standard CSV reader. The ChronoComm
loader currently accepts the text reports; CSV support will be added separately.
Text output remains the default.

The canonical Python loader requires full text reports collected with
`--full`; summary reports are rejected. Run this example from the enclosing repository root, or put that root on your Python import path:

```python
from pathlib import Path
from model.analysis.chronocomm_loader import load_chronocomm_table

table = load_chronocomm_table(Path("chronocomm_star-123.out"))
result = table[3][8]  # P connections, W messages per connection
size = result.for_size(1024)
endpoints = result.connections[0]
completion = size.connections[0].index(0)  # full output
posting = size.senders[endpoints.sender]
```

`table.mode`, `table.root`, and `table.full` retain the report identity.
`size.statistic` distinguishes median from mean headers; the existing numeric
field `EventMeasurement.mean_us` retains its historical API name even for
median reports. Full reports have no synthesized summary: select a connection
before reading an index, and use `size.senders` for sender posting measurements.
Tables reject mixed modes, roots, or statistics rather than combining
incompatible measurements. Endpoint/node metadata is checked across sizes.

## Validation

Run the connection/CLI tests with `make check` from this directory. Run the loader tests from the enclosing repository root:

```sh
python3 -m unittest model.analysis.test_loaders model.analysis.test_chronocomm_modes
```

MPI behavior also needs inter-node validation; a single-host launch of a star
is deliberately rejected.

The MPI regression executable (`make test_chronocomm_mpi`, then
`mpiexec -n 3 ./test_chronocomm_mpi` with the matching MPI installation) checks
payload identity for every connection/index over repeated rounds,
`W=1,3,32`, exact pooled statistics, per-sender ownership, and rejection of a star with no remote nodes. A four-rank run additionally tests
two simulated nodes with two ranks each, including exclusion of the other hub-node rank,
the rank-0 hub, calibration, and both reporting modes. Its routing fixtures simulate placement so it also runs
locally; this does not replace a real multi-node benchmark run.

This regression uses per-node clock calibration.

## Directed graphs

`--graph FILE` selects graph mode and defaults to full output; `--full` is
optional. An explicit `--mode graph` is also accepted. Combining `--graph`
with another explicit mode is rejected regardless of argument order. The file
uses one directed edge per line:

```text
# sender receiver
0 1
1 2
2 0
```

Rank IDs refer to the MPI launch. Connection IDs follow file order; self-edges,
duplicate directed rank pairs, and extra columns are rejected. Every connection
sends the same message size S and window W. Ranks may both send and receive,
so cycles are supported. Each sender posts in message-index order, then its
outgoing edges' file order. Full reports retain rank-to-node mappings and
explicit sender/receiver ranks for every edge.

```sh
srun -N 3 -n 3 --ntasks-per-node=1 ./chronocomm \
  --graph cycle.edges --window 8 --sizes 64:1048576
```

The loader retains graph edges in `result.connections` and measurements in
`result.for_size(S).connections[connection_id]`. Full reports have no pooled
summary; `all_posted` belongs to the sender and is shared by that sender's edges.

`chronocomm_star.batch` also accepts an ordered subset `NODEFILE` and saves the
exact rank hostfile used for each node count.

## Node-calibration regression

Build the topology regression with `make test_clock_calibration_mpi`, then run
it inside a suitable four-node allocation:

```sh
srun -N 4 -n 8 --ntasks-per-node=2 ./test_clock_calibration_mpi
```

It exercises both clock scopes in one executable, including
duplicate/reverse/intra-node edges.
The topology test verifies that three node pairs occupy two stages and that all
connections sharing a node pair receive the same selected tuple.

First-round validation of the node-calibration change:

- Job 17670930 passed both builds on c0085–c0088 (four nodes, two ranks per node),
  including the 3/4-rank routing/statistics regressions, rotated stars, disjoint
  pairs, shared/reverse/intra-node anchors, and local clock-domain checks.
  Three node pairs were scheduled in two stages; seven directed connections
  required three stages in connection scope. Local selected offsets were within
  approximately 10 ns of zero, with selected local half-RTTs near 250 ns.
- Job 17670703 passed 360 `collection-cost-2` method collections on c0041/c0042,
  covering P=1,4; W=1,32; S=1,65536; I=10,100,1000; three repeats with payload/reply
  verification. The Timeline defaults were 128 probes and zero clock warmups.
- An earlier multi-step job (17670702) timed out in a rotated-star launch. The
  standalone reproductions and the complete pinned rerun passed; its cause was
  not established. The regression runner now pins subset steps and bounds each
  MPI launch to 60 seconds.

These checks establish routing, anchor sharing, clock-domain consistency on
these nodes, and collection accounting. They do not independently establish an
absolute synchronization-error bound for every platform.

Job 17670954 additionally validated the final stdout/stderr separation on
c0048/c0049: the exact two-size rotated-star stdout was accepted by
`load_windowbench_table`, and the calibration-scope diagnostic appeared only on
stderr. All 32 timing-experiment analysis tests passed after integration.
