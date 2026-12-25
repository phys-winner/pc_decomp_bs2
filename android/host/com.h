/* Guest-visible COM objects implemented by the host.
 *
 * A guest object is the vtable VA (a table of synthetic method VAs), an index
 * into the host object table, and for the fast lookup the host pointer with a
 * seal. The caller has just read the vtable, so all of it is in one cache line.
 * Methods are stdcall with `this` as the first stack argument. */
#ifndef VOID_COM_H
#define VOID_COM_H
#include "host.h"

typedef struct void_com_class {
    const char *name;
    int count;
    const void_fn *methods;
    uint32_t vtable;      /* built on first use */
} void_com_class;

typedef struct void_com_object {
    void_com_class *cls;
    uint32_t guest;       /* the guest object VA */
    int refs;
    void (*destroy)(struct void_com_object *);
} void_com_object;

uint32_t void_com_vtable(void_com_class *cls);
/* Allocate the guest half of host object `object` (which must start with a
 * void_com_object header). extra_guest bytes follow the VOID_COM_GUEST_BYTES header. */
uint32_t void_com_wrap(void_com_object *object, void_com_class *cls, uint32_t extra_guest);
#define VOID_COM_GUEST_BYTES 20u
#define VOID_COM_SEAL(guest, index) ((guest) ^ (index) ^ 0xC0B15EA1u)
/* The checked table lookup; traps on an invalid or released object. */
void *void_com_host_checked(uint32_t guest_this);
static inline void *void_com_host(uint32_t guest)
{
    if (__builtin_expect(guest != 0, 1)) {
        const uint32_t index = MEM32(guest + 4);
        if (__builtin_expect(index && MEM32(guest + 16) == VOID_COM_SEAL(guest, index), 1))
            return (void *)(uintptr_t)((uint64_t)MEM32(guest + 8) | (uint64_t)MEM32(guest + 12) << 32);
    }
    return void_com_host_checked(guest);
}
uint32_t void_com_addref(void_com_object *object);
uint32_t void_com_release(void_com_object *object);
int void_guid_equal(uint32_t guid_va, const uint8_t guid[16]);
void void_guid_format(uint32_t guid_va, char out[40]);

#define THIS_ ARG(0)

/* A COM method popping `nargs` dwords including `this`. */
#define COM_METHOD(prefix, name, nargs) \
    static uint32_t prefix##_##name##_impl(void); \
    static void prefix##_##name(void) { VOID_HOST_CALL_BEGIN(); uint32_t _r = prefix##_##name##_impl(); VOID_HOST_CALL_END(); g_eax = _r; g_esp += 4u + 4u * (nargs); } \
    static uint32_t prefix##_##name##_impl(void)

/* An unimplemented slot: traps with the interface and slot name. */
#define COM_TODO(prefix, name) \
    static void prefix##_##name(void) { \
        void_log("[com] %s::%s is not implemented (caller %08X)", #prefix, #name, g_cur_func); \
        void_lift_trap(g_cur_func, "unimplemented COM method"); }

#endif
