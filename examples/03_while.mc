int main()
{
    int n = 5;
    int sum = 0;
    bool running = true;

    while (running && n > 0) {
        sum = sum + n;
        n = n - 1;

        if (n == 0) {
            running = false;
        } else {
            running = true;
        }
    }
}
