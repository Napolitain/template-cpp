#include "permissions.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstdlib>
#include <dirent.h>
#include <iostream>
#include <linux/landlock.h>
#include <netinet/in.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <thread>
#include <unistd.h>

namespace {
bool check_bind(int type, bool expected) {
    const int fd = socket(AF_INET, type, 0);
    if (fd < 0) {
        return false;
    }
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const auto address = std::bit_cast<sockaddr>(local);
    const int result = bind(fd, &address, sizeof(address));
    const bool ok = expected ? result == 0 : (result < 0 && errno == EACCES);
    close(fd);
    return ok;
}

bool compatible_masks() {
    struct Boundary {
        int abi{};
        security::Rights expected;
    };
    constexpr std::array boundaries{
        Boundary{.abi = 0, .expected = {.files = 0, .network = 0}},
        Boundary{.abi = 1, .expected = {.files = 8191, .network = 0}},
        Boundary{.abi = 2, .expected = {.files = 16383, .network = 0}},
        Boundary{.abi = 3, .expected = {.files = 32767, .network = 0}},
        Boundary{.abi = 4, .expected = {.files = 32767, .network = 3}},
        Boundary{.abi = 5, .expected = {.files = 65535, .network = 3}},
        Boundary{.abi = 8, .expected = {.files = 65535, .network = 3}},
        Boundary{.abi = 9, .expected = {.files = 131071, .network = 3}},
        Boundary{.abi = 10, .expected = {.files = 131071, .network = 15}},
        Boundary{.abi = 99, .expected = {.files = 131071, .network = 15}}};
    return std::ranges::all_of(boundaries, [](const Boundary &item) {
        const auto actual = security::policy(item.abi);
        return actual.files == item.expected.files &&
               actual.network == item.expected.network;
    });
}

std::string report(security::CreateRuleset create, const char *diagnostics) {
    setenv("TEMPLATE_SECURITY_DIAGNOSTICS", diagnostics, 1);
    std::ostringstream output;
    auto *saved = std::cerr.rdbuf(output.rdbuf());
    errno = ECANCELED;
    security::restrict_process(create);
    const int error = errno;
    std::cerr.rdbuf(saved);
    if (error != ECANCELED) {
        return "startup changed errno";
    }
    return output.str();
}

bool check_failures() {
    constexpr auto missing = [](const security::Rights *, std::size_t,
                                unsigned int) noexcept {
        errno = ENOSYS;
        return -1;
    };
    constexpr auto full = [](const security::Rights *r, std::size_t size,
                             unsigned int) noexcept {
        if (r == nullptr) {
            return 1;
        }
        errno = size == 8 ? EMFILE : EINVAL;
        return -1;
    };
    // A real descriptor of the wrong kind makes restrict_self fail.
    constexpr auto invalid = [](const security::Rights *r, std::size_t,
                                unsigned int) noexcept {
        return r == nullptr ? 4 : dup(STDOUT_FILENO);
    };
    return report(invalid, "1")
               .starts_with("security: landlock_abi=4 landlock=-") &&
           report(missing, "0").empty() &&
           report(missing, "1")
               .starts_with("security: landlock_abi=-38 landlock=-38 ") &&
           report(full, "1").starts_with(
               "security: landlock_abi=1 landlock=-24 ");
}

int check_permissions() {
    const int abi =
        security::create_ruleset(nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    auto *original = opendir(".");
    if (original == nullptr || !check_bind(SOCK_STREAM, true) ||
        !check_bind(SOCK_DGRAM, true)) {
        return 1;
    }
    closedir(original);
    const long before = process_vm_readv(getpid(), nullptr, 0, nullptr, 0, 0);
    // Descriptor zero is valid. The ruleset must be closed after use.
    close(STDIN_FILENO);
    const auto status = report(security::create_ruleset, "1");
    struct stat info{};
    if (fstat(STDIN_FILENO, &info) == 0 || errno != EBADF) {
        return 7;
    }
    if (abi >= 1 && !status.contains(" landlock=1 ")) {
        return 8;
    }
    auto *directory = opendir(".");
    if (abi >= 1) {
        if (directory != nullptr || errno != EACCES) {
            return 2;
        }
    } else if (directory == nullptr) {
        return 3;
    } else {
        closedir(directory);
    }
#ifdef APP_SECCOMP
    if (socket(AF_INET, SOCK_STREAM, 0) >= 0 || errno != EPERM) {
        return 4;
    }
#else
    if (!check_bind(SOCK_STREAM, abi < 4) ||
        !check_bind(SOCK_DGRAM, abi < 10)) {
        return 4;
    }
#endif
    const long after = process_vm_readv(getpid(), nullptr, 0, nullptr, 0, 0);
#ifdef APP_SECCOMP
    if (before == 0 && (after != -1 || errno != EPERM)) {
        return 5;
    }
#else
    if (before != after) {
        return 5;
    }
#endif
    return 0;
}
} // namespace

int main() {
    if (!compatible_masks()) {
        return 6;
    }
    // Limit only the worker. LLVM can still flush coverage on the main thread.
    int result = 1;
    std::thread worker([&result] { result = check_permissions(); });
    worker.join();
    if (result != 0) {
        return result;
    }
    std::thread failures([&result] { result = check_failures() ? 0 : 9; });
    failures.join();
    return result;
}
