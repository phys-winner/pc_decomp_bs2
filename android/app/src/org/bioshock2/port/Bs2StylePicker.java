package org.bioshock2.port;

import android.graphics.Canvas;
import android.graphics.Paint;

/** The weapon and plasmid wheels and the switch button, drawn in the port's skin; what the fingers mean is SwitchGesture's. */
final class Bs2StylePicker {
    private final GameControls view;
    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final SwitchGesture gesture = new SwitchGesture();
    private final Runnable hold = new Runnable() {
        @Override public void run() {
            if (!gesture.hold()) return;
            view.pickerTick(true);
            view.invalidate();
        }
    };
    Bs2StylePicker(GameControls view) { this.view = view; }
    boolean owns(int id) { return gesture.owns(id); }
    boolean pressed(int kind) { return gesture.pressed(kind); }
    /** Sectors: what the player carries, eight while the game has not told. */
    private int[] items() {
        Loadout loadout = view.loadout();
        int[] items = new int[2];
        for (int kind = 0; kind < 2; ++kind) items[kind] = loadout.known ? Math.max(1, Math.min(8, loadout.count(kind))) : 8;
        return items;
    }
    private float radius(float dp) { return Math.min(132 * dp, view.getHeight() * .36f); }
    void down(int id, int kind, float x, float y, float dp) {
        if (!gesture.down(id, kind, x, y)) return;
        gesture.area(view.getWidth(), view.getHeight(), radius(dp) + 8 * dp);
        view.pickerSwipeStart(kind);
        view.pickerTick(false);
        view.postDelayed(hold, SwitchGesture.HOLD_MS);
        view.invalidate();
    }
    void move(float x, float y, float dp) {
        int before = gesture.category();
        boolean changed = gesture.move(x, y, dp, items());
        int steps = gesture.takeSwipeDelta();
        if (steps != 0) view.pickerSwipe(gesture.swipeCategory(), steps);
        if (!changed && steps == 0) return;
        if (gesture.category() != before || gesture.selected() >= 0) view.pickerTick(false);
        view.invalidate();
    }
    void up(float x, float y, float dp) {
        move(x, y, dp);
        view.removeCallbacks(hold);
        int result = gesture.up(x, y, dp, items());
        int steps = gesture.takeSwipeDelta();
        if (steps != 0) view.pickerSwipe(gesture.swipeCategory(), steps);
        android.util.Log.i("BioShock2", "[touch-switch] button=" + gesture.kind() + " result=" + result +
            " wheel=" + gesture.lastCategory() + " slot=" + gesture.selected() + " have=" + view.loadout().text);
        if (result == SwitchGesture.SELECT) view.pickerSelect(gesture.lastCategory(), gesture.selected());
        else if (result != SwitchGesture.NONE) view.pickerResult(gesture.kind(), result);
        gesture.cancel();
        view.invalidate();
    }
    void cancel() {
        view.removeCallbacks(hold);
        if (gesture.active()) view.invalidate();
        gesture.cancel();
    }
    void draw(Canvas canvas, float dp, float opacity) {
        if (gesture.armed()) { drawDirections(canvas, dp); return; }
        int category = gesture.category();
        if (category < 0) return;
        int count = items()[category], selected = gesture.selected(), current = view.loadout().current(category);
        float radius = radius(dp), cx = gesture.centerX(), cy = gesture.centerY();
        paint.setStyle(Paint.Style.FILL);
        paint.setColor((Math.round(255 * Math.max(.88f, opacity)) << 24) | TouchIcons.BUTTON_RGB);
        canvas.drawCircle(cx, cy, radius, paint);
        float sweep = 360f / count;
        if (selected >= 0) {
            paint.setColor(0x50FFAE42);
            canvas.drawArc(cx - radius, cy - radius, cx + radius, cy + radius, -90 - sweep * .5f + selected * sweep, sweep, true, paint);
        }
        paint.setStyle(Paint.Style.STROKE); paint.setStrokeWidth(1.2f * dp); paint.setColor(0x50E7D5AB);
        if (count > 1) for (int i = 0; i < count; ++i) {
            double a = Math.toRadians(-90 - sweep * .5f + i * sweep);
            canvas.drawLine(cx + (float)Math.cos(a) * radius * .3f, cy + (float)Math.sin(a) * radius * .3f,
                cx + (float)Math.cos(a) * radius, cy + (float)Math.sin(a) * radius, paint);
        }
        paint.setColor(0xFFE7D5AB); canvas.drawCircle(cx, cy, radius, paint);
        canvas.drawCircle(cx, cy, radius * .3f, paint);
        paint.setStyle(Paint.Style.FILL); paint.setTextAlign(Paint.Align.CENTER);
        for (int i = 0; i < count; ++i) {
            double angle = TouchLayout.sectorAngle(i, count);
            float x = cx + (float)Math.sin(angle) * radius * .66f, y = cy - (float)Math.cos(angle) * radius * .66f;
            paint.setColor(i == selected ? 0xFFFFAE42 : i == current ? 0xFFFFFFFF : 0xFFE7D5AB);
            wrapped(canvas, view.bs2WheelLabel(category, i), x, y, 13 * dp, radius * (count > 6 ? .5f : .62f));
            if (i == current) canvas.drawCircle(x, y + 20 * dp, 2.5f * dp, paint);
        }
        paint.setColor(0xFFE7D5AB);
        wrapped(canvas, view.wheelTitle(category), cx, cy, 11 * dp, radius * .54f);
    }
    /** One or two lines, both shrunk to the width. */
    private void wrapped(Canvas canvas, String label, float x, float y, float size, float limit) {
        int space = label.length() > 11 ? label.lastIndexOf(' ') : -1;
        String[] lines = space > 0 ? new String[]{label.substring(0, space), label.substring(space + 1)} : new String[]{label};
        for (int i = 0; i < lines.length; ++i) {
            paint.setTextSize(size);
            float width = paint.measureText(lines[i]);
            if (width > limit) paint.setTextSize(size * limit / width);
            canvas.drawText(lines[i], x, y + size * .35f + (i - (lines.length - 1) * .5f) * size * 1.12f, paint);
        }
    }
    /** The held reload or switch button: up = weapons, down = plasmids. */
    private void drawDirections(Canvas canvas, float dp) {
        for (int kind = 0; kind < 2; ++kind) {
            String text = (kind == 0 ? "▲ " : "▼ ") + view.wheelTitle(kind);
            paint.setTextSize(14 * dp);
            float half = paint.measureText(text) * .5f + 14 * dp;
            float x = Math.max(half + 6 * dp, Math.min(view.getWidth() - half - 6 * dp, gesture.originX()));
            float y = Math.max(20 * dp, Math.min(view.getHeight() - 20 * dp, gesture.originY() + (kind == 0 ? -64 : 64) * dp));
            paint.setStyle(Paint.Style.FILL); paint.setColor(0xE6000000 | TouchIcons.BUTTON_RGB);
            canvas.drawRoundRect(x - half, y - 16 * dp, x + half, y + 16 * dp, 16 * dp, 16 * dp, paint);
            paint.setTextAlign(Paint.Align.CENTER); paint.setColor(0xFFFFAE42);
            canvas.drawText(text, x, y + 5 * dp, paint);
        }
    }
}
