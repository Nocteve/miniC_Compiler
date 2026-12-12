int main()
{
    int a = 2 + 3 * 4;
    bool condition = true;
    int preserved = 99;

    if (condition) {
        a = a + 1;
    } else {
        a = 1 / 0;
    }

    a = a + 0;
}
