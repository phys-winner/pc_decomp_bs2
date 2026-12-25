/* What void_touch_game_details says about the Use prompt, in the made-up guest of test_bs2_touch_observe.c. One line per input context of the
 * command line: its name, then the prompt bits (4 Use, 5 hack, 9 known) without a focus, with something to use, with something to hack. */
#define main observe_main
#include "test_bs2_touch_observe.c"
#undef main
static unsigned details(void)
{
    uint32_t out[2];
    return void_touch_game_details(out) ? out[1] & (1u << 4 | 1u << 5 | 1u << 9) : 0xFFFFu;
}
int main(int argc, char **argv)
{
    seed_state = 0x9E3779B97F4A7C15ull;
    trace = fopen("NUL", "wb");
    world();
    if (name_count + (unsigned)argc >= NAMES) { fprintf(stderr, "too many names\n"); return 3; }
    for (int i = 1; i < argc; ++i) {
        MEM32(stacks[0]) = name("Default"); details(); /* nothing but the name of the context changes: a kept answer must not stay */
        MEM32(stacks[0]) = name(argv[i]);
        unsigned none = details();
        MEM32(player[0] + USE) = held[0]; unsigned use = details(); MEM32(player[0] + USE) = 0;
        MEM32(player[0] + HACK) = held[0]; unsigned hack = details(); MEM32(player[0] + HACK) = 0;
        printf("%s %u %u %u\n", argv[i], none, use, hack);
    }
    MEM32(stacks[0]) = name("Default");
    MEM32(player[0] + PAWN) = 0; printf("(no-pawn) %u 0 0\n", details()); MEM32(player[0] + PAWN) = pawn[0];
    MEM32(stacks[0] + 4) = 3; printf("(numbered-context) %u 0 0\n", details()); MEM32(stacks[0] + 4) = 0;
    MEM32(view[0] + ACTOR) = player[2]; printf("(no-player-controller) %u 0 0\n", details());
    return 0;
}
