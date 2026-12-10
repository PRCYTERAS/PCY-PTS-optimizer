int main(void) {
    unsigned long long value = 0x100000000ULL;
    if (value > 0xFFFFFFFFU)
        return 7;
    return 42;
}
