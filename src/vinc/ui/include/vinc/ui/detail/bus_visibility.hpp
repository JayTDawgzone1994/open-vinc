#pragma once

#include <vinc/contract.hpp>
#include <vinc/message_bus/message_bus.hpp>
#include <vinc/ui/detail/query.hpp>

namespace vinc::ui::detail {
// Only the Module adapter depends on the Bus. Both HTTP views use the same
// registration filter without teaching the server about the Bus protocol.
inline message_bus::TopicVisibility bus_visibility(QueryVisibility visibility) {
    switch (visibility) {
    case QueryVisibility::All:
        return message_bus::TopicVisibility::All;
    case QueryVisibility::Subscribed:
        return message_bus::TopicVisibility::Subscribed;
    case QueryVisibility::InUse:
        return message_bus::TopicVisibility::InUse;
    }
    contract_violation("Invalid UI query visibility");
}
}
