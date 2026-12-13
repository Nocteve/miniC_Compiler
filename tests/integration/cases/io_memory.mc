int main()
{
    int first = read_byte();
    int second = read_byte();
    int third = read_byte();

    store(10, first);
    store(11, second + 1);

    int restored = load(10);
    int next = load(11);
    int empty = load(100);

    write_byte(restored);
    write_byte(next);
    write_byte(third);
    printi(restored + next);
    printb(restored == 65);

    int eof = read_byte();
}
