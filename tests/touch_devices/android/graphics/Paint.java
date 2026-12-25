package android.graphics;
public class Paint { public static final int ANTI_ALIAS_FLAG=1; public enum Align { LEFT,CENTER,RIGHT } public enum Style { FILL,STROKE,FILL_AND_STROKE }
    public Paint(int f) {} public void setTextAlign(Align a) {} public void setColor(int c) {} public void setTextSize(float s) {} public float getTextSize() { return 1; } public float measureText(String s) { return 0; }
    public void setStyle(Style s) {} public void setStrokeWidth(float w) {} public float ascent() { return 0; } public float descent() { return 0; } }
