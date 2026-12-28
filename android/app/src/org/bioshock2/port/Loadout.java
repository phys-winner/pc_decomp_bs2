package org.bioshock2.port;

/** What the player carries, as nativeTouchLoadout reports it: "Drill,RivetGun*|ElectroBolt*,Telekinesis"; * marks the current one. */
final class Loadout {
    static final int WEAPONS = 0, PLASMIDS = 1;
    /** False until the game has answered: the buttons then stay as if everything were there. */
    final boolean known;
    final String text;
    private final String[][] items = new String[2][];
    private final int[] current = {-1, -1};

    Loadout(String value) {
        text = value == null ? "" : value;
        int bar = text.indexOf('|');
        known = bar >= 0;
        for (int kind = 0; kind < 2; ++kind) {
            String part = !known ? "" : kind == 0 ? text.substring(0, bar) : text.substring(bar + 1);
            items[kind] = part.isEmpty() ? new String[0] : part.split(",");
            for (int i = 0; i < items[kind].length; ++i) if (items[kind][i].endsWith("*")) {
                current[kind] = i;
                items[kind][i] = items[kind][i].substring(0, items[kind][i].length() - 1);
            }
        }
    }
    int count(int kind) { return items[kind].length; }
    int current(int kind) { return current[kind]; }
    /** The star in the native list identifies ActiveAbility, including upgraded plasmids. */
    boolean telekinesisEquipped() {
        int slot = current[PLASMIDS];
        if (slot < 0) return false;
        String id = items[PLASMIDS][slot];
        return id.startsWith("Telekinesis") || id.startsWith("PlayerTelekinesis");
    }
    /** The slot a step away from the current one, round the end; -1 without a second item. */
    int step(int kind, int direction) {
        if (count(kind) < 2) return -1;
        if (current[kind] < 0) return first(kind, direction);
        return stepFrom(kind,current[kind],direction);
    }
    /** An absolute gesture step from its down-time selection, even before native reports the new current slot. */
    int stepFrom(int kind, int origin, int offset) {
        int n = count(kind);
        if (n < 2) return -1;
        int slot = Math.floorMod(origin,n), direction = offset < 0 ? -1 : 1;
        if (offset == 0) return items[kind][slot].isEmpty() ? first(kind,direction) : slot;
        for(long steps=Math.abs((long)offset);steps>0;--steps) {
            int next=slot;
            for(int tries=0;tries<n;++tries) {
                next=Math.floorMod(next+direction,n);
                if(!items[kind][next].isEmpty())break;
            }
            if(items[kind][next].isEmpty())return -1;
            slot=next;
        }
        return slot;
    }
    private int first(int kind,int direction) {
        for(int i=0;i<count(kind);++i) {
            int slot=direction<0?count(kind)-1-i:i;
            if(!items[kind][slot].isEmpty())return slot;
        }
        return -1;
    }
    String name(int kind, int slot, boolean russian) {
        if (slot < 0 || slot >= items[kind].length) return "";
        String id = items[kind][slot].replaceFirst("^Player(?=[A-Z])", "").replaceFirst("BasicAbility.*$", "");
        for (String[] row : kind == WEAPONS ? WEAPON_NAMES : PLASMID_NAMES)
            if (id.toLowerCase(java.util.Locale.ROOT).startsWith(row[0])) return row[russian ? 2 : 1];
        return id.replaceAll("(?<=[a-z])(?=[A-Z])", " ");
    }
    /** Class name prefix, English, Russian. */
    private static final String[][] WEAPON_NAMES = {
        {"drill", "Drill", "Бур"}, {"rivetgun", "Rivet Gun", "Клепальный молоток"}, {"distancehack", "Hack Tool", "Инструмент взлома"},
        {"hacktool", "Hack Tool", "Инструмент взлома"}, {"machinegun", "Machine Gun", "Пулемет"},
        {"researchvideocamera", "Research Camera", "Камера"}, {"shotgun", "Shotgun", "Дробовик"},
        {"spear", "Speargun", "Гарпун"}, {"grenadelauncher", "Launcher", "Гранатомет"}, {"launcher", "Launcher", "Гранатомет"},
        {"ionlaser", "Ion Laser", "Ионный лазер"}, {"lasergun", "Ion Laser", "Ионный лазер"}};
    private static final String[][] PLASMID_NAMES = {
        {"electro", "Electro Bolt", "Электрошок"}, {"incinerat", "Incinerate!", "Сожжение"}, {"telekinesis", "Telekinesis", "Телекинез"},
        {"winterblast", "Winter Blast", "Заморозка"}, {"cyclone", "Cyclone Trap", "Циклон"}, {"insectswarm", "Insect Swarm", "Рой насекомых"},
        {"swarm", "Insect Swarm", "Рой насекомых"},
        {"hypnotize", "Hypnotize", "Гипноз"}, {"decoy", "Decoy", "Приманка"}, {"security", "Security Command", "Сигнал охране"},
        {"scout", "Scout", "Разведчик"}, {"aeroda", "Aero Dash", "Рывок"}, {"gravitywell", "Gravity Well", "Гравитация"}};
}
