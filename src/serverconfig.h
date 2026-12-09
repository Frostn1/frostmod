// When FrostServer may rewrite an admin's frostserver.yaml with its defaults.
//
// A rewrite puts the admin's file in a .bak and turns every fix back on, so it happens only when
// the first line names an older config version. A file saved with a UTF-8 BOM, or whose first
// line the admin edited, is the admin's: it is read as it is, never replaced.
//
// Header-only and free of FrostServer's state, so tests/serverconfig_test.cpp checks it.
#pragma once

#include <cstdlib>
#include <cstring>
#include <string>

namespace serverconfig {

constexpr int kVersion = 1;   // "# frostserver v1"

// The line without a leading UTF-8 byte order mark (Notepad adds one).
inline std::string StripBom(const std::string& line) {
    return line.compare(0, 3, "\xEF\xBB\xBF") == 0 ? line.substr(3) : line;
}

// The N of a first line "# frostserver vN" (BOM and surrounding whitespace ignored); -1 when the
// line is anything else.
inline int HeaderVersion(const std::string& firstLine) {
    const std::string s = StripBom(firstLine);
    const size_t a = s.find_first_not_of(" \t\r\n");
    static const char kTag[] = "# frostserver v";
    if (a == std::string::npos || s.compare(a, sizeof(kTag) - 1, kTag) != 0) return -1;
    const char* p = s.c_str() + a + sizeof(kTag) - 1;
    if (*p < '0' || *p > '9') return -1;
    return atoi(p);
}

inline bool NeedsRewrite(const std::string& firstLine) {
    const int v = HeaderVersion(firstLine);
    return v >= 0 && v < kVersion;
}

}  // namespace serverconfig
