#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

static volatile std::uint64_t benchmark_guard = 0;
static volatile std::uint32_t benchmark_salt = 0;
static volatile std::uint64_t benchmark_output = 0;

static std::uint64_t compute(const std::uint32_t* values, std::size_t count)
{
    std::uint64_t sum = 0;
    const std::uint32_t salt = benchmark_salt;
    for (std::size_t i = 0; i < count; ++i) {
        const std::uint64_t value = values[i] ^ salt;
        sum += value * value + value * 7 + value * 13 + value * 17 +
            value * 19 + value * 23 + value * 29 + value * 31;
    }
    return sum + benchmark_guard;
}

int main()
{
    using clock = std::chrono::steady_clock;
    constexpr std::size_t count = 1u << 20;
    std::vector<std::uint32_t> values(count);
    std::uint32_t state = 123456789;
    for (std::size_t i = 0; i < count; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        values[i] = state;
    }

    std::array<double, 9> timings{};
    for (int trial = -2; trial < static_cast<int>(timings.size()); ++trial) {
        const auto start = clock::now();
        for (int repeat = 0; repeat < 4; ++repeat)
            benchmark_output = compute(values.data(), values.size());
        const auto finish = clock::now();
        if (trial >= 0)
            timings[static_cast<std::size_t>(trial)] =
                std::chrono::duration<double, std::milli>(finish - start).count();
    }
    std::sort(timings.begin(), timings.end());
    std::printf("median_ms=%.6f result=%llu\n", timings[timings.size() / 2],
                static_cast<unsigned long long>(benchmark_output));
}
