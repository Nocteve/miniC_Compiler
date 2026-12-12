int main()
{
    int a = 3;
    int b = 4;
    int c;
    bool same;

    c = a * b + 2;
    same = c == 14;

    {
        int c = 1;
        a = a + c;
    }

    if (same) {
        b = b + 1;
    } else {
        b = 0;
    }
}
