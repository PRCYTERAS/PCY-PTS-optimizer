int set_value(int *pointer);

int set_value(int *pointer)
{
    *pointer = 7;
    return 0;
}

int main(void)
{
    int value = 0;
    set_value(&value);
    return value;
}
