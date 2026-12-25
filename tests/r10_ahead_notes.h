/* The hints of r10_ahead.c in the tests of the natives: a new log per round, and every note in guest memory must be an address that can be read
 * (a note is only an address, but a wild one would be a mistake in the code that makes it). */
static uint64_t notes_frame, notes_made, notes_guest;
static void notes_round(void)
{
    for (uint32_t i = 0; i < r10_ahead_notes.used; ++i) {
        const uint32_t line = r10_ahead_notes.line[i];
        ++notes_made;
        if (line >> 26 == (uint32_t)(VOID_GUEST_BASE >> 32)) { (void)*(volatile const uint8_t *)((uintptr_t)line << 6); ++notes_guest; }
    }
    r10_ahead_step(++notes_frame, 0);
}
__attribute__((destructor)) static void notes_print(void) { fprintf(stderr, "notes %llu, %llu of them in guest memory, all readable\n", (unsigned long long)notes_made, (unsigned long long)notes_guest); }
