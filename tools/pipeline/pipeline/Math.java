public class Math {
    public static int sq(int x) {
        return x * x;
    }

    public static int fact(int n) {
        if (n <= 1) {
            return 1;
        }
        return n * fact(n - 1);
    }

    public static int sumRange(int lo, int hi) {
        int s = 0;
        for (int i = lo; i <= hi; i++) {
            s += i;
        }
        return s;
    }

    public static float hypot2(float a, float b) {
        return a * a + b * b;
    }

    public static int classify(int x) {
        if (x < 0) return -1;
        if (x == 0) return 0;
        return 1;
    }
}
