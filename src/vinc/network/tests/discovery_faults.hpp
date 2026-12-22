#pragma once

#include <vinc/osal/socket.hpp>

// Only the isolated discovery failure executable builds this variant of
// transport.cpp. Tests drive one Transport at a time on the owning thread.
namespace vinc::network::testing {
enum class Fault { None, Receiver, Sender, Registration, Send, Receive };
inline Fault pending = Fault::None;

inline bool consume(Fault stage) {
    if (pending != stage) {
        return false;
    }

    pending = Fault::None;
    return true;
}

inline void fail_setup(osal::Socket& socket, Fault stage) {
    if (consume(stage)) {
        (void)socket.close();
    }
}

// Ask OSAL to perform just one operation on an unopened socket. The real
// pair stays live so the test can distinguish retry from permanent teardown.
inline osal::Socket& endpoint(osal::Socket& socket, Fault stage) {
    static osal::Socket closed;
    if (consume(stage)) {
        return closed;
    }

    return socket;
}
}
