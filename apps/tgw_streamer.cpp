#include "tgw/rt_pipeline.hpp"
#include "tgw/tcp_client.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace {

struct CliArgs {
  std::string host{"127.0.0.1"};
  std::uint16_t port{9000};
  std::uint32_t device_uid{0x32000001U};
  std::uint32_t count{10};
  std::uint32_t interval_ms{100};
  std::uint32_t inject_fault_seq{0};
  bool dry_run{false};
};

void print_usage(const char* prog) {
  std::cerr << "Usage: " << prog << " [options]\n"
            << "  --host <addr>         Gateway host (default: 127.0.0.1)\n"
            << "  --port <port>         Gateway TCP port (default: 9000)\n"
            << "  --uid <hex|dec>       32-bit device_uid (default: 0x32000001)\n"
            << "  --count <n>           Number of frames to process (default: 10)\n"
            << "  --interval-ms <ms>    Sample interval in ms (default: 100)\n"
            << "  --inject-fault <seq>  Inject thermal+vibration spike at sequence <seq>\n"
            << "  --dry-run             Encode via RT pipeline & print hex without TCP\n"
            << "  --help                Show this help\n";
}

bool parse_args(int argc, char** argv, CliArgs& out) {
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    auto next_val = [&](const char* flag) -> const char* {
      if (i + 1 >= argc) {
        std::cerr << "error: missing value for " << flag << "\n";
        return nullptr;
      }
      return argv[++i];
    };

    if (arg == "--help" || arg == "-h") {
      print_usage(argv[0]);
      return false;
    } else if (arg == "--dry-run") {
      out.dry_run = true;
    } else if (arg == "--host") {
      const char* v = next_val("--host");
      if (!v) return false;
      out.host = v;
    } else if (arg == "--port") {
      const char* v = next_val("--port");
      if (!v) return false;
      out.port = static_cast<std::uint16_t>(std::strtoul(v, nullptr, 10));
    } else if (arg == "--uid") {
      const char* v = next_val("--uid");
      if (!v) return false;
      out.device_uid = static_cast<std::uint32_t>(std::strtoul(v, nullptr, 0));
    } else if (arg == "--count") {
      const char* v = next_val("--count");
      if (!v) return false;
      out.count = static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10));
    } else if (arg == "--interval-ms") {
      const char* v = next_val("--interval-ms");
      if (!v) return false;
      out.interval_ms = static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10));
    } else if (arg == "--inject-fault") {
      const char* v = next_val("--inject-fault");
      if (!v) return false;
      out.inject_fault_seq = static_cast<std::uint32_t>(std::strtoul(v, nullptr, 10));
    } else {
      std::cerr << "error: unknown option '" << arg << "'\n";
      print_usage(argv[0]);
      return false;
    }
  }
  return true;
}

std::string to_hex(std::span<const std::uint8_t> bytes) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string s;
  s.reserve(bytes.size() * 2);
  for (const std::uint8_t b : bytes) {
    s.push_back(kHex[(b >> 4U) & 0x0FU]);
    s.push_back(kHex[b & 0x0FU]);
  }
  return s;
}

} // namespace

int main(int argc, char** argv) {
  CliArgs args{};
  if (!parse_args(argc, argv, args)) {
    return 1;
  }

  tgw::TcpClient client;
  if (!args.dry_run) {
    std::string err;
    if (!client.connect_to(args.host, args.port, err)) {
      std::cerr << "error: " << err << "\n";
      return 1;
    }
    std::cout << "Connected to " << args.host << ":" << args.port
              << " (uid=0x" << std::hex << args.device_uid << std::dec << ")\n";
  } else {
    std::cout << "Running tgw_streamer in --dry-run mode (uid=0x"
              << std::hex << args.device_uid << std::dec << ")\n";
  }

  auto pipeline_ptr = std::make_unique<tgw::RtPipeline<1024>>();
  auto& pipeline = *pipeline_ptr;
  pipeline.start();

  const auto wall_base_ms = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count());

  for (std::uint32_t seq = 1; seq <= args.count; ++seq) {
    const float phase = static_cast<float>(seq) * 0.35f;
    tgw::RawSensorSample sample{
        .device_uid = args.device_uid,
        .sequence = seq,
        .timestamp_ms = wall_base_ms + static_cast<std::uint64_t>(seq) * args.interval_ms,
        .enqueue_ns = tgw::steady_now_ns(),
        .temperature_c = 42.0f + 0.6f * std::sin(phase),
        .current_a = 3.20f + 0.15f * std::cos(phase),
        .vibration_g = 0.35f + 0.03f * std::sin(phase * 2.0f),
        .battery_mv = 3720U,
        .rssi_dbm = -58,
        .base_flags = tgw::kFlagCalibrated,
    };

    if (args.inject_fault_seq != 0 && seq == args.inject_fault_seq) {
      sample.temperature_c = 195.0f;
      sample.current_a = 22.5f;
      sample.vibration_g = 3.80f;
    }

    pipeline.submit_blocking(sample);

    tgw::EncodedPacket pkt{};
    while (!pipeline.try_receive(pkt)) {
      std::this_thread::yield();
    }

    if (args.dry_run) {
      std::cout << "seq=" << pkt.sequence
                << " len=" << static_cast<unsigned>(pkt.len)
                << "B temp=" << std::fixed << std::setprecision(2) << pkt.temperature_c << "C"
                << " vib_rms=" << std::setprecision(3) << pkt.vibration_rms_g << "g"
                << " anomaly=" << (pkt.anomaly ? "YES" : "no")
                << " rt_lat=" << pkt.latency_ns << "ns"
                << " hex=" << to_hex(pkt.span()) << "\n";
    } else {
      std::string err;
      const auto t0 = std::chrono::steady_clock::now();
      if (!client.send_all(pkt.span(), err)) {
        std::cerr << "error: send failed on seq=" << pkt.sequence << ": " << err << "\n";
        pipeline.stop();
        return 1;
      }
      tgw::Frame ack{};
      if (!client.recv_frame(ack, 3000, err)) {
        std::cerr << "error: recv ACK failed on seq=" << pkt.sequence << ": " << err << "\n";
        pipeline.stop();
        return 1;
      }
      const auto rtt_us = std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
      const auto& ack_p = std::get<tgw::AckPayload>(ack.payload);
      std::cout << "seq=" << pkt.sequence
                << " -> " << (ack.msg_type == tgw::MsgType::Ack ? "ACK" : "NACK")
                << "(" << tgw::to_string(ack_p.status) << ")"
                << " rt_lat=" << pkt.latency_ns << "ns"
                << " tcp_rtt=" << rtt_us << "us"
                << " anomaly=" << (pkt.anomaly ? "YES" : "no") << "\n";
    }

    if (args.interval_ms > 0 && seq < args.count) {
      std::this_thread::sleep_for(std::chrono::milliseconds(args.interval_ms));
    }
  }

  pipeline.stop();
  const auto st = pipeline.stats();
  std::cout << "Summary: submitted=" << st.submitted
            << " processed=" << st.processed
            << " anomalies=" << st.anomalies
            << " dropped_in=" << st.dropped_in
            << " dropped_out=" << st.dropped_out << "\n";
  return 0;
}
