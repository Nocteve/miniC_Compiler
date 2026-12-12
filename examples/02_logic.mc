int main()
{
    int a = 0;
    int b = 10;
    bool flag = false;

    if (a != 0 && b / a > 1) {
        b = 0;
    } else {
        b = b + 1;
    }

    flag = a == 0 || b / a > 1;
}
