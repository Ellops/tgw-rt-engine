# `tgw-rt-engine` — Zero-Allocation C++20 Lock-Free Real-Time Telemetry & DSP Engine

A hermetic **Modern C++20** real-time signal-processing and binary protocol engine built for deterministic, zero-heap hot paths. Produces byte-for-byte compatible **`TGW1` v1 (`CRC-16/CCITT-FALSE`)** frames for [`Ellops/telemetry-gateway`](https://github.com/Ellops/telemetry-gateway).

---

## Architecture

```mermaid
flowchart LR
    PROD["Sensor / Producer Thread"] -->|"try_push() (wait-free)"| IN["SpscRing&lt;RawSensorSample&gt;<br/>alignas(64) · acquire/release"]
    IN -->|"try_pop()"| DSP["DspFilter<br/>EMA + 16-pt RMS + Welford Z-Score"]
    DSP -->|"std::span + std::bit_cast"| ENC["TGW1 Encoder + consteval CRC-16"]
    ENC -->|"try_push()"| OUT["SpscRing&lt;EncodedPacket&gt;<br/>41B Wire Frames"]
    OUT -->|"try_receive()"| IO["TcpClient / Streamer CLI"]
    IO -->|"TCP :9000 (TGW1 + ACK/NACK)"| GW["Ellops/telemetry-gateway<br/>(Rust Loco.rs + Tokio)"]
```

---

## Core Engineering Highlights

1. **Cache-Line-Aligned Lock-Free SPSC Ring (`include/tgw/spsc_ring.hpp`)**
   - C++20 `requires`-constrained power-of-two capacity (`Capacity >= 2`) with `std::atomic<std::size_t>::is_always_lock_free` static assertion.
   - Producer (`write_idx_`, `cached_read_idx_`) and consumer (`read_idx_`, `cached_write_idx_`) states are separated onto distinct **64-byte cache lines** (`alignas(64)`) to prevent false sharing.
   - Lazy index caching: remote atomic indices are only reloaded with `std::memory_order_acquire` when the local cached view appears full or empty; committed with `std::memory_order_release`.
   - Raw `std::byte` aligned storage via `std::construct_at` / `std::destroy_at` / `std::launder`, supporting move-only types (`std::unique_ptr`) and batch push/pop operations.

2. **Compile-Time CRC-16 & Zero-Alloc `TGW1` Codec (`include/tgw/crc16.hpp`, `include/tgw/wire_codec.hpp`)**
   - `consteval` 256-entry CRC-16/CCITT-FALSE (`poly = 0x1021`, `init = 0xFFFF`) lookup table verified at compile time via `static_assert` (`"123456789" -> 0x29B1`).
   - Zero-allocation `std::span` / `std::bit_cast` big-endian serializer and validator rejecting non-finite (`NaN` / `Inf`) floats and bit-flipped frames.
   - `StreamFramer<BufCap>` recovers cleanly from arbitrary TCP fragmentation and leading line noise back onto the `"TG"` preamble.
   - Verified byte-for-byte against `Ellops/telemetry-gateway` golden vector (`41B` telemetry frame, `29B` heartbeat, `30B` ACK/NACK).

3. **Zero-Heap Deterministic DSP & Anomaly Filter (`include/tgw/dsp_filter.hpp`)**
   - **EMA Filter:** Exponential Moving Average smoothing on temperature and motor current.
   - **Sliding RMS:** `O(1)` 16-sample circular buffer RMS vibration magnitude.
   - **Online Welford Z-Score:** Evaluates incoming vibration spikes against prior baseline statistics before updating Welford state (preventing outlier self-masking) and safely quarantines `NaN`/`Inf` inputs without poisoning filter state.

---

## Measured Benchmarks (MSVC 19.44, Windows x64, `Release`)

Measured locally with `tgw_bench.exe`:

| Benchmark | Measured Result |
| :--- | :--- |
| **2-Thread Lock-Free SPSC Ring** (`2,000,000` msgs, `64K` cap) | **`160.03 M msg/s`** (`6.2 ns/msg`) |
| **Zero-Alloc `TGW1` Encode + CRC-16 + Decode** (`1,000,000` x `41B`) | **`4.10 M roundtrips/s`** (`160.5 MiB/s`, `243.6 ns/roundtrip`) |
| **2-Stage Lock-Free RT Pipeline** (`200,000` samples, DSP + Encode) | **`3,396.7 K frames/s`** (~`3.40 M frames/s` sustained) |

*(Note: Saturated 200K queue-flood mode exercises backpressured ring-buffer throughput; uncontended single-sample pipeline latency in `tgw_streamer --dry-run` is `38–65 us` on standard non-RT Windows threads.)*

---

## Ecosystem Integration (`Ellops` Stack)

| Repository | Layer | Wire / ABI Interface |
| :--- | :--- | :--- |
| [`Ellops/telemetry-node-esp32`](https://github.com/Ellops/telemetry-node-esp32) | Embedded Rust `#![no_std]` MCU Node | `TGW1` v1 over Wi-Fi/TCP |
| [`Ellops/tgw-chardev`](https://github.com/Ellops/tgw-chardev) | Linux Kernel Driver (`/dev/tgw_ring`) | Fixed-point `ioctl` UAPI -> `tgw-bridge` |
| **`Ellops/tgw-rt-engine`** *(this repo)* | Modern C++20 Lock-Free DSP & RT Engine | `SpscRing` -> DSP -> `TGW1` TCP `:9000` |
| [`Ellops/telemetry-gateway`](https://github.com/Ellops/telemetry-gateway) | Cloud/Edge Fleet Backend (`Loco.rs`) | TCP `:9000` + REST API `:5150` + SQLite |

---

## Quickstart

### Build & Run Tests (CMake + Ninja)
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

### Run With Sanitizers (Linux / GCC or Clang)
```bash
# AddressSanitizer + UndefinedBehaviorSanitizer
cmake --preset asan-ubsan && cmake --build --preset asan-ubsan && ctest --preset asan-ubsan

# ThreadSanitizer (verifies zero data races across lock-free SPSC rings & pipeline)
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan
```

### Run Benchmarks & Dry-Run CLI
```bash
# Microbenchmarks
./build/tgw_bench

# Dry-run 5 samples with a fault spike injected on sequence 3
./build/tgw_streamer --dry-run --count 5 --inject-fault 3 --interval-ms 10

# Stream live to Ellops/telemetry-gateway on TCP :9000
./build/tgw_streamer --host 127.0.0.1 --port 9000 --uid 0x32000001 --count 20
```

---

## License

Released under the [MIT License](LICENSE).
