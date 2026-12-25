package org.json;
import java.util.LinkedHashMap;
import java.util.Map;
/** Enough of it for a manifest: objects, plain strings, whole numbers. */
public class JSONObject {
    private final Map<String, Object> values = new LinkedHashMap<>();
    private static String text;
    private static int at;
    private JSONObject() { }
    public JSONObject(String source) { text = source; at = 0; values.putAll(((JSONObject) value()).values); }
    private static char next() { while (Character.isWhitespace(text.charAt(at))) ++at; return text.charAt(at); }
    private static Object value() {
        char c = next();
        if (c == '"') { int end = text.indexOf('"', ++at); String result = text.substring(at, end); at = end + 1; return result; }
        if (c != '{') { int start = at; while (Character.isDigit(text.charAt(at))) ++at; return Long.parseLong(text.substring(start, at)); }
        JSONObject result = new JSONObject();
        ++at;
        while (next() != '}') { String key = (String) value(); next(); ++at; result.values.put(key, value()); if (next() == ',') ++at; }
        ++at;
        return result;
    }
    public JSONObject getJSONObject(String key) { return (JSONObject) values.get(key); }
    public String getString(String key) { return (String) values.get(key); }
    public long getLong(String key) { return (Long) values.get(key); }
    public java.util.Iterator<String> keys() { return values.keySet().iterator(); }
}
