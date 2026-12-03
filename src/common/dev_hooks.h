#pragma once

#include <cstdlib>

// Test-only environment switches (BLACK_*_TEST_*, warps, scripted look-at,
// integration fixtures) change what a match does. A build configured with
// -DBLACK_DEV_HOOKS=OFF ignores them, so a tester's environment cannot alter
// a session. Diagnostics that only log stay on std::getenv.
#ifndef BLACK_DEV_HOOKS
#define BLACK_DEV_HOOKS 1
#endif

namespace dev {
inline const char* Env(const char* name) {
#if BLACK_DEV_HOOKS
    return std::getenv(name);
#else
    (void)name;
    return nullptr;
#endif
}
}  // namespace dev
