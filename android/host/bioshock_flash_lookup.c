#include "host.h"

extern uint32_t void_vm_user_top(void);

/* Hashing may hand the VM to another thread. Check the current table and
 * the complete home slot before the guest reads the header or slot. */
static int valid_mask(uint32_t base, uint32_t mask)
{
    return mask >= 15 && !(mask & (mask + 1u)) &&
           base + 8ull + 28ull * (mask + 1ull) <= void_vm_user_top();
}

int void_bs2_flash_home(uint32_t owner, uint32_t hash)
{
    if (!void_vm_readable(owner, 4)) return 0;
    uint32_t base = MEM32(owner);
    if (!base || !void_vm_readable(base, 8)) return 0;
    uint32_t mask = MEM32(base + 4);
    if (!valid_mask(base, mask) || MEM32(base) > mask + 1u) return 0;
    return void_vm_readable(base + 8u + 28u * (hash & mask), 28);
}

/* Only collision links reach this check. The home slot can legitimately be
 * empty or displaced. A linked slot must belong to this chain. */
int void_bs2_flash_link(uint32_t owner, uint32_t base, uint32_t mask, uint32_t hash,
                        uint32_t index, uint32_t slot, uint32_t visits)
{
    uint32_t current = 0, count = 0;
    const char *reason;
    if (!void_vm_readable(owner, 4))
        reason = "owner unreadable";
    else if ((current = MEM32(owner)) != base)
        reason = "table replaced";
    else if (!base || !void_vm_readable(base, 8))
        reason = "header unreadable";
    else if (MEM32(base + 4) != mask)
        reason = "mask changed";
    else if (!valid_mask(base, mask))
        reason = "invalid capacity";
    else if (index > mask)
        reason = "index out of range";
    else if (slot != base + 8u + 28u * index)
        reason = "stale slot";
    else if ((count = MEM32(base)) > mask + 1u || visits > count)
        reason = "bad count or cycle";
    else if (!void_vm_readable(slot, 28))
        reason = "slot unreadable";
    else if (MEM32(slot) == UINT32_MAX - 1u)
        reason = "empty link";
    else if ((MEM32(slot + 4) ^ hash) & mask)
        reason = "wrong bucket";
    else
        return 1;

    static unsigned reports;
    if (__atomic_fetch_add(&reports, 1, __ATOMIC_RELAXED) < 8)
        void_log("[flash] lookup 10D7C8C0 rejected link (%s) owner=%08x base=%08x current=%08x "
                 "mask=%08x hash=%08x index=%08x slot=%08x visits=%u",
                 reason, owner, base, current, mask, hash, index, slot, visits);
    return 0;
}
