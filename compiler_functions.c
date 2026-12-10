int add(int left, int right);

int factorial(int value) {
    if (value <= 1)
        return 1;
    return value * factorial(value - 1);
}

void empty(void) {
    return;
}

int add(int left, int right) {
    return left + right;
}

long long widen(long long value) {
    return value * 3LL;
}

int main(void) {
    empty();
    return add(factorial(5), 2) == 122 &&
           widen(5000000000LL) == 15000000000LL ? 7 : 42;
}
