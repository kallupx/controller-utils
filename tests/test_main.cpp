#include "test_harness.h"
#include <iostream>
#include <string_view>

int child_process_helper(const std::string &) __attribute__((weak));

int main(int argc, char **argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--helper" && child_process_helper)
        return child_process_helper(argv[2]);
    if (argc == 2 && std::string_view(argv[1]) == "--guard-cursor-width") {
        std::string line;
        while (std::getline(std::cin, line)) {
        }
        return 0;
    }

    std::string_view filter;
    const bool list = argc == 2 && std::string_view(argv[1]) == "--list";
    if (argc == 3 && std::string_view(argv[1]) == "--filter")
        filter = argv[2];
    else if (argc != 1 && !list) {
        std::cerr << "Usage: " << argv[0] << " [--list | --filter substring]\n";
        return 2;
    }

    size_t passed = 0, failed = 0;
    for (const auto &test : ct::test::tests()) {
        if (list) {
            std::cout << test.name << '\n';
            continue;
        }
        if (std::string_view(test.name).find(filter) == std::string_view::npos)
            continue;
        try {
            test.run();
            ++passed;
        } catch (const ct::test::Failure &error) {
            ++failed;
            std::cerr << test.name << ": " << error.message << '\n';
        } catch (const std::exception &error) {
            ++failed;
            std::cerr << test.name << ": " << error.what() << '\n';
        } catch (...) {
            ++failed;
            std::cerr << test.name << ": unknown exception\n";
        }
    }
    if (list)
        return 0;
    if (ct::test::cleanup)
        ct::test::cleanup();
    if (passed + failed == 0) {
        std::cerr << "No tests match " << filter << '\n';
        return 2;
    }
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed != 0;
}
