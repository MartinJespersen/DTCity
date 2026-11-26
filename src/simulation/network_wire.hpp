#pragma once

// Isolate FlatBuffers from base-layer and Windows macros while parsing its
// headers, then restore the application's macro definitions.
#pragma push_macro("AlignOf")
#pragma push_macro("Swap")
#pragma push_macro("min")
#pragma push_macro("max")
#undef AlignOf
#undef Swap
#undef min
#undef max
#include "simulation/network_snapshot_generated.h"
#pragma pop_macro("max")
#pragma pop_macro("min")
#pragma pop_macro("Swap")
#pragma pop_macro("AlignOf")
