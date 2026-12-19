/* C code that calls back into a Hakuba function. */
extern long square(long x);

long c_square_plus_one(long x) { return square(x) + 1; }
