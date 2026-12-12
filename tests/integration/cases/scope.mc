int main()
{
    int a = 1;

    {
        int a = a + 1;
        a = a + 1;
    }

    a = a + 10;
}
