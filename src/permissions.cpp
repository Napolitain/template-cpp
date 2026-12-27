#include "permissions.hpp"

#include <cerrno>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <linux/landlock.h>
#include <string_view>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifdef APP_SECCOMP
#include <array>
#include <seccomp.h>
#endif

namespace {
// Keep control flow identical between generating and consuming PGO data.
#ifdef APP_WRITE_PROFILES
const volatile bool write_profiles = true;
#else
const volatile bool write_profiles = false;
#endif

} // namespace

security::Rights security::policy(int abi) noexcept {
    Rights rights;
    // A greeting needs inherited output only. No path or port exceptions.
    if (abi < 1) {
        return rights;
    }
    if (!write_profiles) {
        rights.files = (LANDLOCK_ACCESS_FS_MAKE_SYM << 1) - 1;
        if (abi >= 2) {
            rights.files |= 1ULL << 13; // REFER
        }
        if (abi >= 3) {
            rights.files |= 1ULL << 14; // TRUNCATE
        }
        if (abi >= 5) {
            rights.files |= 1ULL << 15; // IOCTL_DEV
        }
        if (abi >= 9) {
            rights.files |= 1ULL << 16; // RESOLVE_UNIX
        }
    }
    if (abi >= 4) {
        rights.network = 3; // TCP bind and connect
    }
    if (abi >= 10) {
        rights.network |= 12; // UDP bind and connect/send
    }
    return rights;
}

int security::create_ruleset(const Rights *rights, std::size_t size,
                             unsigned int flags) noexcept {
    return static_cast<int>(std::invoke(::syscall, SYS_landlock_create_ruleset,
                                        rights, size, flags));
}

namespace {
int install_landlock(int abi, security::CreateRuleset create) {
    if (abi < 1) {
        return abi;
    }
    const auto rights = security::policy(abi);
    const auto size = abi >= 4 ? sizeof(rights) : sizeof(rights.files);
    const int fd = create(&rights, size, 0U);
    if (fd < 0) {
        return -errno;
    }
    // Add any narrowly scoped path or port rules here before restriction.
    const bool success =
        std::invoke(::prctl, PR_SET_NO_NEW_PRIVS, 1UL, 0UL, 0UL, 0UL) == 0 &&
        std::invoke(::syscall, SYS_landlock_restrict_self, fd, 0U) == 0;
    const int result = success ? 1 : -errno;
    close(fd);
    return result;
}

int install_seccomp() {
#ifdef APP_SECCOMP
    constexpr std::array blocked{SCMP_SYS(ptrace),
                                 SCMP_SYS(bpf),
                                 SCMP_SYS(perf_event_open),
                                 SCMP_SYS(process_vm_readv),
                                 SCMP_SYS(process_vm_writev),
                                 SCMP_SYS(pidfd_getfd),
                                 SCMP_SYS(socket),
                                 SCMP_SYS(socketpair),
                                 SCMP_SYS(connect),
                                 SCMP_SYS(io_uring_setup),
                                 SCMP_SYS(execve),
                                 SCMP_SYS(execveat)};
    auto *filter = seccomp_init(SCMP_ACT_ALLOW);
    if (filter == nullptr) {
        return -ENOMEM;
    }
    int result = 0;
    for (const int number : blocked) {
        result = seccomp_rule_add_array(filter, SCMP_ACT_ERRNO(EPERM), number,
                                        0, nullptr);
        if (result != 0) {
            break;
        }
    }
    if (result == 0) {
        result = seccomp_load(filter);
    }
    seccomp_release(filter);
    return result == 0 ? 1 : result;
#else
    return 0;
#endif
}
} // namespace

void security::restrict_process(CreateRuleset create) noexcept {
    const int saved = errno;
    int abi = create(nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi == -1) {
        abi = -errno;
    }
    const int landlock = install_landlock(abi, create);
    const int seccomp = install_seccomp();
    const char *diagnostics = std::getenv("TEMPLATE_SECURITY_DIAGNOSTICS");
    if (diagnostics != nullptr && std::string_view(diagnostics) == "1") {
        std::cerr << "security: landlock_abi=" << abi
                  << " landlock=" << landlock << " seccomp=" << seccomp << '\n';
    }
    errno = saved;
}
