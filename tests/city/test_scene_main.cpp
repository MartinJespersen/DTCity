#define DOCTEST_CONFIG_IMPLEMENT
#include "core_inc.hpp"
#pragma push_macro("min")
#pragma push_macro("max")
#undef min
#undef max
#include "third_party/doctest/doctest.h"
#pragma pop_macro("max")
#pragma pop_macro("min")
#include "base/base_inc.cpp"
#include "async/thread_pool.cpp"
#include "async/async_error.cpp"
#include "async/async_http.cpp"
#include "../base/test_pool_lifetime.cpp"
#include "test_road.cpp"
#include "../cesium/test_raster_overlay.cpp"
#include "../cesium/test_tile_road_state.cpp"

int
App(int argc, char** argv)
{
    return doctest::Context(argc, argv).run();
}
