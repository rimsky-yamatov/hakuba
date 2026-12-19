/* Plain C compiled by rcc and linked into a Hakuba program. */
int c_add(int a, int b) { return a + b; }
long c_mul3(long a) { return a * 3; }
double c_half(double x) { return x / 2.0; }

long c_sum(const long *xs, long n) {
    long t = 0;
    for (long i = 0; i < n; i++) t += xs[i];
    return t;
}
