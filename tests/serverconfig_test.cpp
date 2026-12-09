// serverconfig.h: an admin's frostserver.yaml is replaced only when it names an older version.
#include <cstdio>

#include "../src/serverconfig.h"

static int g_failures = 0;
#define CHECK(cond, what)                                   \
    do {                                                    \
        if (!(cond)) { ++g_failures; printf("FAIL: %s\n", what); } \
    } while (0)

int main() {
    using namespace serverconfig;
    CHECK(HeaderVersion("# frostserver v1\n") == 1, "the current header");
    CHECK(HeaderVersion("\xEF\xBB\xBF# frostserver v1\r\n") == 1, "saved by Notepad with a BOM");
    CHECK(!NeedsRewrite("\xEF\xBB\xBF# frostserver v1\r\n"), "a BOM does not reset the config");
    CHECK(!NeedsRewrite("# my server, do not touch\n"), "an edited header is the admin's");
    CHECK(!NeedsRewrite("port: 54210\n"), "no header at all is the admin's");
    CHECK(!NeedsRewrite(""), "an empty first line is the admin's");
    CHECK(NeedsRewrite("# frostserver v0\n"), "an older version is rewritten");
    CHECK(!NeedsRewrite("# frostserver v2\n"), "a newer version is left alone");
    CHECK(StripBom("\xEF\xBB\xBFport: 1") == "port: 1", "a BOM before the first key is dropped");
    if (g_failures) return 1;
    printf("serverconfig: all checks passed\n");
    return 0;
}
