# PDAppleAGXStart: GPL-2.0-only

Gives the M4 GPU's firmware its settings: clocks, power and temperature limits, memory layout, and
its first commands. It is a separate kernel extension because most of it is Gravity Linux's GPU
driver, which is GPL-2.0-only. PureDarwin builds and starts without it.

| Files | From |
|---|---|
| `gravity/fw`, `gravity/hw` | Gravity Linux `drivers/gpu/drm/gravity` at `1ebf7621b8b1de5fe4494f13ef849e18679cbf36`, unchanged |
| `start.rs`, `dt.rs` | adapted from the same driver's `boot/g16g.rs` and `dt.rs` |
| `queue.rs` | adapted from its `transport/microseq.rs` and `transport/scheduled_compute.rs` |
| `render.rs` | adapted from its `transport/microseq.rs`, `pool/tvb.rs` and `pool/scratch.rs` |
| `uapi/asahi_drm.h` | Linux, MIT, unchanged; for the tests |
| `linux.rs`, `lib.rs`, `PDAppleAGXStart.cpp`, `test_start.cpp`, `test.sh` | new, under the same licence |

It talks to `PDAppleAGX` only through `PDAGXAddOn.h`. `./test.sh` runs it on the build machine.

A kernel collection that includes this extension combines it with code under other licences,
XNU's APSL-2.0 among them. That is fine for your own Mac. Whether such a build may be given to
others has not been settled, so none should be published until it is.
