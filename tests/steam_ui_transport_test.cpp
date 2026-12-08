#include "test_harness.h"
#include "platform/linux/resource.h"
#include "steamvr/steam_ui_transport.h"
#include <arpa/inet.h>
#include <chrono>
#include <openssl/evp.h>
#include <string_view>
#include <sys/socket.h>
#include <thread>

namespace {
using ct::FileDescriptor;
namespace j = ct::json;
using Steady = std::chrono::steady_clock;

enum class Mode {
    Normal,
    Fragmented,
    Large,
    BadHandshake,
    Binary,
    Close,
    Oversized,
    StalledReply,
    StalledHandshake,
    External,
    Reload,
    HttpFailure,
    OversizedHttp,
    StalledHttp,
    InvalidUtf8
};

void timeout(int fd) {
    const timeval limit{1, 0};
    CHECK(setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) == 0);
    CHECK(setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit)) == 0);
}
void write_all(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        const auto count = send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        CHECK(count > 0);
        bytes.remove_prefix(size_t(count));
    }
}
std::string read_exact(int fd, size_t count) {
    std::string bytes(count, '\0');
    if (count)
        CHECK(recv(fd, bytes.data(), count, MSG_WAITALL) == ssize_t(count));
    return bytes;
}
std::string http_request(int fd) {
    std::string request;
    while (request.size() < 4096) {
        request += read_exact(fd, 1);
        if (request.size() >= 4 && request.compare(request.size() - 4, 4, "\r\n\r\n") == 0)
            return request;
    }
    throw std::runtime_error("HTTP request exceeded limit");
}
std::string accept_key(const std::string &request) {
    constexpr std::string_view header = "\r\nSec-WebSocket-Key: ";
    auto begin = request.find(header);
    CHECK(begin != std::string::npos);
    begin += header.size();
    CHECK_EQ(request.find("\r\n", begin), begin + 24);
    const auto key = request.substr(begin, 24) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char digest[EVP_MAX_MD_SIZE], encoded[EVP_MAX_MD_SIZE * 2];
    unsigned size;
    CHECK(EVP_Digest(key.data(), key.size(), digest, &size, EVP_sha1(), nullptr) == 1);
    const auto length = EVP_EncodeBlock(encoded, digest, int(size));
    return {reinterpret_cast<const char *>(encoded), size_t(length)};
}
std::string frame_header(unsigned first, size_t size) {
    std::string frame(1, char(first));
    if (size < 126)
        return frame + char(size);
    const unsigned length_bytes = size <= 65535 ? 2 : 8;
    frame += char(length_bytes == 2 ? 126 : 127);
    for (unsigned i = length_bytes; i > 0; --i)
        frame += char(uint64_t(size) >> (8 * (i - 1)));
    return frame;
}
std::string frame(unsigned first, const std::string &payload) {
    return frame_header(first, payload.size()) + payload;
}
std::pair<unsigned, std::string> client_frame(int fd) {
    const auto header = read_exact(fd, 2);
    CHECK(header[1] & 0x80);
    uint64_t size = header[1] & 127;
    if (size >= 126) {
        const auto length = read_exact(fd, size == 126 ? 2 : 8);
        size = 0;
        for (unsigned char byte : length)
            size = size * 256 + byte;
    }
    CHECK(size <= 1024 * 1024);
    const auto mask = read_exact(fd, 4);
    auto payload = read_exact(fd, size);
    for (size_t i = 0; i < payload.size(); ++i)
        payload[i] ^= mask[i % 4];
    return {uint8_t(header[0]), std::move(payload)};
}
void peer_closed(int fd) {
    char byte;
    CHECK(recv(fd, &byte, 1, 0) == 0);
}

void serve(int listener, uint16_t port, Mode mode, unsigned connections, unsigned requests) {
    const auto accept_client = [&] {
        FileDescriptor client(accept4(listener, nullptr, nullptr, SOCK_CLOEXEC));
        CHECK(client);
        timeout(client.get());
        return client;
    };
    for (unsigned i = 0; i < connections; ++i) {
        {
            auto client = accept_client();
            const auto http = http_request(client.get());
            CHECK(http.find("GET /json/list HTTP/1.1\r\n") == 0);
            CHECK(http.find("\r\nHost: 127.0.0.1:" + std::to_string(port) + "\r\n") !=
                  std::string::npos);
            if (mode == Mode::StalledHttp) {
                peer_closed(client.get());
                return;
            }
            if (mode == Mode::OversizedHttp) {
                write_all(client.get(), "HTTP/1.1 200 OK\r\nContent-Length: 1048577\r\n\r\n");
                peer_closed(client.get());
                return;
            }
            const auto hostname = mode == Mode::External ? "example.com" : "localhost";
            std::string body =
                R"([{"title":"SharedJSContext","url":"https://steamloopback.host/shared","webSocketDebuggerUrl":"ws://)" +
                std::string(hostname) + ":" + std::to_string(port) +
                R"(/devtools/page/TEST1234"}])";
            if (mode == Mode::InvalidUtf8)
                body.insert(body.find("/shared") + 1, 1, char(0xff));
            const std::string status = mode == Mode::HttpFailure ? "302 Found" : "200 OK";
            write_all(client.get(), "HTTP/1.1 " + status + "\r\nContent-Length: " +
                                        std::to_string(body.size()) + "\r\n\r\n" + body);
        }
        if (mode == Mode::External || mode == Mode::HttpFailure || mode == Mode::InvalidUtf8)
            return;

        const auto client = accept_client();
        const auto fd = client.get();
        const auto handshake = http_request(fd);
        CHECK(handshake.find("GET /devtools/page/TEST1234 HTTP/1.1\r\n") == 0);
        CHECK(handshake.find("\r\nSec-WebSocket-Version: 13\r\n") != std::string::npos);
        if (mode == Mode::StalledHandshake) {
            peer_closed(fd);
            return;
        }
        write_all(fd, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                      "Connection: Upgrade\r\nSec-WebSocket-Accept: " +
                          (mode == Mode::BadHandshake ? "wrong" : accept_key(handshake)) +
                          "\r\n\r\n");
        if (mode == Mode::BadHandshake) {
            peer_closed(fd);
            return;
        }

        const unsigned calls = requests + (mode == Mode::Reload);
        for (unsigned id = 1; id <= calls; ++id) {
            auto [type, message] = client_frame(fd);
            CHECK_EQ(type & 0x7fu, 1u);
            while (!(type & 0x80u)) {
                auto [next, data] = client_frame(fd);
                CHECK_EQ(next & 0x7fu, 0u);
                type = next;
                message += data;
                CHECK(message.size() <= 1024 * 1024);
            }
            const auto request = j::parse(message);
            CHECK_EQ(j::integer(j::field(request.get(), "id")), id);
            CHECK_EQ(j::string(j::field(request.get(), "method")), "Runtime.evaluate");
            if (mode == Mode::Reload) {
                const auto params = j::field(request.get(), "params");
                const auto expression = j::string(j::field(params, "expression"));
                if (id == 1 || id == 4) {
                    CHECK(message.size() > 10000);
                    CHECK(expression.find("function controllerutilsInputFilterV2") !=
                          std::string::npos);
                } else {
                    CHECK(message.size() < 1024);
                    CHECK(expression.find("globalThis.__ctFilter(") != std::string::npos);
                    CHECK(expression.find(R"({"__ct_missing":true})") != std::string::npos);
                }
            }
            if (mode == Mode::StalledReply) {
                peer_closed(fd);
                return;
            }
            if (mode == Mode::Close || mode == Mode::Oversized) {
                write_all(fd, mode == Mode::Close ? frame(0x88, "")
                                                  : frame_header(0x81, 1024 * 1024 + 1));
                CHECK_EQ(client_frame(fd).first, 0x88u);
                return;
            }

            std::string value = mode == Mode::Reload && id == 3
                                    ? R"({"__ct_missing":true})"
                                    : R"({"active":true,"serial":"TEST1234","index":3})";
            if (mode == Mode::Large)
                value.insert(value.size() - 1, ",\"padding\":\"" + std::string(70000, 'x') + '"');
            const auto reply = "{\"id\":" + std::to_string(id) +
                               R"(,"result":{"result":{"value":)" + value + "}}}";
            if (mode == Mode::Fragmented) {
                write_all(fd, frame(0x81, R"({"method":"notification"})") +
                                  frame(0x01, reply.substr(0, 20)) + frame(0x89, "ping") +
                                  frame(0x80, reply.substr(20)));
                const auto pong = client_frame(fd);
                CHECK_EQ(pong.first, 0x8au);
                CHECK_EQ(pong.second, "ping");
            } else {
                write_all(fd, frame(mode == Mode::Binary ? 0x82 : 0x81, reply));
            }
        }
        peer_closed(fd);
    }
}

void run_transport(Mode mode, unsigned connections, unsigned requests,
                   const char *error = nullptr) {
    const auto before = ct::test::fd_count();
    {
        const FileDescriptor listener(socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0));
        CHECK(listener);
        timeout(listener.get());
        sockaddr_in endpoint{};
        endpoint.sin_family = AF_INET;
        endpoint.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(listener.get(), reinterpret_cast<const sockaddr *>(&endpoint),
                   sizeof(endpoint)) == 0);
        CHECK(listen(listener.get(), 1) == 0);
        socklen_t size = sizeof(endpoint);
        CHECK(getsockname(listener.get(), reinterpret_cast<sockaddr *>(&endpoint), &size) == 0);
        const auto port = ntohs(endpoint.sin_port);

        std::exception_ptr server_error;
        std::thread server([&] {
            try {
                serve(listener.get(), port, mode, connections, requests);
            } catch (...) {
                server_error = std::current_exception();
            }
        });
        const auto start = Steady::now();
        std::exception_ptr client_error;
        try {
            for (unsigned i = 0; i < connections; ++i) {
                auto client = ct::connect_steam_ui(port);
                ct::SteamUiRequest request{"TEST1234", "OWNER"};
                request.enabled = true;
                for (unsigned n = 0; n < requests; ++n) {
                    const auto reply = client->renew(request);
                    CHECK_EQ(j::string(j::field(reply.get(), "serial")), "TEST1234");
                    CHECK_EQ(j::integer(j::field(reply.get(), "index")), 3);
                    CHECK(j::boolean(j::field(reply.get(), "active")));
                    if (mode == Mode::Large)
                        CHECK_EQ(j::string(j::field(reply.get(), "padding")).size(), 70000u);
                }
            }
        } catch (...) {
            client_error = std::current_exception();
        }
        const auto elapsed = Steady::now() - start;
        server.join();
        if (server_error)
            std::rethrow_exception(server_error);
        if (!error && client_error)
            std::rethrow_exception(client_error);
        if (error) {
            CHECK(client_error);
            try {
                std::rethrow_exception(client_error);
            } catch (const std::exception &failure) {
                CHECK(std::string_view(failure.what()).find(error) != std::string_view::npos);
            }
        }
        if (mode == Mode::StalledReply || mode == Mode::StalledHandshake ||
            mode == Mode::StalledHttp)
            CHECK(elapsed < std::chrono::milliseconds(1500));
    }
    CHECK_EQ(ct::test::fd_count(), before);
}
} // namespace

TEST(steam_ui_transport, repeated_connections_release_descriptors) {
    run_transport(Mode::Normal, 5, 3);
}
TEST(steam_ui_transport, fragmentation_ping_notifications_and_large_frames) {
    run_transport(Mode::Fragmented, 1, 2);
    run_transport(Mode::Large, 1, 2);
}
TEST(steam_ui_transport, rejects_invalid_handshake_and_frames) {
    run_transport(Mode::BadHandshake, 1, 1, "Sec-WebSocket-Accept");
    run_transport(Mode::Binary, 1, 1, "Invalid Steam debugger websocket message");
    run_transport(Mode::Close, 1, 1, "closed");
    run_transport(Mode::Oversized, 1, 1, "message exceeded");
}
TEST(steam_ui_transport, bounds_timeouts_and_restricts_discovery_to_loopback) {
    run_transport(Mode::StalledReply, 1, 1, "timed out");
    run_transport(Mode::StalledHandshake, 1, 1, "timed out");
    run_transport(Mode::External, 1, 1, "expected loopback");
}

TEST(steam_ui_transport, reuses_filter_and_reinstalls_after_reload) {
    run_transport(Mode::Reload, 1, 4);
}
TEST(steam_ui_transport, rejects_invalid_discovery_responses) {
    run_transport(Mode::HttpFailure, 1, 1, "HTTP request failed");
    run_transport(Mode::OversizedHttp, 1, 1, "body limit exceeded");
    run_transport(Mode::StalledHttp, 1, 1, "timed out");
    run_transport(Mode::InvalidUtf8, 1, 1, "invalid JSON message");
}
