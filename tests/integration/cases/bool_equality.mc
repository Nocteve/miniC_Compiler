int main()
{
    bool a = true;
    bool b = false;
    bool eq = a == b;
    bool ne = a != b;
    bool flipped = !eq;
    int x = 3;
    bool rel = x <= 3 && x >= 3 && x < 4;

    if (ne == true && flipped != false) {
        x = x + 1;
    }
}
