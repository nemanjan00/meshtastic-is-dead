// Minimal Arduino.h shim for the Linux build. hackmesh's portable headers
// (e.g. meshcrypto.h) include <Arduino.h> only for the integer/size types; on
// Linux we satisfy that with the C++ standard headers. No Arduino runtime.
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
