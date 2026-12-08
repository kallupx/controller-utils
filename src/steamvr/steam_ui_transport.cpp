#include "steam_ui_transport.h"
#include "input_filter_js.h"
#include "platform/linux/resource.h"
#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/websocket.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace ct::steamui {
namespace http = boost::beast::http;
using boost::asio::ip::tcp;
constexpr size_t max_message = 1024 * 1024;

bool serial_valid(const std::string &serial) {
    return !serial.empty() && serial.size() <= 64 &&
           std::all_of(serial.begin(), serial.end(), [](unsigned char c) {
               return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                      c == '_' || c == '-';
           });
}
std::string websocket_target(json_object *targets, uint16_t port) {
    constexpr char path[] = "/devtools/page/";
    const auto suffix = ":" + std::to_string(port) + path;
    const auto numeric = "ws://127.0.0.1" + suffix;
    const auto named = "ws://localhost" + suffix;
    std::string target;
    for (size_t i = 0, size = json::array_size(targets); i < size; ++i) {
        auto item = json::item(targets, i);
        if (!json_object_is_type(item, json_type_object))
            continue;
        const auto title = json::find(item, "title");
        const auto url = json::find(item, "url");
        if (!json_object_is_type(title, json_type_string) ||
            json::string(title) != "SharedJSContext" ||
            !json_object_is_type(url, json_type_string) ||
            json::string(url).rfind("https://steamloopback.host/", 0) != 0)
            continue;
        if (!target.empty())
            throw std::runtime_error("Steam shared debugger target is ambiguous");
        const auto endpoint = json::find(item, "webSocketDebuggerUrl");
        const auto ws = json_object_is_type(endpoint, json_type_string) ? json::string(endpoint)
                                                                        : std::string();
        const auto &prefix = ws.rfind(numeric, 0) == 0 ? numeric : named;
        if (ws.rfind(prefix, 0) != 0 || !serial_valid(ws.substr(prefix.size())))
            throw std::runtime_error("Steam debugger websocket is not the expected loopback page");
        target = path + ws.substr(prefix.size());
    }
    if (target.empty())
        throw std::runtime_error("Steam SharedJSContext debugger is unavailable");
    return target;
}
json::Value evaluation_result(json_object *message, uint64_t expected) {
    const auto id = json::find(message, "id");
    if (!json_object_is_type(id, json_type_int) || json_object_get_int64(id) < 0 ||
        uint64_t(json_object_get_int64(id)) != expected)
        return {};
    if (json::find(message, "error"))
        throw std::runtime_error("Steam rejected the input filter");
    const auto result = json::field(message, "result");
    if (const auto detail = json::find(result, "exceptionDetails")) {
        const auto exception = json::find(detail, "exception");
        const auto text = exception ? json::find(exception, "description") : nullptr;
        const auto description =
            json_object_is_type(text, json_type_string) ? json::string(text) : std::string();
        throw std::runtime_error("Steam rejected the input filter: " +
                                 description.substr(0, description.find('\n')).substr(0, 200));
    }
    const auto value = json::field(json::field(result, "result"), "value");
    if (!json_object_is_type(value, json_type_object))
        throw std::runtime_error("Steam input filter returned no state");
    return json::Value(json_object_get(value));
}
class Debugger final : public SteamUiConnection {
    boost::asio::io_context io;
    boost::beast::websocket::stream<tcp::socket, false> socket{io};
    boost::beast::flat_buffer message_{max_message};
    uint64_t sequence = 0;
    bool installed_ = false;

    template <class Start> void perform(double deadline, Start start) {
        const auto remaining = deadline - monotonic_time();
        if (remaining <= 0)
            throw std::runtime_error("Steam debugger response timed out");
        std::optional<boost::system::error_code> result;
        io.restart();
        start([&](boost::system::error_code error, auto...) { result = error; });
        io.run_for(std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(remaining)));
        if (!result) {
            boost::system::error_code ignored;
            socket.next_layer().cancel(ignored);
            socket.next_layer().close(ignored);
            io.restart();
            io.run();
            throw std::runtime_error("Steam debugger response timed out");
        }
        if (*result)
            throw std::runtime_error("Steam debugger transport: " + result->message());
    }

    std::string discover(const tcp::endpoint &endpoint, const std::string &host) {
        const double start = monotonic_time();
        auto &stream = socket.next_layer();
        perform(start + .25,
                [&](auto completion) { stream.async_connect(endpoint, std::move(completion)); });
        http::request<http::empty_body> request(http::verb::get, "/json/list", 11);
        request.set(http::field::host, host);
        request.keep_alive(false);
        perform(start + .5, [&](auto completion) {
            http::async_write(stream, request, std::move(completion));
        });
        http::response_parser<http::string_body> parser;
        parser.body_limit(max_message);
        perform(start + .5, [&](auto completion) {
            http::async_read(stream, message_, parser, std::move(completion));
        });
        stream.close();
        message_.consume(message_.size());
        if (parser.get().result() != http::status::ok)
            throw std::runtime_error("Steam debugger HTTP request failed");
        const auto targets = json::parse(parser.get().body(), max_message);
        return websocket_target(targets.get(), endpoint.port());
    }

    json::Value evaluate(const std::string &expression) {
        json::Value params(json_object_new_object());
        json_object_object_add(params.get(), "expression",
                               json_object_new_string(expression.c_str()));
        json_object_object_add(params.get(), "returnByValue", json_object_new_boolean(true));
        json_object_object_add(params.get(), "timeout", json_object_new_int(200));
        json::Value command(json_object_new_object());
        const auto id = ++sequence;
        json_object_object_add(command.get(), "id", json_object_new_uint64(id));
        json_object_object_add(command.get(), "method", json_object_new_string("Runtime.evaluate"));
        json_object_object_add(command.get(), "params", params.release());
        const auto payload = json::encode(command.get());
        const double deadline = monotonic_time() + .25;
        perform(deadline, [&](auto completion) {
            socket.async_write(boost::asio::buffer(payload), std::move(completion));
        });
        std::unique_ptr<json_tokener, decltype(&json_tokener_free)> parser(json_tokener_new(),
                                                                           json_tokener_free);
        if (!parser)
            throw std::bad_alloc();
        json_tokener_set_flags(parser.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
        while (monotonic_time() < deadline) {
            perform(deadline,
                    [&](auto completion) { socket.async_read(message_, std::move(completion)); });
            if (!socket.got_text())
                throw std::runtime_error("Invalid Steam debugger websocket message");
            const auto bytes = message_.data();
            json::Value reply(json_tokener_parse_ex(parser.get(),
                                                    static_cast<const char *>(bytes.data()),
                                                    static_cast<int>(bytes.size())));
            message_.consume(message_.size());
            if (!reply || json_tokener_get_error(parser.get()) != json_tokener_success ||
                json_tokener_get_parse_end(parser.get()) != bytes.size())
                throw std::runtime_error("Invalid Steam debugger JSON message");
            auto value = evaluation_result(reply.get(), id);
            if (value)
                return value;
            json_tokener_reset(parser.get());
        }
        throw std::runtime_error("Steam debugger response timed out");
    }

  public:
    explicit Debugger(uint16_t port) {
        const tcp::endpoint endpoint(boost::asio::ip::address_v4::loopback(), port);
        const auto host = "127.0.0.1:" + std::to_string(port);
        const auto target = discover(endpoint, host);
        const double deadline = monotonic_time() + .5;
        perform(deadline, [&](auto completion) {
            socket.next_layer().async_connect(endpoint, std::move(completion));
        });
        socket.next_layer().set_option(tcp::no_delay(true));
        perform(deadline, [&](auto completion) {
            socket.async_handshake(host, target, std::move(completion));
        });
        socket.read_message_max(max_message);
        socket.text(true);
    }

    json::Value renew(const SteamUiRequest &request) override {
        if (!serial_valid(request.serial) || !serial_valid(request.owner) ||
            (request.enabled && request.typing) || request.touches < 0 || request.touches > 3 ||
            (request.action_only && (!request.keyboard || request.enabled)) ||
            (request.system_only && (request.keyboard || request.action_only || request.typing)))
            throw std::invalid_argument("Invalid controller input lease request");
        json::Value config(json_object_new_object());
        json_object_object_add(config.get(), "serial",
                               json_object_new_string(request.serial.c_str()));
        json_object_object_add(config.get(), "owner",
                               json_object_new_string(request.owner.c_str()));
        json_object_object_add(config.get(), "enabled", json_object_new_boolean(request.enabled));
        if (request.keyboard)
            json_object_object_add(config.get(), "keyboard", json_object_new_boolean(true));
        if (request.action_only)
            json_object_object_add(config.get(), "actionOnly", json_object_new_boolean(true));
        if (request.typing)
            json_object_object_add(config.get(), "typing", json_object_new_boolean(true));
        json_object_object_add(config.get(), "touches", json_object_new_int(request.touches));
        json_object_object_add(config.get(), "held", json_object_new_boolean(request.held));
        if (request.system_only) {
            json_object_object_add(config.get(), "systemOnly", json_object_new_boolean(true));
            json_object_object_add(config.get(), "tap", json_object_new_uint64(request.tap));
        }
        const auto args = "(" + json::encode(config.get()) + ")";
        if (installed_) {
            auto result =
                evaluate("typeof globalThis.__ctFilter===\"function\"?globalThis.__ctFilter" +
                         args + ":{\"__ct_missing\":true}");
            const auto missing = json::find(result.get(), "__ct_missing");
            if (!missing || !json::boolean(missing))
                return result;
            installed_ = false;
        }
        auto result = evaluate("(" + std::string(input_filter_source) + ")" + args);
        installed_ = true;
        return result;
    }
};
} // namespace ct::steamui

namespace ct {
std::unique_ptr<SteamUiConnection> connect_steam_ui(uint16_t port) {
    return std::make_unique<steamui::Debugger>(port);
}
} // namespace ct
