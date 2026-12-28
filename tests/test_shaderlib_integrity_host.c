#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "r10_shaderlib_integrity.h"
static uint32_t crc(const uint8_t *p, uint32_t n) {
    uint32_t c = ~0u;
    for (uint32_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int j = 0; j < 8; ++j) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}
static int reads, read_ok = 1;
static int reread(void *ctx, uint8_t *out, uint32_t n) {
    ++reads; memcpy(out, ctx, n); return read_ok;
}
int main(int argc, char **argv) {
    assert(argc == 2);
    uint8_t receipt[16]; FILE *f = fopen(argv[1], "rb"); assert(f);
    assert(fread(receipt, 1, 16, f) == 16); fclose(f);
    const uint8_t good[] = "123456789", bad[] = "123456780";
    assert(crc(good, 9) == 0xcbf43926u);
    const uint8_t *p = good;
    assert(r10_lib_verify(&p,9,receipt,16,crc,reread,(void *)good) == 1 && !reads && p == good);
    p = bad;
    assert(r10_lib_verify(&p,9,receipt,16,crc,reread,(void *)good) == 2 && reads == 1);
    assert(!memcmp(p,good,9)); free((void *)p);
    p = bad;
    assert(!r10_lib_verify(&p,9,receipt,16,crc,reread,(void *)bad) && p == bad);
    read_ok = 0;
    assert(!r10_lib_verify(&p,9,receipt,16,crc,reread,(void *)good)); read_ok = 1;
    p = NULL;
    assert(r10_lib_verify(&p,9,receipt,16,crc,reread,(void *)good) == 2); free((void *)p);
    p = good; reads = 0;
    assert(!r10_lib_verify(&p,8,receipt,16,crc,reread,(void *)good));
    assert(!r10_lib_verify(&p,0,receipt,16,crc,reread,(void *)good));
    assert(!r10_lib_verify(&p,UINT32_MAX,receipt,16,crc,reread,(void *)good));
    for (int n=0;n<16;++n) assert(!r10_lib_verify(&p,9,receipt,n,crc,reread,(void *)good));
    assert(!r10_lib_verify(&p,9,NULL,0,crc,reread,(void *)good));
    receipt[0] ^= 1; assert(!r10_lib_verify(&p,9,receipt,16,crc,reread,(void *)good));
    assert(!reads);
    puts("integrity: good, damaged, recovered, read failure, missing and boundary cases passed");
    return 0;
}
