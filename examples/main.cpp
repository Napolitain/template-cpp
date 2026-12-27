#include "template/lib.hpp"

#ifdef __linux__
#include "permissions.hpp"
#endif

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <print>

int main() {
#ifdef __linux__
    security::restrict_process();
#endif
    try {
        std::println("{}", tmpl::greet("world"));
    } catch (const std::exception &e) {
        std::fputs(e.what(), stderr);
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
