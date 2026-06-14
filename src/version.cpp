#include "lob/version.hpp"

// Placeholder translation unit so the static library has an object to compile.
// Engine implementation will live in src/ alongside this file.

namespace lob {

int version_code() {
    return version_major * 10000 + version_minor * 100 + version_patch;
}

}  // namespace lob
