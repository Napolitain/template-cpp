#pragma once

#include <cstddef>
#include <cstdint>

namespace security {
// Stable prefix of landlock_ruleset_attr, including on older build hosts.
struct Rights {
    std::uint64_t files{};
    std::uint64_t network{};
};

// Keep only rights supported by the running ABI.
Rights policy(int abi) noexcept;

using CreateRuleset = int (*)(const Rights *, std::size_t,
                              unsigned int) noexcept;
int create_ruleset(const Rights *rights, std::size_t size,
                   unsigned int flags) noexcept;

// Call before starting workers. Installed restrictions cannot be undone.
void restrict_process(CreateRuleset create = create_ruleset) noexcept;
} // namespace security
