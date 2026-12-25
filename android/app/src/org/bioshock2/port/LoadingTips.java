package org.bioshock2.port;

import android.view.KeyEvent;
import android.view.MotionEvent;

/** Input is queued only; the loading movie's own thread runs its ActionScript. */
final class LoadingTips {
    private static native boolean live();
    private static native void post(int direction);

    private boolean touchOwned, neutralized;
    private float downX, downY;
    private int leftHeld, rightHeld, hat;

    boolean consume(boolean consumed, GameControls controls, GamepadInput gamepad) {
        if (!consumed) { neutralized = false; return false; }
        if (!neutralized && live()) { // a late UP after loading must not drop gameplay input
            neutralized = true;
            if (controls != null) controls.release();
            GameActivity.nativePhysicalRelease(true);
            if (gamepad != null) gamepad.release(gamepad.present());
        }
        return true;
    }

    boolean touch(MotionEvent e, int width, int height, float density) {
        int action = e.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            touchOwned = live();
            if (touchOwned) { downX = e.getX(); downY = e.getY(); }
        }
        if (!touchOwned) return live(); // suppress a gesture that began before loading
        if (action == MotionEvent.ACTION_UP) {
            if (live() && width > 0 && height > 0) {
                float dx = e.getX() - downX, dy = e.getY() - downY;
                if (Math.abs(dx) >= 48 * density && Math.abs(dx) > Math.abs(dy) * 1.5f) {
                    post(dx < 0 ? -1 : 1);
                } else if (Math.abs(dx) < 24 * density && Math.abs(dy) < 24 * density) {
                    int direction = hit(downX, downY, width, height, density);
                    if (direction != 0) post(direction);
                }
            }
            touchOwned = false;
        } else if (action == MotionEvent.ACTION_CANCEL) touchOwned = false;
        return true;
    }

    static int hit(float screenX, float screenY, int width, int height, float density) {
        if (width <= 0 || height <= 0) return 0;
        // Same centered aspect-fit stage mapping used by the menus.
        float scale = Math.min(width / 1280f, height / 720f);
        float x = (screenX - (width - 1280 * scale) * .5f) / scale;
        float y = (screenY - (height - 720 * scale) * .5f) / scale;
        float half = Math.max(24 * density / scale, 17.375f);
        // Imported sprites, not Flash buttons. Background bounds in stage px:
        // Prev [236.65,606.75,271.4,641.5], Next [1007.45,605.85,1042.2,640.6].
        if ((Math.abs(x - 254.025f) <= half && Math.abs(y - 624.125f) <= half) ||
            (y >= 590 && y <= 690 && x >= 0 && x < 1280f / 3)) return -1;
        if ((Math.abs(x - 1024.825f) <= half && Math.abs(y - 623.225f) <= half) ||
            (y >= 590 && y <= 690 && x > 2560f / 3 && x <= 1280)) return 1;
        // Captured loading frames also show the stage stretched to a wide
        // viewport; accept those prompt locations until device mapping is proven.
        float stretchX = screenX * 1280f / width, stretchY = screenY * 720f / height;
        float hx = Math.max(17.375f, 24 * density * 1280f / width);
        float hy = Math.max(17.375f, 24 * density * 720f / height);
        if (Math.abs(stretchX - 254.025f) <= hx && Math.abs(stretchY - 624.125f) <= hy) return -1;
        if (Math.abs(stretchX - 1024.825f) <= hx && Math.abs(stretchY - 623.225f) <= hy) return 1;
        return 0;
    }

    boolean key(KeyEvent e) {
        int code = e.getKeyCode(), action = e.getAction();
        if (code == KeyEvent.KEYCODE_VOLUME_UP || code == KeyEvent.KEYCODE_VOLUME_DOWN ||
            code == KeyEvent.KEYCODE_VOLUME_MUTE || code == KeyEvent.KEYCODE_HEADSETHOOK ||
            (code >= KeyEvent.KEYCODE_MEDIA_PLAY_PAUSE && code <= KeyEvent.KEYCODE_MEDIA_FAST_FORWARD)) return false;
        boolean isLeft = code == KeyEvent.KEYCODE_DPAD_LEFT;
        boolean isRight = code == KeyEvent.KEYCODE_DPAD_RIGHT;
        boolean active = live();
        if (action == KeyEvent.ACTION_UP && ((isLeft && leftHeld != 0) || (isRight && rightHeld != 0))) {
            if (isLeft) leftHeld = 0; else rightHeld = 0;
            return true;
        }
        if (!active) return false;
        if ((isLeft || isRight) && action == KeyEvent.ACTION_DOWN && e.getRepeatCount() == 0 && !e.isCanceled()) {
            if (isLeft) leftHeld = 1; else rightHeld = 1;
            post(isLeft ? -1 : 1);
        }
        return true; // no gameplay input while loading
    }

    boolean motion(MotionEvent e) {
        if (!live()) { hat = 0; return false; }
        int next = e.getAxisValue(MotionEvent.AXIS_HAT_X) < -.5f ? -1 :
                   e.getAxisValue(MotionEvent.AXIS_HAT_X) > .5f ? 1 : 0;
        if (next != 0 && next != hat) post(next);
        hat = next;
        return true;
    }
}
