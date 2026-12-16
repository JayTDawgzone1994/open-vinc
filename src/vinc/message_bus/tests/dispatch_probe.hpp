#pragma once

namespace vinc::message_bus::detail {
struct SubscriberCore;

namespace testing {
enum class DispatchPoint { Check, Capture };

// Only the probe Plugin provides this symbol. Both calls precede Bus locks.
void before_dispatch(DispatchPoint point, const SubscriberCore* core);

// A single successful commit on the arming thread loses its wake. Leave
// concurrent Publishers and the dispatcher's route catch-up signals alone.
inline thread_local bool drop_next_publication_wake = false;

// Observed on the coordinator thread only. Tests wait for the real two-way
// setup before exercising handoff with notification suppression enabled.
inline thread_local bool coalescing_active = false;
}
}
