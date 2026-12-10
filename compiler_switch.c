int main(void) {
    int input = 3;
    int result = 0;
    switch (input) {
    case 1:
        result = 10;
        break;
    case 3:
        result = 20;
    case 4:
        result += 2;
        break;
    default:
        result = 99;
    }
    return result == 22 ? 7 : 42;
}
