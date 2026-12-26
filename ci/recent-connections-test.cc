// Standalone test of the production history policy; no Qt/network dependencies.
#include "client/recent_connections.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <iostream>

int main()
{
    using namespace client;
    RecentConnections entries;
    const auto a = recentRouterScope("router.example", 8060, "operator");
    const auto b = recentRouterScope("other.example", 8060, "operator");
    RecentConnection first{a, "42", "Admin", false};
    rememberRecentConnection(&entries, first);
    rememberRecentConnection(&entries, {a, "42", "user", false});
    rememberRecentConnection(&entries, {b, "42", "Admin", false});
    assert(entries.size() == 3); // Same ID on another Router/account stays distinct.
    rememberRecentConnection(&entries, first);
    assert(entries.size() == 3 && entries.front().scope == b);
    removeRecentConnection(&entries, first);
    assert(entries.size() == 2 && entries.front().scope == b);
    entries.clear();
    for (int i = 0; i != 50; ++i)
        rememberRecentConnection(&entries, {a, std::to_string(i + 1), "user", false});
    assert(entries.size() == 50 && entries.front().address == "50" && entries.back().address == "1");
    assert(!rememberRecentConnection(&entries, {a, "51", "user", false}));
    const auto before = entries;
    rememberRecentConnection(&entries, {a, "", "user", false});
    rememberRecentConnection(&entries, {a, "42\n", "user", false});
    rememberRecentConnection(&entries, {a, "42", "user", true});
    assert(entries == before);
    entries.pop_back();
    rememberRecentConnection(&entries, {a, "42", "", true});
    assert(entries.front().one_time_password && entries.front().username.empty());
    assert(a != b);
    assert(a != recentRouterScope("router.example", 8061, "operator"));
    assert(a != recentRouterScope("router.example", 8060, "other"));
    std::cout << "Recent connection policy: passed\n";
}
