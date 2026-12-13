// liblsx 0.8.0 can only filter by source file. Allow named cases as well,
// without relying on a newer test runner or passing empty selections as green.
#include "test_framework.h"

int main(int argc, char** argv)
{
    auto& tests = lsx_test::registry();
    std::vector<std::string> include, exclude;
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg.rfind("--exclude=", 0) == 0) exclude.push_back(arg.substr(10));
        else include.push_back(arg);
    }
    const auto matches = [](const lsx_test::TestCase& test, const std::string& name) {
        return test.source == name || test.suite + "." + test.name == name;
    };
    for (const auto& name : include) {
        if (std::none_of(tests.begin(), tests.end(), [&](const auto& test) { return matches(test, name); })) {
            std::fprintf(stderr, "Unknown test: %s\n", name.c_str());
            return 2;
        }
    }
    // A stale --exclude= name would silently re-enable a test the build meant to skip.
    for (const auto& name : exclude) {
        if (std::none_of(tests.begin(), tests.end(), [&](const auto& test) { return matches(test, name); })) {
            std::fprintf(stderr, "Unknown excluded test: %s\n", name.c_str());
            return 2;
        }
    }
    tests.erase(std::remove_if(tests.begin(), tests.end(), [&](const auto& test) {
        auto selected = [&](const auto& name) { return matches(test, name); };
        return (!include.empty() && std::none_of(include.begin(), include.end(), selected))
            || std::any_of(exclude.begin(), exclude.end(), selected);
    }), tests.end());
    return tests.empty() ? 2 : lsx_test::run_all();
}
