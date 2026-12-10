int main(void) {
    char newline = '\n';
    unsigned char letter = 'A';
    return newline == 10 && letter == 65 && '\t' == 9 &&
           '\x41' == 65 && '\101' == 65 ? 7 : 42;
}
