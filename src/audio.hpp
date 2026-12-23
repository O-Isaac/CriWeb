#pragma once
#include <nanobind/nanobind.h>

namespace criweb {

/// Adds AudioStream and its exceptions to the Python module.
void register_audio(nanobind::module_& m);

} // namespace criweb
