/* Archive CRC writer vtable 11460D64, slot +16 -> 1093CED0. Constructed
 * by 1093CF40; reachable through polymorphic archive writes. 1093CE50 is
 * its private eight-step table-entry builder, not another writer. */
#include "host.h"
#include "bioshock_native_ports.h"
#include <zlib.h>
extern void sub_1093CED0(void);

int void_bs2_crc_writer(void)
{
    int mode = void_bs2_native_port_mode(BS2_PORT_CRC_WRITER);
    uint32_t stack = g_esp, object = g_ecx;
    if (!mode || stack < 64u || stack > UINT32_MAX - 16u ||
        (mode == 2 && !void_vm_readable(stack, 12u)) || object > UINT32_MAX - 12u ||
        (mode == 2 && (!void_vm_readable(object + 8u, 4u) || !void_vm_writable(object + 8u, 4u)))) return 0;
    uint32_t data = ARG(0), length = ARG(1);
    uint32_t size = (int32_t)length > 0 ? length : 0;
    /* Original pushes and state store may alias the input/frame. Keep such
     * cases lifted; the state is committed only after all input was read. */
    if (size > 64u * 1024u * 1024u || (uint64_t)data + size > 0x100000000ull ||
        (size && ((mode == 2 && !void_vm_readable(data, size)) ||
         !((uint64_t)data + size <= stack - 64u || (uint64_t)stack + 12u <= data))) ||
        !((uint64_t)object + 12u <= stack - 64u || (uint64_t)stack + 12u <= object + 8u)) return 0;
    uint32_t state = MEM32(object + 8u);
    /* zlib complements at entry/exit. Cancel both to expose the raw IEEE
     * recurrence used here; signed nonpositive lengths leave state intact. */
    if (size) state = ~(uint32_t)crc32(~state, GPTR(data), size);
    int handled = void_bs2_native_port_finish_abi(BS2_PORT_CRC_WRITER,
        sub_1093CED0, length, object + 8u, 4u, &state, 0, 0, 12u);
    if (mode == 1) {
        g_flag_k = size ? FK_CMP : FK_TEST;
        g_flag_a = g_flag_b = length;
        g_flag_cf = 0;
    }
    return handled;
}
