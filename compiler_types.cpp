int main() {
    signed char c = -2;
    unsigned char u = 255;
    short s = -32760;
    unsigned short us = 65535;
    long l = 2147483647;
    long long wide = 5000000000LL;
    unsigned long long uw = 5000000000ULL;
    unsigned int max32 = 0xFFFFFFFFU;
    unsigned long long max64 = 0xFFFFFFFFFFFFFFFFULL;
    long long product = wide * 2LL;
    unsigned long long quotient = uw / 2ULL;
    long long remainder = -10LL % 3LL;
    wide += 1LL;
    bool ok = c < 0 && u == 255 && s < 0 && us == 65535 &&
              l > 0 && wide == 5000000001LL && uw == 5000000000ULL &&
              max32 == 4294967295ULL && max64 == 0xFFFFFFFFFFFFFFFFULL &&
              product == 10000000000LL && quotient == 2500000000ULL &&
              remainder == -1LL;
    if (ok)
        return 7;
    return 42;
}
