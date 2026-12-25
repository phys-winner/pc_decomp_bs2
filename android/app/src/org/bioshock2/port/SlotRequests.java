package org.bioshock2.port;

/**
 * Which weapon and plasmid slot the player asked for last. The game reports a new slot only after the hands have changed; until then
 * the next swipe has to start from what was asked, not from what is reported. Each category (Loadout.WEAPONS, PLASMIDS) on its own.
 */
final class SlotRequests {
    /** Longer than any change of hands; after that the game has refused, and its report counts again. */
    static final long WAIT_MS = 1500;
    private final int[] asked = {-1, -1}, pending = {-1, -1};
    private final long[] until = new long[2];

    /** The slot the hands have, or will have when the last request has arrived. */
    int current(int category, int reported, long now) {
        return asked[category] >= 0 && now < until[category] ? asked[category] : reported;
    }
    /** A swipe reached the slot; it waits in pending() until it is sent. */
    void swipe(int category, int slot, long now) {
        ask(category, slot, now);
        pending[category] = slot;
    }
    /** A direct choice replaces what a swipe still had to send. False: the hands have the slot and nothing else is on its way. */
    boolean pick(int category, int slot, int reported, long now) {
        boolean send = slot != reported || pending[category] >= 0 || current(category, reported, now) != reported;
        pending[category] = -1;
        if (send) ask(category, slot, now);
        return send;
    }
    private void ask(int category, int slot, long now) {
        asked[category] = slot;
        until[category] = now + WAIT_MS;
    }
    int pending(int category) { return pending[category]; }
    /** The slot to send now, -1 for none. */
    int take(int category) {
        int slot = pending[category];
        pending[category] = -1;
        return slot;
    }
    void dropPending() { pending[0] = pending[1] = -1; }
    /** The game did not take the request. */
    void refused(int category) { asked[category] = -1; }
    /** A new report of the game: the request has arrived, or the slots have other numbers now. */
    void reported(int category, int slot, boolean sameSlots) {
        if (!sameSlots || slot == asked[category] && pending[category] < 0) asked[category] = -1;
    }
}
