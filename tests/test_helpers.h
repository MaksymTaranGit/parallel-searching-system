#pragma once

#include <httplib.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace test_util {

class TempDir {
 public:
  TempDir() {
    static std::atomic<std::uint64_t> counter{0};
    const std::filesystem::path base = std::filesystem::temp_directory_path();
    std::random_device rd;

    for (int attempt = 0; attempt < 64; ++attempt) {
      const auto now_ticks = static_cast<std::uint64_t>(
          std::chrono::steady_clock::now().time_since_epoch().count());
      const std::uint64_t seq = counter.fetch_add(1, std::memory_order_relaxed);
      const std::uint64_t rand_val =
          (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd());

      const std::string name = "pss_unit_test_" + std::to_string(now_ticks) + "_" +
                               std::to_string(seq) + "_" + std::to_string(rand_val);
      const std::filesystem::path candidate = base / name;

      std::error_code ec;
      if (std::filesystem::create_directory(candidate, ec)) {
        dir_ = candidate;
        return;
      }
    }
    throw std::runtime_error("Failed to create unique temporary directory");
  }

  ~TempDir() { cleanup(); }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  TempDir(TempDir&&) = delete;
  TempDir& operator=(TempDir&&) = delete;

  const std::filesystem::path& path() const noexcept { return dir_; }

  std::filesystem::path write_file(const std::filesystem::path& relative_path,
                                   std::string_view content) const {
    const std::filesystem::path full_path = dir_ / relative_path;
    if (full_path.has_parent_path()) {
      std::filesystem::create_directories(full_path.parent_path());
    }

    std::ofstream out(full_path, std::ios::binary | std::ios::trunc);
    if (!out) {
      throw std::runtime_error("Failed to open file for writing: " + full_path.string());
    }
    if (!content.empty()) {
      out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
    out.flush();
    if (!out) {
      throw std::runtime_error("Failed to write file: " + full_path.string());
    }
    return full_path;
  }

  void cleanup() noexcept {
    if (!dir_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(dir_, ec);
      dir_.clear();
    }
  }

 private:
  std::filesystem::path dir_;
};

class LocalMockHttpServer {
 public:
  LocalMockHttpServer() = default;

  ~LocalMockHttpServer() { stop(); }

  LocalMockHttpServer(const LocalMockHttpServer&) = delete;
  LocalMockHttpServer& operator=(const LocalMockHttpServer&) = delete;
  LocalMockHttpServer(LocalMockHttpServer&&) = delete;
  LocalMockHttpServer& operator=(LocalMockHttpServer&&) = delete;

  httplib::Server& server() noexcept { return server_; }

  int start() {
    {
      std::lock_guard<std::mutex> lock(gate_mtx_);
      stopping_ = false;
    }

    port_ = server_.bind_to_any_port("127.0.0.1");
    if (port_ <= 0) {
      return -1;
    }

    thread_ = std::thread([this]() { server_.listen_after_bind(); });
    server_.wait_until_ready();
    started_ = true;
    return port_;
  }

  std::string base_url() const {
    return "http://127.0.0.1:" + std::to_string(port_);
  }

  bool wait_or_stop(std::chrono::milliseconds duration) {
    std::unique_lock<std::mutex> lock(gate_mtx_);
    return gate_cv_.wait_for(lock, duration, [this]() { return stopping_; });
  }

  void stop() noexcept {
    {
      std::lock_guard<std::mutex> lock(gate_mtx_);
      stopping_ = true;
    }
    gate_cv_.notify_all();

    if (started_) {
      server_.stop();
      started_ = false;
    }
    if (thread_.joinable()) {
      thread_.join();
    }
  }

 private:
  httplib::Server server_;
  std::thread thread_;
  int port_ = -1;
  std::mutex gate_mtx_;
  std::condition_variable gate_cv_;
  bool stopping_ = false;
  bool started_ = false;
};

inline int reserve_unused_local_port() {
  LocalMockHttpServer probe;
  const int port = probe.start();
  probe.stop();
  return port;
}

}  // namespace test_util
