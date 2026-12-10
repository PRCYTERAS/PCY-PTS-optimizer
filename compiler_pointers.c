int main(void) {
    int value = 4;
    int *pointer = &value;
    *pointer += 3;
    int *same = (int*)pointer;
    if (same == &value && *same == 7 && sizeof(pointer) == 8)
        return 7;
    return 42;
}
