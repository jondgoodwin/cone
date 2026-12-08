/* The C side of struct_unionc: C's own layout of each union and C's own passing
   of one by value, which the Cone side's 'unionc' declarations must match. */
#include <stdint.h>

typedef union Num { uint32_t i; float f; } Num;
typedef struct Pair { float a; float b; } Pair;
typedef union Floats { Pair pair; float one; } Floats;
typedef struct Bytes9 { uint8_t b[9]; } Bytes9;
typedef union Odd { Bytes9 bytes; uint32_t word; } Odd;
typedef struct Depth { float depth; uint32_t stencil; } Depth;
typedef union Clear { float color[4]; Depth depth; } Clear;
typedef struct Holder { uint8_t tag; Num value; } Holder;

uint32_t cu_sizes(int32_t which) {
    switch (which) {
    case 0: return (uint32_t)sizeof(Num);
    case 1: return (uint32_t)sizeof(Floats);
    case 2: return (uint32_t)sizeof(Odd);
    case 3: return (uint32_t)sizeof(Clear);
    default: return (uint32_t)sizeof(Holder);
    }
}

uint32_t cu_num_bits(Num n) { return n.i; }
Num cu_num_make(uint32_t bits) { Num n; n.i = bits; return n; }
float cu_floats_sum(Floats v) { return v.pair.a + v.pair.b; }
Floats cu_floats_make(float a, float b) { Floats v; v.pair.a = a; v.pair.b = b; return v; }

uint32_t cu_odd_sum(Odd v) {
    uint32_t sum = 0;
    for (int i = 0; i < 9; ++i)
        sum += v.bytes.b[i];
    return sum;
}

float cu_clear_sum(int32_t k, Clear v, double d) {
    return (float)k + v.color[0] + v.color[1] + v.color[2] + v.color[3] + (float)d;
}

Clear cu_clear_make(float r) {
    Clear v;
    v.color[0] = r; v.color[1] = 0; v.color[2] = 0; v.color[3] = r + 1;
    return v;
}
