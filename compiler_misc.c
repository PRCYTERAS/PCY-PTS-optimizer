int main(void) {
    unsigned char bytes[4];
    int a = 0, b = 0;
    bytes[0] = 8;
    bytes[1] = 3;
    bytes[0] %= bytes[1];
    a = (sizeof(bytes) == 4 && sizeof(unsigned long long) == 8) ? bytes[0] : 99;
    b = (a, a + 5);
    return b == 7 ? 7 : 42;
}
