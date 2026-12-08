#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <limits>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>
#ifdef __linux__
#include <cerrno>
#include <sched.h>
#endif

namespace microbench::fiber_affinity {

// Order is significant: entry i is the CPU for scheduler/carrier i.
inline std::vector<uint32_t> select_cpus(const std::string& specification, size_t carriers,
                                        const std::vector<uint32_t>& allowed) {
    if (!carriers || carriers > allowed.size())
        throw std::invalid_argument("carrier count exceeds the available CPUs or is zero");
    std::vector<uint32_t> result;
    if (specification.empty()) {
        result.resize(carriers);
        std::iota(result.begin(), result.end(), 0);
    } else {
        size_t offset = 0;
        const auto number = [](const std::string& text) {
            uint32_t value = 0;
            auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
            if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()
                || value > static_cast<uint32_t>(std::numeric_limits<int>::max()))
                throw std::invalid_argument("CPU list must contain nonnegative IDs or inclusive ranges, e.g. 16-31 or 16,18,20-23");
            return value;
        };
        while (offset <= specification.size()) {
            const auto comma = specification.find(',', offset);
            auto token = specification.substr(offset, comma - offset);
            const auto begin = token.find_first_not_of(" \t");
            if (begin == std::string::npos) throw std::invalid_argument("empty entry in CPU list");
            token = token.substr(begin, token.find_last_not_of(" \t") - begin + 1);
            const auto dash = token.find('-');
            const auto first = number(token.substr(0, dash));
            const auto last = dash == std::string::npos ? first : number(token.substr(dash + 1));
            if (last < first) throw std::invalid_argument("CPU ranges must be ascending");
            if (static_cast<uint64_t>(last) - first + 1 > carriers - result.size())
                throw std::invalid_argument("CPU list must contain exactly one CPU per carrier");
            for (uint32_t cpu = first; cpu <= last; ++cpu) result.push_back(cpu);
            if (comma == std::string::npos) break;
            offset = comma + 1;
        }
    }
    if (result.size() != carriers)
        throw std::invalid_argument("CPU list must contain exactly one CPU per carrier");
    auto sorted = result;
    std::sort(sorted.begin(), sorted.end());
    if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end())
        throw std::invalid_argument("duplicate CPU IDs are not allowed");
    for (auto cpu : result) {
        if (std::find(allowed.begin(), allowed.end(), cpu) == allowed.end())
            throw std::invalid_argument("CPU " + std::to_string(cpu) + " is outside the process affinity mask");
    }
    return result;
}

inline std::vector<uint32_t> allowed_cpus() {
#ifdef __linux__
    // A dynamic mask also supports hosts whose CPU IDs exceed CPU_SETSIZE.
    for (size_t bits = CPU_SETSIZE;; bits *= 2) {
        const auto release = [](cpu_set_t* mask) { CPU_FREE(mask); };
        std::unique_ptr<cpu_set_t, decltype(release)> mask(CPU_ALLOC(bits), release);
        if (!mask) throw std::bad_alloc();
        const auto bytes = CPU_ALLOC_SIZE(bits);
        if (sched_getaffinity(0, bytes, mask.get()) == 0) {
            std::vector<uint32_t> cpus;
            for (size_t cpu = 0; cpu < bits; ++cpu)
                if (CPU_ISSET_S(cpu, bytes, mask.get())) cpus.push_back(cpu);
            return cpus;
        }
        if (errno != EINVAL || bits > std::numeric_limits<int>::max() / 2)
            throw std::system_error(errno, std::generic_category(), "sched_getaffinity");
    }
#else
    throw std::runtime_error("CPU selection requires Linux");
#endif
}

} // namespace microbench::fiber_affinity
