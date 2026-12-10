#include <stdint.h>

struct Result {
    int value;
};

int main(void)
{
    _Static_assert(sizeof(int) >= 2, "int must be at least 16 bits");
    struct Result result = { .value = INT32_C(7) };
    return result.value == 7 ? 7 : 42;
}
