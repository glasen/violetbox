// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 Andy Taylor
#include <cstdio>
#include <cstring>

#include "core/log.h"
#include "test.h"

// vb_tests [NAME]: all tests, or those with NAME in their names. vb_tests 2/4:
// every fourth from the second on, so that four parts can run at the same time.
int main(int argc, char** argv) {
    vb::log::set_level(vb::log::Level::Error);
    int run = 0, failed = 0;
    unsigned part = 0, parts = 0, n = 0;
    const bool split = argc > 1 && std::sscanf(argv[1], "%u/%u", &part, &parts) == 2 && parts;
    for (const auto& c : vb::test::registry()) {
        if (split ? n++ % parts + 1 != part : argc > 1 && std::strstr(c.name, argv[1]) == nullptr) continue;
        const int before = vb::test::failures();
        c.fn();
        ++run;
        const bool ok = vb::test::failures() == before;
        if (!ok) ++failed;
        std::printf("[%s] %s\n", ok ? " OK " : "FAIL", c.name);
    }
    std::printf("%d/%d tests passed\n", run - failed, run);
    return failed ? 1 : 0;
}
