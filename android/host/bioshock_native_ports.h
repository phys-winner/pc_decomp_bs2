#ifndef BIOSHOCK_NATIVE_PORTS_H
#define BIOSHOCK_NATIVE_PORTS_H

enum {
    BS2_PORT_INFLATE, BS2_PORT_CRC32, BS2_PORT_ADLER32,
    BS2_PORT_MEMCRC, BS2_PORT_STRCRC, BS2_PORT_STRCRC_CAPS, BS2_PORT_COUNT,
    BS2_PORT_MEMCPY = BS2_PORT_COUNT, BS2_PORT_MEMMOVE, BS2_PORT_MEMSET,
    BS2_PORT_MEMCMP, BS2_PORT_STRLEN, BS2_PORT_CRC_WRITER, BS2_PORT_TOTAL
};

int void_bs2_native_port_mode(unsigned id);
int void_bs2_native_port_finish(unsigned id, void_fn lifted, uint32_t result,
                               uint32_t out, uint32_t size, const void *expected,
                               uint32_t length, uint32_t produced);

int void_bs2_native_port_finish_abi(unsigned id, void_fn lifted, uint32_t result,
    uint32_t out, uint32_t size, const void *expected, uint32_t length,
    uint32_t produced, uint32_t pop);

#endif
