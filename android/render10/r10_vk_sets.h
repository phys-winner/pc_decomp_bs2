/* Descriptor sets that outlive the frame (included by r10_vulkan.c).
 *
 * vk_draw needed about 480 new sets per picture in the cutscene (1000 draws): vkAllocateDescriptorSets was 3 % of the
 * render thread and every set was filled and recorded again, although the same materials come back in every picture.
 * Here a set is found by what it holds: the program, one word per sampled image (the view's object id, the generation
 * of its image storage, the sRGB choice), one per sampler (object id) and two per uniform buffer (buffer, range; the
 * offset too when it is not dynamic).  Object ids are never used twice, so a set whose view was destroyed is never
 * found again, even when the driver gives a new view the old handle.
 *
 * Memory: sets come from descriptor pools of the current generation.  A generation ends after SET_FRAMES frames or
 * SET_LIMIT sets; sets of the one before may still be used, some of them are made again in the new one in every frame
 * (SET_MOVES), and pools are reset two generations later, when neither the GPU nor the command worker can use them.
 *
 * BIOSHOCK_R10_DRAW_CACHE (r10_vulkan.c): 0 = a new set per change, as before; 1 = this; 2 = this, and every draw
 * also compares the handles its set was written with against the ones it would write now. */
#define SET_BUCKETS 8192u
#define SET_GROUPS 3u
#define SET_POOLS 64u
#ifndef SET_FRAMES
#define SET_FRAMES 600u
#define SET_LIMIT 16384u
#endif
#define SET_MIN_FRAMES 8u    /* more than FRAMES: what was recorded with a set has run */
#define SET_MOVES 16u

typedef struct vk_set_entry {
    struct vk_set_entry *next;
    uint64_t hash;
    VkDescriptorSet set;
    uint64_t check;              /* mode 2: hash of the handles it was written with */
    uint32_t words, gen;
    uint64_t key[];
} vk_set_entry;

typedef struct vk_set_block { struct vk_set_block *next; uint32_t used, size; uint64_t data[]; } vk_set_block;
static struct {
    VkDescriptorPool pools[SET_POOLS];
    uint32_t count, next, taken; /* taken: sets given out by pools[next] */
    vk_set_block *blocks, *block;
} set_groups[SET_GROUPS];
static vk_set_entry *set_table[SET_BUCKETS];
static uint32_t set_gen = SET_GROUPS, set_age, set_made, set_moved, set_live;
static struct { uint64_t same, last, found, made, moved, binds, pipelines, constants_same, differ; } set_stats;

static inline uint64_t set_mix(uint64_t h, uint64_t w)
{
    h = (h ^ w) * 0xFF51AFD7ED558CCDull;
    return h ^ h >> 32;
}

static uint64_t set_hash(const uint64_t *key, uint32_t words)
{
    uint64_t h = 0x9E3779B97F4A7C15ull;
    for (uint32_t i = 0; i < words; ++i) h = set_mix(h, key[i]);
    return h ^ h >> 29;
}

/* An entry kept outside the table (the program's last one) with the generation it had: its memory is reused later. */
typedef struct { const vk_set_entry *entry; uint32_t gen; } vk_set_ref;
static inline const vk_set_entry *set_ref(vk_set_ref r) { return r.entry && r.gen == set_gen ? r.entry : NULL; }

static inline int set_matches(const vk_set_entry *e, const uint64_t *key, uint32_t words)
{
    if (e->words != words) return 0;
    for (uint32_t i = 0; i < words; ++i) if (e->key[i] != key[i]) return 0;
    return 1;
}

static vk_set_entry *set_find(const uint64_t *key, uint32_t words, uint64_t hash)
{
    for (vk_set_entry **p = &set_table[hash & (SET_BUCKETS - 1)]; *p; p = &(*p)->next) {
        vk_set_entry *e = *p;
        if (e->hash != hash || !set_matches(e, key, words)) continue;
        if (e->gen == set_gen) return e;
        if (e->gen + 1 == set_gen && set_moved >= SET_MOVES) return e;
        /* Made again in the current generation; the old one stays valid in its pool until that is reset. */
        *p = e->next;
        --set_live;
        ++set_moved;
        ++set_stats.moved;
        return NULL;
    }
    return NULL;
}

static vk_set_entry *set_memory(uint32_t words)
{
    uint32_t need = (uint32_t)((sizeof(vk_set_entry) + 7) / 8) + words;
    __typeof__(&set_groups[0]) g = &set_groups[set_gen % SET_GROUPS];
    while (g->block && g->block->used + need > g->block->size) g->block = g->block->next;
    if (!g->block) {
        uint32_t size = 16384;
        vk_set_block *b = (vk_set_block *)malloc(sizeof *b + (size_t)size * 8);
        if (!b) return NULL;
        b->used = 0; b->size = size;
        b->next = NULL;
        vk_set_block **at = &g->blocks;
        while (*at) at = &(*at)->next;
        *at = b;
        g->block = b;
    }
    vk_set_entry *e = (vk_set_entry *)(g->block->data + g->block->used);
    g->block->used += need;
    return e;
}

static VkDescriptorSet set_allocate(VkDescriptorSetLayout layout)
{
    __typeof__(&set_groups[0]) g = &set_groups[set_gen % SET_GROUPS];
    for (;;) {
        if (g->next == g->count) {
            if (g->count == SET_POOLS) { R10_LOG("Vulkan: descriptor pools of the set cache exhausted"); return VK_NULL_HANDLE; }
            VkDescriptorPoolSize sizes[5] = { { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4096 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2048 },
                                              { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8192 }, { VK_DESCRIPTOR_TYPE_SAMPLER, 8192 },
                                              { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 256 } };
            VkDescriptorPoolCreateInfo ci = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 2048, 5, sizes };
            if (vkCreateDescriptorPool(device, &ci, NULL, &g->pools[g->count]) != VK_SUCCESS) return VK_NULL_HANDLE;
            ++g->count;
        }
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g->pools[g->next], 1, &layout };
        VkDescriptorSet set;
        if (vkAllocateDescriptorSets(device, &ai, &set) == VK_SUCCESS) { ++g->taken; return set; }
        if (!g->taken) return VK_NULL_HANDLE;   /* not a full pool but no memory: the next draw tries this pool again */
        ++g->next;
        g->taken = 0;
    }
}

/* A new set for the key, in the table; the caller writes its descriptors. NULL: no memory. */
static vk_set_entry *set_make(VkDescriptorSetLayout layout, const uint64_t *key, uint32_t words, uint64_t hash)
{
    VkDescriptorSet set = set_allocate(layout);
    vk_set_entry *e = set ? set_memory(words) : NULL;
    if (!e) return NULL;
    e->hash = hash; e->set = set; e->check = 0; e->words = words; e->gen = set_gen;
    memcpy(e->key, key, words * sizeof *key);
    e->next = set_table[hash & (SET_BUCKETS - 1)];
    set_table[hash & (SET_BUCKETS - 1)] = e;
    ++set_made;
    ++set_live;
    ++set_stats.made;
    return e;
}

/* Once per frame slot change, after its fences. */
static void set_next_frame(void)
{
    set_moved = 0;
    ++set_age;
    if (set_age < SET_MIN_FRAMES || (set_age < SET_FRAMES && set_made < SET_LIMIT)) return;
    ++set_gen;
    set_age = set_made = 0;
    for (uint32_t i = 0; i < SET_BUCKETS; ++i)
        for (vk_set_entry **p = &set_table[i]; *p;)
            if ((*p)->gen + 1 < set_gen) { *p = (*p)->next; --set_live; }
            else p = &(*p)->next;
    /* The group held generation set_gen - 3: found for the last time at least SET_MIN_FRAMES frames ago. */
    __typeof__(&set_groups[0]) g = &set_groups[set_gen % SET_GROUPS];
    for (uint32_t i = 0; i < g->count; ++i) vkResetDescriptorPool(device, g->pools[i], 0);
    g->next = g->taken = 0;
    for (vk_set_block *b = g->blocks; b; b = b->next) b->used = 0;
    g->block = g->blocks;
}

static void set_report(void)
{
    static uint32_t seen;
    static __typeof__(set_stats) was;
    if (++seen % 600) return;
    R10_LOG("Vulkan: descriptor sets per frame: %.1f draws keep the last draw's, %.1f the program's, %.1f found, %.1f made (%.1f moved), %.1f bound; %.1f pipelines kept, %.1f constant updates without a change; %u live, generation %u, %llu differences",
            (double)(set_stats.same - was.same) / 600.0, (double)(set_stats.last - was.last) / 600.0, (double)(set_stats.found - was.found) / 600.0,
            (double)(set_stats.made - was.made) / 600.0, (double)(set_stats.moved - was.moved) / 600.0, (double)(set_stats.binds - was.binds) / 600.0,
            (double)(set_stats.pipelines - was.pipelines) / 600.0, (double)(set_stats.constants_same - was.constants_same) / 600.0,
            set_live, set_gen, (unsigned long long)set_stats.differ);
    was = set_stats;
}
