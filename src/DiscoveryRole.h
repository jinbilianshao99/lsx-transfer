#pragma once

#include <string>

namespace lsx::transfer {

// A UI hint for the CLI discovery probe, never evidence of authenticated identity.
inline bool isDiscoveryProbe(const std::string& id)
{
    return id.size() == 38 && id.compare(0, 6, "probe-") == 0 &&
           id.find_first_not_of("0123456789abcdefABCDEF", 6) == std::string::npos;
}

} // namespace lsx::transfer
