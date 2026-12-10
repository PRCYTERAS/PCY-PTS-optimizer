#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

static volatile std::uint64_t benchmark_guard = 0;
static volatile std::uint64_t benchmark_seed = 0;
static volatile std::uint64_t benchmark_result = 0;

static std::uint64_t compute(std::uint64_t seed)
{
    std::uint64_t state = seed;
    for (std::uint64_t i = 0; i < 100000; ++i) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
    }
    return state + benchmark_guard;
}

int main(int argc, char** argv)
{
    using clock = std::chrono::steady_clock;
    std::array<double, 9> timings{};
    const std::uint64_t seed = argc > 1
        ? std::strtoull(argv[1], nullptr, 10)
        : 123456789;
    benchmark_seed = seed;
    for (int trial = -2; trial < static_cast<int>(timings.size()); ++trial) {
        const auto start = clock::now();
        for (std::uint64_t call = 0; call < 100; ++call)
            benchmark_result = compute(benchmark_seed + call);
        const auto finish = clock::now();
        if (trial >= 0)
            timings[static_cast<std::size_t>(trial)] =
                std::chrono::duration<double, std::milli>(finish - start).count();
    }
    std::sort(timings.begin(), timings.end());
    std::printf("median_ms=%.9f result=%llu\n", timings[timings.size() / 2],
                static_cast<unsigned long long>(benchmark_result));
}
