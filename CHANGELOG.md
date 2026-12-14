# Changelog

All notable changes to csp_es will be documented in this file.

This file covers changes specific to the EnduroSat fork (`csp_es`). For upstream
libcsp changes, see [github.com/libcsp/libcsp](https://github.com/libcsp/libcsp).

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

---

## [Unreleased]

### Added

- **`CSP_DEDUP_COUNT` build option** — the number of packets the deduplication
  ring remembers is now set like the other sizing options: CMake cache variable
  `CSP_DEDUP_COUNT`, meson option `dedup_count`, waf `--with-dedup-count`, all
  written to `csp/autoconfig.h`. Default 16 (unchanged), a power of two. Make it
  larger than the number of new packets stored between an original and its copy:
  the peak packet rate times the delay between the links, and the packets a
  receiver passes on from one link before the other's (OIG-1282). CMake refuses
  a value it would read as false (0, OFF, empty) rather than build 16.
- **Runtime version reporting API** — New `csp_get_version()` function
  (`include/csp/csp_version.h`, `src/csp_version.c`) returns a pointer to a
  static `csp_version_info_t` struct containing `major`, `minor`, `patch`, and a
  full `version_string` (e.g. `"1.2.3-rc.1"`). Companion preprocessor constants
  `CSP_VERSION_MAJOR`, `CSP_VERSION_MINOR`, and `CSP_VERSION_PATCH` are injected
  as PUBLIC compile definitions by the build system, making them usable in `#if`
  guards in consumer code without any additional setup. Values are populated from
  build-system compile definitions; if not injected they fall back to `0` /
  `"0.0.0-unknown"`. See `doc/INSTALL.md` for guidance on injecting version
  information from CI pipelines and git tags.
- **Runtime routing enable/disable per interface** — New `is_routing_enabled`
  flag on `csp_iface_s` and `csp_iflist_set_routing_enabled()` API allow
  suspending routing through a registered interface at runtime without removing
  it from the interface list. All three routing paths (subnet lookup, routing
  table, default interface fallback) respect the flag. A safety-net guard in
  `csp_send_direct_iface()` covers any remaining call sites. The `drop` counter
  is incremented when a packet is discarded due to a disabled interface.
  This is useful in scenarios where multiple routers share the same physical
  interface but only one should be forwarding at a time (e.g. to avoid bus
  flooding when a backup router is present).
- **Virtual node simulator web UI** — Added missing `dashboard.html` template
  for the virtual node simulator web interface.
- **CSP trace parsing without timestamp** — `utils/parse_csp_can.py` now
  handles CSP trace lines that omit a leading timestamp.
- **Close a connection only if it is idle** — New `csp_close_if_idle()` closes a
  connection only when no packet waits in its queue (`CSP_ERR_NONE`); otherwise
  it leaves the connection open and returns `CSP_ERR_AGAIN`, so a server can
  read the waiting packet instead of losing it. A `NULL` or already closed
  connection gives `CSP_ERR_NONE`; an RDP connection is closed like
  `csp_close()`. The server example uses it.
- **Connection reopen counter** — New debug counter `csp_dbg_conn_reopen`
  counts packets given to a new connection because their connection closed,
  counted once the new connection is in the socket's accept queue.

### Fixed

- **Deduplication used the processing time instead of the receive time** — the router
  stamped each packet with `csp_get_ms()` when it took it from the router queue,
  so under load two copies that arrived less than `CSP_DEDUP_WINDOW_MS` (100 ms)
  apart could be stamped more than 100 ms apart and both were delivered (a
  request sent on two links ran twice). `csp_qfifo_write()` now records the
  receive time in `csp_qfifo_t.rx_ms`, and the router and bridge pass it to the
  new `csp_dedup_is_duplicate_at()`. The window is symmetric, and the whole ring is
  checked (the oldest entry was skipped before, so 16 entries held 15).
  The internal `csp_dedup_is_duplicate()`, which stamped the packet when it was
  called, is removed: nothing in the library called it any more.
- **CAN `tx_error` counted twice per refused packet** — `csp_can1_tx()` and
  `csp_can2_tx()` incremented `iface->tx_error` when the driver refused a frame,
  and `csp_send_direct_iface()` incremented it again for the same failed send.
  `csp_can1_tx()` and `csp_can2_tx()` no longer count it, so `tx_error` now goes up by one
  per refused packet (OIG-1339). A unit test sends through a CAN interface whose driver
  refuses a frame and checks the single count.
- **CAN reassembly list use-after-free** — `csp_can_pbuf_cleanup()` reads the
  next link before it returns a timed-out buffer to the pool, and
  `csp_can_pbuf_free()` stops after it unlinks its buffer, so the list no longer
  keeps or reads a freed buffer. When two unfinished packets expired in one
  cleanup pass, the list could end up linked to itself and `csp_can_rx()` never
  returned (OIG-1318).
- **Deduplication dropping valid CRC32 packets** — `csp_dedup_is_duplicate()`
  no longer includes the CRC32 trailer of a `CSP_FCRC32` packet in its hash.
  From a sender whose CRC32 covers the header (CSP 2.1 style, e.g. esvio), the
  trailer is the CRC32 of the same header and data, so hashing both left only
  16 bits of the 32-bit hash: different packets collided and the router
  dropped the later one as a duplicate (no reply, only `iface->drop`
  incremented). Byte-identical packets are still detected as duplicates.
- **CAN RX buffer allocation failure** — `csp_can_pbuf_new` now uses
  `csp_buffer_get` instead of `csp_buffer_get_always` so allocation can fail
  gracefully under memory pressure. Both `csp_can1_rx` and `csp_can2_rx` guard
  against a NULL packet from the pbuf layer, incrementing `iface->drop` and
  returning `CSP_ERR_NOBUFS`.
- **Source port overflow in CSP connections** — `CSP_CONN_MAX` for Golang builds
  corrected from 256 to 47 (maximum valid outgoing ports for 6-bit CSP port
  field). Added CMake build-time `FATAL_ERROR` guard and runtime modulo wrapping
  in `csp_conn_init()` to prevent out-of-range port assignment even if
  misconfigured.
- **Packet lost when its connection closed during delivery** — The router could
  find an open connection for a packet, the connection could then close (for
  example a server closing an idle connection after a read timeout), and the
  packet was queued into the closed connection and lost, or reached another flow
  that had reused the connection slot. A lock on the connection pool now makes
  "still open and still the packet's connection, then queue" atomic with the
  close. If a server connection closed in between, the router gives the packet
  to a new connection on the same listening socket, if the packet meets the
  socket's CRC32 and HMAC requirements. If no connection is free, the packet is
  dropped as before. RDP packets are delivered as before, without this
  protection.
- **Connection queue overflow counted twice** — When the queue of a connection
  was full, both the queue function and the router incremented
  `csp_dbg_conn_ovf`. The router now leaves the count to the queue function, so
  each dropped packet counts once.

### Changed

- **Routing trace messages** — All trace-level log messages in `csp_route_work()`
  now include packet identity fields (`src`, `dst`, `dport`, `sport`, `iface`)
  for improved debugging visibility.
- Dead CMake code removed from `CMakeLists.txt`.
- **FreeRTOS configuration** — FreeRTOS builds now need `configUSE_MUTEXES = 1`:
  the connection pool lock is a static FreeRTOS mutex (Zephyr uses a `k_mutex`,
  Windows a critical section, POSIX a pthread mutex). `configSUPPORT_STATIC_ALLOCATION = 1`
  was already needed for the static queues. The build stops with an `#error`
  that names both settings if one is missing.
- **Connection pool lock failures** — If the connection pool lock cannot be
  locked or unlocked, CSP calls `csp_panic()` and does not return: a failure
  means misuse or a corrupted lock, and continuing would break the mutual
  exclusion. On POSIX the lock is an error-checking mutex, so a second lock by
  the same thread or an unlock by another thread is reported instead of a
  deadlock. On FreeRTOS a wait for the lock does not time out, also when
  `INCLUDE_vTaskSuspend` is 0.

---

## [1.0.0-rc.1]

### Added

- **CSP Virtual Topology Simulator** — Python/C/JavaScript tool for simulating
  multi-node CSP networks without physical hardware. Supports topology JSON
  configuration, ZMQ-based inter-node communication, and a web UI.
- **Multi-architecture build scripts** — `contrib/scripts/build-and-verify-csp.sh`
  and accompanying CMake toolchain files for Linux (x86-64), Windows (MinGW
  cross-compilation), ARM Cortex-M7 (embedded/FreeRTOS), and AArch64.
- **Go interoperability** — Position Independent Code (PIC) support via
  `-DGOLANG=ON` CMake option, enabling use of csp_es as a CGO library in Go
  applications targeting AArch64.
- **External driver build-time support** — CMake infrastructure for integrating
  external (proprietary or platform-specific) drivers at build time without
  modifying the core library.
- **CMake install and packaging support** — `cmake --install` target,
  `find_package`-compatible export, and CPack Debian package generation.
- **Submodule build mode** — `SUBMODULE_EXTERNAL_LIBCSP_ES_VERSION` option
  allowing csp_es to be consumed as a CMake subdirectory (submodule) by a
  parent project.
- **GitHub Actions CI** — Multi-platform build matrix covering Linux (GCC 10–14,
  Clang), FreeRTOS, Zephyr, and Python bindings; ABI compatibility checker.
- **Windows architecture support** — Reorganized Windows OS abstraction layer
  into `src/arch/windows/` (clock, queue, rand, semaphore, system, thread, time)
  for better repo navigability. Replaces the earlier `contrib/windows/` layout.
- **Windows USART driver** — `src/drivers/usart/usart_windows.c`.
- **Traceroute service** — New `csp_traceroute` functionality
  (`include/csp/csp_traceroute.h`, `src/csp_traceroute.c`).
- **RF interface** — New `csp_if_rf` interface
  (`include/csp/interfaces/csp_if_rf.h`, `src/interfaces/csp_if_rf.c`).
- **Community files** — `CODE_OF_CONDUCT.md` and `CONTRIBUTING.md`.

### Changed

- Improved portability of core implementation to support 16-bit MCUs.
- Improved CMake target system detection for cross-compilation scenarios.
- Minimum CMake version raised to 3.20.
- **Driver directory reorganization** — CAN drivers split into platform-specific
  subdirectories (`src/drivers/can/linux/socketcan/`, `src/drivers/can/zephyr/`).
- **Zephyr module relocation** — Moved from `zephyr/` to `contrib/zephyr/`.
- **Debug/trace output** — Minor improvements to tracing and debug output across
  core modules; core logic kept close to upstream.
- **Ethernet interface** — `csp_if_eth` not yet fully aligned to the latest
  upstream fork.
- **Routing trace messages** — All trace-level log messages in `csp_route_work()`
  now include packet identity fields (`src`, `dst`, `dport`, `sport`, `iface`)
  for improved debugging visibility.

### Fixed

- **Source port overflow in CSP connections** — `CSP_CONN_MAX` for Golang builds
  corrected from 256 to 47 (maximum valid outgoing ports for 6-bit CSP port field).
  Added CMake build-time `FATAL_ERROR` guard if `CSP_CONN_MAX` exceeds
  `63 - CSP_PORT_MAX_BIND`, and runtime modulo wrapping in `csp_conn_init()` to
  prevent out-of-range port assignment even if misconfigured.
