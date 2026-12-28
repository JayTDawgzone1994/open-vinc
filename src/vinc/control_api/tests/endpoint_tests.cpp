#include <vinc/control_api/detail/endpoint.hpp>
#include <vinc/control_api/detail/protocol.hpp>
#include <vinc/osal/socket.hpp>
#include <cstdlib>
#include <iostream>
#include <source_location>

namespace {
using namespace vinc::control_api;
using vinc::CommandObject;
using vinc::CommandValue;

void require(bool condition, const char* reason) {
    if (!condition) {
        std::cerr << reason << '\n';
        std::exit(1);
    }
}

void rejected(std::string_view line, std::string_view reason,
              std::source_location where = std::source_location::current()) {
    const auto parsed = detail::parse(line);
    if (!parsed || !parsed->rejection.contains("error")) {
        std::cerr << "line " << where.line() << ", expected " << reason << " for "
                  << line.size() << " input bytes, got " << (parsed ? "request" : "notification") << '\n';
        std::exit(1);
    }

    const auto& error = std::get<CommandObject>(parsed->rejection.at("error").value);
    const auto& data = std::get<CommandObject>(error.at("data").value);
    if (data.at("reason") != CommandValue(reason)) {
        std::cerr << "line " << where.line() << ", expected " << reason << ", got "
                  << detail::serialize(parsed->rejection) << '\n';
        std::exit(1);
    }
}

void protocol() {
    auto one = detail::parse(R"({"jsonrpc":"2.0","id":"1","method":"s","params":{"a":["",false,"\u4e2d"]}})");
    require(one && one->id == "\"1\"" && one->method == "s", "string ID");
    require(one->params.at("a") == CommandValue(vinc::CommandArray{"", false, "中"}), "lossless arguments");
    auto number = detail::parse(R"({"jsonrpc":"2.0","id":1,"method":"s"})");
    require(number && number->id == "1" && number->params.empty(), "integer ID");
    require(!detail::parse(R"({"jsonrpc":"2.0","method":"app.shutdown"})"), "ignore notifications");

    rejected("[]", "invalid_request");
    rejected("{", "parse_error");
    rejected(std::string("{}\0{}", 5), "parse_error");
    rejected("{\"\xff\":1}", "parse_error");
    rejected(R"({"jsonrpc":"2.0","id":1,"method":"s","params":{"k":0,"\u006b":2}})", "invalid_request");
    rejected(R"({"jsonrpc":"2.0","id":1,"method":"s","extra":true})", "invalid_request");
    rejected(R"({"jsonrpc":"2.0","id":1,"method":"s","params":[]})", "invalid_params");
    rejected(R"({"jsonrpc":"2.0","id":1.0,"method":"s"})", "invalid_request");
    rejected(R"({"jsonrpc":"2.0","id":null,"method":"s"})", "invalid_request");
    rejected(R"({"jsonrpc":"2.0","id":9007199254740992,"method":"s"})", "invalid_request");
    rejected(R"({"jsonrpc":"2.0","id":-9007199254740992,"method":"s"})", "invalid_request");
    rejected(R"({"jsonrpc":"2.0","id":18446744073709551616,"method":"s"})", "invalid_request");
}

void limits() {
    std::string line = R"({"jsonrpc":"2.0","id":1,"method":"ok"})";
    line.resize(detail::request_bytes, ' ');
    require(detail::parse(line)->method == "ok", "64 KiB request");
    rejected(line + " ", "capacity_exceeded");

    const std::string prefix = R"({"jsonrpc":"2.0","id":1,"method":"s","params":{"k":)";
    // Outer request and params are two containers. The scalar consumes the
    // innermost level just like the management command codec.
    std::string nested = "0";
    for (std::size_t i = 3; i < detail::depth_limit; ++i) {
        nested = "[" + nested + "]";
    }
    require(detail::parse(prefix + nested + "}}")->method == "s", "depth boundary");
    rejected(prefix + "[" + nested + "]}}", "capacity_exceeded");
    rejected(std::string(detail::request_bytes, '['), "capacity_exceeded");

    // Six nodes for the request, version, ID, method, params and array.
    std::string array = "[0";
    for (std::size_t i = 7; i < detail::node_limit; ++i) {
        array += ",0";
    }
    require(detail::parse(prefix + array + "]}}")->method == "s", "node boundary");
    rejected(prefix + array + ",0]}}", "capacity_exceeded");

    CommandObject body{{"result", CommandObject{{"min", INT64_MIN}, {"max", UINT64_MAX},
                                               {"safe", 9007199254740991LL}}}};
    auto encoded = detail::respond("7", body);
    require(encoded.find("\"-9223372036854775808\"") != std::string::npos &&
            encoded.find("\"18446744073709551615\"") != std::string::npos &&
            encoded.find("\"safe\":9007199254740991") != std::string::npos, "integer preservation");
    auto fixed = detail::respond("7", {{"result", ""}}).size() - 1;
    std::string value(detail::response_bytes - fixed, 'x');
    require(detail::respond("7", {{"result", value}}).size() == detail::response_bytes + 1, "128 KiB plus LF");
    auto too_big = detail::respond("7", {{"result", value + "x"}});
    require(too_big.contains("internal_error") && !too_big.contains("result"), "no truncated success");
}

void ownership(std::string_view mode) {
    constexpr auto name = "control-alpha";
    if (mode == "recover") {
        require(retire_endpoint(name).has_value(), "recover");
        require(retire_endpoint(name).has_value(), "idempotent recover");
        return;
    }

    detail::EndpointLease lease;
    auto path = lease.reserve(name);
    require(path.has_value(), "reserve alpha");
    auto listener = vinc::osal::Socket::open(vinc::osal::AddressFamily::Local, vinc::osal::SocketType::Stream);
    require(listener && listener->bind(vinc::osal::LocalEndpoint{*path}) && listener->listen(1), "listen");
    require(lease.publish(detail::serialize({{"endpoint", *path}})).has_value(), "publish alpha");
    require(!retire_endpoint(name), "active host protected from premature recovery");
    if (mode == "crash") {
        std::_Exit(0); // Deliberately skip destructors. OS releases the lease lock.
    }

    require(listener->close().has_value() && lease.retire().has_value(), "clean alpha");
    detail::EndpointLease other;
    auto next = other.reserve(name);
    require(next && *next != *path, "distinct replacement endpoint");
    require(other.publish("{}").has_value(), "publish replacement");
    require(lease.retire().has_value() && !retire_endpoint(name), "late old cleanup");
    require(other.retire().has_value(), "retire replacement");
}
}

int main(int argc, char** argv) {
    if (argc == 1) {
        protocol();
        limits();
    } else {
        // Only the isolated test driver may touch an App state root.
        require(argc == 3 && std::string_view(argv[2]) == "--isolated", "missing isolated test home");
        ownership(argv[1]);
    }
    return 0;
}
