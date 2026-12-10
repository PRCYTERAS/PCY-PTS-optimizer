int main() {
    int total = 0;
    int i = 1;
    for (; i <= 10; ++i)
        total += i;
    i = 10;
    while (i > 0) {
        total -= i;
        --i;
    }
    if (total == 0 && i == 0)
        return 7;
    return 42;
}
