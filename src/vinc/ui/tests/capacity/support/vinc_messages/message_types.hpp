#pragma once

namespace vinc::message {
// No typed messages: exercise unknown-schema lookup without generated fixtures.
template<class Visitor> void visit_types(Visitor&&) {}
}
