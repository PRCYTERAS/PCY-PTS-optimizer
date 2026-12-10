int main(void) {
    int values[5] = {1, 2, 3};
    int i, total = 0;
    for (i = 3; i < 5; ++i)
        values[i] = i * i;
    for (i = 0; i < 5; ++i)
        total += values[i];
    return total == 31 ? 7 : 42;
}
