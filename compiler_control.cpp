int main(void) {
    unsigned int mask = 0;
    for (unsigned int i = 0; i < 10; ++i) {
        if (i == 2)
            continue;
        if (i == 8)
            break;
        mask |= 1U << i;
    }

    int count = 0;
    do {
        ++count;
    } while (count < 3);

    int extra = 0;
    do {
        ++extra;
        if (extra < 3)
            continue;
    } while (extra < 3);

    int sum = 0;
    for (int j = 0; j < 3; ++j) {
        switch (j) {
        case 0:
            continue;
        default:
            sum += j;
        }
    }

    if (mask != 251U)
        return mask;
    if (count != 3 || extra != 3 || sum != 3)
        return 21;
    return 7;
}
