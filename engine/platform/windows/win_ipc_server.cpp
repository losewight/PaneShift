#include "win_ipc_server.hpp"

#include "paneshift/core/ipc_protocol.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>

namespace paneshift::platform::windows {
namespace {

constexpr uint64_t kAuthTimeoutUs = 5'000'000ULL;
constexpr uint64_t kTelemetryIntervalUs = 500'000ULL;
constexpr size_t kMaxPendingClients = 8U;
constexpr size_t kMaxStdinTokenBytes = 256U;

SOCKET ToSocket(uintptr_t s) noexcept {
    return static_cast<SOCKET>(s);
}

uintptr_t FromSocket(SOCKET s) noexcept {
    return static_cast<uintptr_t>(s);
}

void CloseNativeSocket(uintptr_t& sock) noexcept {
    if (sock != static_cast<uintptr_t>(INVALID_SOCKET)) {
        ::closesocket(ToSocket(sock));
        sock = static_cast<uintptr_t>(INVALID_SOCKET);
    }
}

bool SetNonBlockingAndNoDelay(SOCKET s) noexcept {
    u_long non_blocking = 1;
    if (::ioctlsocket(s, FIONBIO, &non_blocking) != 0) {
        return false;
    }
    BOOL no_delay = TRUE;
    ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&no_delay), sizeof(no_delay));
    return true;
}

std::string TrimAsciiWhitespace(std::string_view input) {
    size_t start = 0;
    size_t end = input.size();
    while (start < end && (input[start] == ' ' || input[start] == '\t' ||
                           input[start] == '\r' || input[start] == '\n')) {
        ++start;
    }
    while (end > start && (input[end - 1] == ' ' || input[end - 1] == '\t' ||
                           input[end - 1] == '\r' || input[end - 1] == '\n')) {
        --end;
    }
    return std::string(input.substr(start, end - start));
}

void WipeString(std::string& s) noexcept {
    if (!s.empty()) {
        ::SecureZeroMemory(s.data(), s.size());
        s.clear();
    }
}

} // namespace

struct WinIpcServer::ClientConnection {
    uintptr_t sock = static_cast<uintptr_t>(INVALID_SOCKET);
    uint64_t accepted_at_us = 0;
    std::vector<uint8_t> rx_buffer;
    std::vector<uint8_t> tx_buffer;
    size_t tx_offset = 0;
    bool close_after_flush = false;

    ~ClientConnection() {
        CloseNativeSocket(sock);
    }

    ClientConnection() = default;
    ClientConnection(const ClientConnection&) = delete;
    ClientConnection& operator=(const ClientConnection&) = delete;
    ClientConnection(ClientConnection&& other) noexcept
        : sock(other.sock),
          accepted_at_us(other.accepted_at_us),
          rx_buffer(std::move(other.rx_buffer)),
          tx_buffer(std::move(other.tx_buffer)),
          tx_offset(other.tx_offset),
          close_after_flush(other.close_after_flush) {
        other.sock = static_cast<uintptr_t>(INVALID_SOCKET);
        other.tx_offset = 0;
        other.close_after_flush = false;
    }
    ClientConnection& operator=(ClientConnection&& other) noexcept {
        if (this != &other) {
            CloseNativeSocket(sock);
            sock = other.sock;
            accepted_at_us = other.accepted_at_us;
            rx_buffer = std::move(other.rx_buffer);
            tx_buffer = std::move(other.tx_buffer);
            tx_offset = other.tx_offset;
            close_after_flush = other.close_after_flush;
            other.sock = static_cast<uintptr_t>(INVALID_SOCKET);
            other.tx_offset = 0;
            other.close_after_flush = false;
        }
        return *this;
    }
};

bool ReadAuthTokenFromStdin(std::string& out_normalized_token, std::string& out_error) {
    out_normalized_token.clear();
    out_error.clear();

    HANDLE h_stdin = ::GetStdHandle(STD_INPUT_HANDLE);
    if (h_stdin == nullptr || h_stdin == INVALID_HANDLE_VALUE) {
        out_error = "Invalid STD_INPUT_HANDLE";
        return false;
    }

    std::string raw;
    raw.reserve(96);
    char ch = 0;
    DWORD bytes_read = 0;
    while (raw.size() < kMaxStdinTokenBytes) {
        const BOOL ok = ::ReadFile(h_stdin, &ch, 1, &bytes_read, nullptr);
        if (!ok || bytes_read == 0) {
            break;
        }
        if (ch == '\n') {
            break;
        }
        raw.push_back(ch);
    }
    ::SecureZeroMemory(&ch, sizeof(ch));

    // Close stdin handle immediately after reading token so no downstream code
    // or unexpected child/handle probe can read it again.
    ::SetStdHandle(STD_INPUT_HANDLE, nullptr);
    ::CloseHandle(h_stdin);

    std::string_view raw_view(raw);
    if (raw_view.size() >= 3U &&
        static_cast<uint8_t>(raw_view[0]) == 0xEFU &&
        static_cast<uint8_t>(raw_view[1]) == 0xBBU &&
        static_cast<uint8_t>(raw_view[2]) == 0xBFU) {
        raw_view.remove_prefix(3U);
    }

    std::string trimmed = TrimAsciiWhitespace(raw_view);
    WipeString(raw);

    if (!core::NormalizeHexToken(trimmed, out_normalized_token)) {
        WipeString(trimmed);
        out_error = "Expected 64-hex (256-bit) auth token on stdin";
        return false;
    }
    WipeString(trimmed);
    return true;
}

WinIpcServer::WinIpcServer(core::EngineController& controller,
                           std::shared_ptr<core::IClock> clock,
                           std::string auth_token_hex,
                           TelemetryCollector telemetry_collector,
                           ShutdownCallback on_shutdown_requested,
                           bool emit_stdout_ready)
    : controller_(controller),
      clock_(clock ? std::move(clock) : std::make_shared<core::SteadyClock>()),
      auth_token_hex_(std::move(auth_token_hex)),
      telemetry_collector_(std::move(telemetry_collector)),
      on_shutdown_requested_(std::move(on_shutdown_requested)),
      emit_stdout_ready_(emit_stdout_ready) {}

WinIpcServer::~WinIpcServer() {
    Stop();
    WipeString(auth_token_hex_);
}

bool WinIpcServer::Start() {
    if (running_.load(std::memory_order_acquire)) {
        return true;
    }

    std::string normalized;
    if (!core::NormalizeHexToken(auth_token_hex_, normalized)) {
        std::fprintf(stderr, "[WinIpcServer] Invalid auth token format.\n");
        return false;
    }
    auth_token_hex_ = std::move(normalized);

    WSADATA wsa{};
    if (::WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::fprintf(stderr, "[WinIpcServer] WSAStartup failed.\n");
        return false;
    }
    wsa_initialized_ = true;

    SOCKET ls = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        std::fprintf(stderr, "[WinIpcServer] socket() failed: %d\n", ::WSAGetLastError());
        ::WSACleanup();
        wsa_initialized_ = false;
        return false;
    }

    BOOL exclusive = TRUE;
    ::setsockopt(ls,
                 SOL_SOCKET,
                 SO_EXCLUSIVEADDRUSE,
                 reinterpret_cast<const char*>(&exclusive),
                 sizeof(exclusive));

    if (!SetNonBlockingAndNoDelay(ls)) {
        ::closesocket(ls);
        ::WSACleanup();
        wsa_initialized_ = false;
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (::bind(ls, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        std::fprintf(stderr, "[WinIpcServer] bind(127.0.0.1:0) failed: %d\n", ::WSAGetLastError());
        ::closesocket(ls);
        ::WSACleanup();
        wsa_initialized_ = false;
        return false;
    }

    if (::listen(ls, 4) == SOCKET_ERROR) {
        std::fprintf(stderr, "[WinIpcServer] listen() failed: %d\n", ::WSAGetLastError());
        ::closesocket(ls);
        ::WSACleanup();
        wsa_initialized_ = false;
        return false;
    }

    sockaddr_in bound{};
    int bound_len = sizeof(bound);
    if (::getsockname(ls, reinterpret_cast<sockaddr*>(&bound), &bound_len) == SOCKET_ERROR) {
        std::fprintf(stderr, "[WinIpcServer] getsockname() failed: %d\n", ::WSAGetLastError());
        ::closesocket(ls);
        ::WSACleanup();
        wsa_initialized_ = false;
        return false;
    }

    listen_sock_ = FromSocket(ls);
    const uint16_t port = ::ntohs(bound.sin_port);
    bound_port_.store(port, std::memory_order_release);
    stop_requested_.store(false, std::memory_order_release);
    shutdown_signaled_.store(false, std::memory_order_release);

    controller_.SetEventCallback([this](const core::EngineEvent& ev) {
        QueueOutboundJson(core::SerializeEngineEventJson(ev));
    });

    if (emit_stdout_ready_) {
        const std::string ready_line = core::SerializeReadyLineJson(port) + "\n";
        std::fwrite(ready_line.data(), 1, ready_line.size(), stdout);
        std::fflush(stdout);
    }

    running_.store(true, std::memory_order_release);
    io_thread_ = std::thread(&WinIpcServer::IoThreadMain, this);
    return true;
}

void WinIpcServer::Stop() {
    stop_requested_.store(true, std::memory_order_release);
    if (io_thread_.joinable()) {
        io_thread_.join();
    }
    controller_.SetEventCallback(nullptr);

    CloseNativeSocket(listen_sock_);
    bound_port_.store(0, std::memory_order_release);
    running_.store(false, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(event_mutex_);
        pending_events_.clear();
        has_authenticated_client_ = false;
    }

    if (wsa_initialized_) {
        ::WSACleanup();
        wsa_initialized_ = false;
    }
}

void WinIpcServer::QueueOutboundJson(std::string_view json_payload) {
    std::vector<uint8_t> frame;
    if (core::EncodeIpcFrame(json_payload, frame) != core::ErrorCode::Ok) {
        return;
    }
    std::lock_guard<std::mutex> lock(event_mutex_);
    if (!has_authenticated_client_) {
        return;
    }
    if (pending_events_.size() >= 256U) {
        pending_events_.pop_front();
    }
    pending_events_.push_back(std::move(frame));
}

void WinIpcServer::IoThreadMain() {
    std::vector<ClientConnection> pending_clients;
    ClientConnection active_client;
    uint64_t last_telemetry_us = clock_->NowUs();

    auto append_frame = [](ClientConnection& dst, std::string_view json) {
        std::vector<uint8_t> frame;
        if (core::EncodeIpcFrame(json, frame) == core::ErrorCode::Ok) {
            dst.tx_buffer.insert(dst.tx_buffer.end(), frame.begin(), frame.end());
        }
    };

    auto drain_outbound_events = [&]() {
        if (active_client.sock == static_cast<uintptr_t>(INVALID_SOCKET)) {
            return;
        }
        std::deque<std::vector<uint8_t>> local_events;
        {
            std::lock_guard<std::mutex> lock(event_mutex_);
            local_events.swap(pending_events_);
        }
        for (const auto& frame : local_events) {
            active_client.tx_buffer.insert(active_client.tx_buffer.end(), frame.begin(), frame.end());
        }
    };

    auto drop_active_client = [&]() {
        CloseNativeSocket(active_client.sock);
        active_client.rx_buffer.clear();
        active_client.tx_buffer.clear();
        active_client.tx_offset = 0;
        active_client.close_after_flush = false;
        std::lock_guard<std::mutex> lock(event_mutex_);
        has_authenticated_client_ = false;
        pending_events_.clear();
    };

    auto process_authenticated_frames = [&]() -> bool {
        while (active_client.sock != static_cast<uintptr_t>(INVALID_SOCKET)) {
            std::string json_text;
            const auto status = core::TryExtractIpcFrame(active_client.rx_buffer, json_text);
            if (status == core::IpcFrameExtractStatus::NeedMoreData) {
                return true;
            }
            if (status == core::IpcFrameExtractStatus::InvalidFrame) {
                return false;
            }

            core::ParsedIpcRequest req;
            std::string parse_err;
            const auto err = core::ParseIpcRequestJson(json_text, req, parse_err);
            if (err != core::ErrorCode::Ok) {
                if (err == core::ErrorCode::ProtocolError) {
                    return false;
                }
                core::CommandResult bad_res;
                bad_res.ok = false;
                bad_res.error = err;
                bad_res.message = parse_err;
                append_frame(active_client,
                             core::SerializeCommandResponseJson(
                                 req.command.op, req.request_id, bad_res));
                continue;
            }

            if (req.is_auth) {
                // Re-auth on an already-authenticated socket: verify token strictly.
                if (!core::ConstantTimeHexTokenEquals(auth_token_hex_, req.token)) {
                    return false;
                }
                append_frame(active_client,
                             core::SerializeAuthResponseJson(true, req.request_id, "authenticated"));
                continue;
            }

            const core::CommandResult result = controller_.HandleCommand(req.command);
            append_frame(active_client,
                         core::SerializeCommandResponseJson(
                             req.command.op, req.request_id, result));

            if (req.command.op == core::CommandOp::Shutdown && result.ok) {
                active_client.close_after_flush = true;
                shutdown_signaled_.store(true, std::memory_order_release);
            }
        }
        return true;
    };

    auto recv_into_buffer = [](ClientConnection& conn, bool& out_peer_closed) -> bool {
        out_peer_closed = false;
        uint8_t temp[8192];
        while (true) {
            const int n = ::recv(ToSocket(conn.sock),
                                 reinterpret_cast<char*>(temp),
                                 static_cast<int>(sizeof(temp)),
                                 0);
            if (n > 0) {
                if (conn.rx_buffer.size() + static_cast<size_t>(n) >
                    core::kMaxIpcFrameBytes + core::kIpcFrameHeaderBytes) {
                    return false;
                }
                conn.rx_buffer.insert(conn.rx_buffer.end(), temp, temp + n);
            } else if (n == 0) {
                out_peer_closed = true;
                return true;
            } else {
                const int wsa_err = ::WSAGetLastError();
                if (wsa_err == WSAEWOULDBLOCK) {
                    return true;
                }
                return false;
            }
        }
    };

    while (!stop_requested_.load(std::memory_order_acquire)) {
        const uint64_t now_us = clock_->NowUs();

        // Expire pending unauthenticated connections.
        for (auto it = pending_clients.begin(); it != pending_clients.end();) {
            if (now_us >= it->accepted_at_us &&
                (now_us - it->accepted_at_us) >= kAuthTimeoutUs) {
                it = pending_clients.erase(it);
            } else {
                ++it;
            }
        }

        // Emit 500ms telemetry tick if authenticated client is connected.
        if (active_client.sock != static_cast<uintptr_t>(INVALID_SOCKET) &&
            !active_client.close_after_flush &&
            now_us >= last_telemetry_us &&
            (now_us - last_telemetry_us) >= kTelemetryIntervalUs) {
            last_telemetry_us = now_us;
            std::vector<core::WindowTelemetryStats> stats;
            if (telemetry_collector_) {
                stats = telemetry_collector_();
            }
            const core::EngineEvent tick = controller_.BuildTelemetryEvent(std::move(stats));
            append_frame(active_client, core::SerializeEngineEventJson(tick));
        }

        drain_outbound_events();

        if (active_client.sock != static_cast<uintptr_t>(INVALID_SOCKET)) {
            FlushClientSend(active_client);
            if (active_client.close_after_flush &&
                active_client.tx_offset >= active_client.tx_buffer.size()) {
                drop_active_client();
                if (shutdown_signaled_.load(std::memory_order_acquire) &&
                    on_shutdown_requested_) {
                    on_shutdown_requested_();
                    break;
                }
            }
        }

        std::vector<WSAPOLLFD> poll_fds;
        poll_fds.reserve(2U + pending_clients.size());

        WSAPOLLFD listen_pfd{};
        listen_pfd.fd = ToSocket(listen_sock_);
        listen_pfd.events = POLLRDNORM;
        poll_fds.push_back(listen_pfd);

        size_t active_poll_idx = SIZE_MAX;
        if (active_client.sock != static_cast<uintptr_t>(INVALID_SOCKET)) {
            active_poll_idx = poll_fds.size();
            WSAPOLLFD pfd{};
            pfd.fd = ToSocket(active_client.sock);
            pfd.events = POLLRDNORM;
            if (active_client.tx_offset < active_client.tx_buffer.size()) {
                pfd.events |= POLLWRNORM;
            }
            poll_fds.push_back(pfd);
        }

        const size_t pending_start_idx = poll_fds.size();
        for (const auto& pc : pending_clients) {
            WSAPOLLFD pfd{};
            pfd.fd = ToSocket(pc.sock);
            pfd.events = POLLRDNORM;
            poll_fds.push_back(pfd);
        }

        const int ready = ::WSAPoll(poll_fds.data(),
                                    static_cast<ULONG>(poll_fds.size()),
                                    25);
        if (ready == SOCKET_ERROR) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        if (ready == 0) {
            continue;
        }

        // 1. Accept incoming connections
        if ((poll_fds[0].revents & POLLRDNORM) != 0) {
            while (true) {
                sockaddr_in peer{};
                int peer_len = sizeof(peer);
                SOCKET accepted = ::accept(ToSocket(listen_sock_),
                                           reinterpret_cast<sockaddr*>(&peer),
                                           &peer_len);
                if (accepted == INVALID_SOCKET) {
                    break;
                }
                if (pending_clients.size() >= kMaxPendingClients ||
                    !SetNonBlockingAndNoDelay(accepted)) {
                    ::closesocket(accepted);
                    continue;
                }
                ClientConnection pc;
                pc.sock = FromSocket(accepted);
                pc.accepted_at_us = clock_->NowUs();
                pending_clients.push_back(std::move(pc));
            }
        }

        // 2. Active authenticated client I/O
        if (active_poll_idx != SIZE_MAX) {
            const SHORT rev = poll_fds[active_poll_idx].revents;
            bool drop = false;
            bool peer_closed = false;
            if ((rev & POLLRDNORM) != 0) {
                if (!recv_into_buffer(active_client, peer_closed) ||
                    !process_authenticated_frames()) {
                    drop = true;
                } else {
                    drain_outbound_events();
                }
            }
            if (!drop && (rev & POLLWRNORM) != 0) {
                FlushClientSend(active_client);
            }
            if (!drop && (peer_closed || (rev & (POLLERR | POLLHUP | POLLNVAL)) != 0)) {
                FlushClientSend(active_client);
                drop = true;
            }
            if (drop) {
                drop_active_client();
                if (shutdown_signaled_.load(std::memory_order_acquire) &&
                    on_shutdown_requested_) {
                    on_shutdown_requested_();
                    break;
                }
            } else if (active_client.close_after_flush &&
                       active_client.tx_offset >= active_client.tx_buffer.size()) {
                drop_active_client();
                if (shutdown_signaled_.load(std::memory_order_acquire) &&
                    on_shutdown_requested_) {
                    on_shutdown_requested_();
                    break;
                }
            }
        }

        // 3. Pending unauthenticated clients: Frame #1 MUST be valid auth
        std::vector<size_t> erase_indices;
        for (size_t i = 0; i < pending_clients.size(); ++i) {
            const size_t pfd_idx = pending_start_idx + i;
            if (pfd_idx >= poll_fds.size()) {
                break;
            }
            const SHORT rev = poll_fds[pfd_idx].revents;
            if (rev == 0) {
                continue;
            }
            bool peer_closed = false;
            bool promoted = false;
            if ((rev & POLLRDNORM) != 0) {
                auto& pc = pending_clients[i];
                if (!recv_into_buffer(pc, peer_closed)) {
                    erase_indices.push_back(i);
                    continue;
                }

                std::string json_text;
                const auto ext = core::TryExtractIpcFrame(pc.rx_buffer, json_text);
                if (ext == core::IpcFrameExtractStatus::NeedMoreData) {
                    if (peer_closed || (rev & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                        erase_indices.push_back(i);
                    }
                    continue;
                }
                if (ext == core::IpcFrameExtractStatus::InvalidFrame) {
                    erase_indices.push_back(i);
                    continue;
                }

                core::ParsedIpcRequest req;
                std::string parse_err;
                if (core::ParseIpcRequestJson(json_text, req, parse_err) != core::ErrorCode::Ok ||
                    !req.is_auth ||
                    !core::ConstantTimeHexTokenEquals(auth_token_hex_, req.token)) {
                    // Reject forged/missing/non-auth first frame immediately without
                    // disturbing any currently authenticated client.
                    erase_indices.push_back(i);
                    continue;
                }

                // Auth succeeded: promote to active client!
                if (active_client.sock != static_cast<uintptr_t>(INVALID_SOCKET)) {
                    drop_active_client();
                }
                append_frame(pc,
                             core::SerializeAuthResponseJson(true, req.request_id, "authenticated"));
                active_client = std::move(pc);
                erase_indices.push_back(i);
                promoted = true;

                {
                    std::lock_guard<std::mutex> lock(event_mutex_);
                    has_authenticated_client_ = true;
                }
                last_telemetry_us = clock_->NowUs();

                if (!process_authenticated_frames()) {
                    drop_active_client();
                } else {
                    drain_outbound_events();
                    FlushClientSend(active_client);
                    if (peer_closed || (rev & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                        drop_active_client();
                    }
                }
            }
            if (!promoted && (rev & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                erase_indices.push_back(i);
            }
        }

        for (auto it = erase_indices.rbegin(); it != erase_indices.rend(); ++it) {
            pending_clients.erase(pending_clients.begin() + static_cast<std::ptrdiff_t>(*it));
        }

        if (shutdown_signaled_.load(std::memory_order_acquire) &&
            active_client.sock == static_cast<uintptr_t>(INVALID_SOCKET) &&
            on_shutdown_requested_) {
            on_shutdown_requested_();
            break;
        }
    }

    pending_clients.clear();
    drop_active_client();
}

void WinIpcServer::FlushClientSend(ClientConnection& client) {
    while (client.sock != static_cast<uintptr_t>(INVALID_SOCKET) &&
           client.tx_offset < client.tx_buffer.size()) {
        const size_t remaining = client.tx_buffer.size() - client.tx_offset;
        const int to_send = static_cast<int>(std::min<size_t>(remaining, 65536U));
        const int sent = ::send(
            ToSocket(client.sock),
            reinterpret_cast<const char*>(client.tx_buffer.data() + client.tx_offset),
            to_send,
            0);
        if (sent > 0) {
            client.tx_offset += static_cast<size_t>(sent);
        } else {
            const int err = ::WSAGetLastError();
            if (err == WSAEWOULDBLOCK) {
                break;
            }
            CloseNativeSocket(client.sock);
            client.tx_buffer.clear();
            client.tx_offset = 0;
            return;
        }
    }
    if (client.tx_offset >= client.tx_buffer.size()) {
        client.tx_buffer.clear();
        client.tx_offset = 0;
    }
}

} // namespace paneshift::platform::windows
