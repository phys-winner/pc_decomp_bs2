package org.bioshock2.port;

import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.Charset;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileAlreadyExistsException;
import java.nio.file.AtomicMoveNotSupportedException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.NoSuchFileException;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.ArrayList;
import java.util.Arrays;

/** Prepares native graphics and protects saved settings across Android process restarts. */
final class NativeProfile {
    interface Template { InputStream open() throws IOException; }

    private static File child(File parent, String name) throws IOException {
        File[] children = parent.listFiles();
        if (children == null) throw new IOException("Cannot read profile directory: " + parent);
        File found = null;
        for (File candidate : children) {
            if (!candidate.getName().equalsIgnoreCase(name)) continue;
            if (found != null) throw new IOException("Ambiguous profile path: " + parent + "/" + name);
            found = candidate;
        }
        return found != null ? found : new File(parent, name);
    }

    static boolean initialize(File profile, int width, int height, Template template) throws IOException {
        return initialize(profile, width, height, template, null);
    }

    static boolean initialize(File profile, int width, int height, Template template, String language) throws IOException {
        if (language != null && !language.matches("int|deu|fra|esp|ita|rus")) throw new IOException("Invalid game language");
        if (width < 8 || height < 8 || width > 8192 || height > 8192 || width < height)
            throw new IOException("Invalid fullscreen dimensions: " + width + "x" + height);
        Path profileRoot = profile.toPath().toRealPath();
        File folder = profile;
        for (String name : new String[]{"AppData", "Roaming", "Bioshock2Steam"}) {
            folder = child(folder, name);
            requireWithinProfile(profileRoot, folder);
            if (!folder.isDirectory() && !folder.mkdir())
                throw new IOException("Cannot create game configuration directory: " + folder);
        }
        File running = child(folder, "Running.ini");

        File target = child(folder, "Bioshock2SP.ini");
        requireWithinProfile(profileRoot, target);
        if (target.isFile()) {
            resizeFullscreen(target, width, height, language);
            if (!child(folder, "Bioshock2SP.ini.potato-restore").exists()) {
                byte[] before = Files.readAllBytes(target.toPath());
                replaceFile(folder, target, before, textureStreaming(before));
            }
            protectAndroidConfiguration(profileRoot, folder, running);
            return false;
        }
        if (target.exists()) throw new IOException("Game configuration is not a file: " + target);
        byte[] original;
        try (InputStream input = template.open(); ByteArrayOutputStream output = new ByteArrayOutputStream()) {
            byte[] buffer = new byte[8192];
            for (int count; (count = input.read(buffer)) != -1;) output.write(buffer, 0, count);
            original = output.toByteArray();
        }
        byte[] configured = textureStreaming(fullscreen(original, width, height, true, language));
        Path temporary = Files.createTempFile(folder.toPath(), "bioshock-profile-", ".tmp");
        try {
            try (FileOutputStream output = new FileOutputStream(temporary.toFile())) {
                output.write(configured);
                output.getFD().sync();
            }
            // No REPLACE_EXISTING: an existing original profile always wins.
            try { Files.move(temporary, target.toPath()); }
            catch (FileAlreadyExistsException existing) {
                if (!target.isFile()) throw existing;
                protectAndroidConfiguration(profileRoot, folder, running);
                return false;
            }
            try {
                protectAndroidConfiguration(profileRoot, folder, running);
            } catch (IOException failure) {
                // Only our newly committed INI belongs to this transaction.
                // Leave no unprotected seed that a retry would mistake for an existing profile.
                try { Files.delete(target.toPath()); }
                catch (IOException cleanup) { failure.addSuppressed(cleanup); }
                throw failure;
            }
            return true;
        } finally {
            Files.deleteIfExists(temporary);
        }
    }

    static void seedUserDefaults(File profile, Template user, Template localUser) throws IOException {
        Path profileRoot = profile.toPath().toRealPath();
        File folder = profile;
        for (String part : new String[]{"AppData", "Roaming", "Bioshock2Steam"}) {
            folder = child(folder, part);
            requireWithinProfile(profileRoot, folder);
        }
        String[] names = {"User.ini", "LocalUser.ini"};
        Template[] templates = {user, localUser};
        for (int i = 0; i < names.length; ++i) {
            File target = child(folder, names[i]);
            requireWithinProfile(profileRoot, target);
            if (target.exists()) {
                if (!target.isFile()) throw new IOException("Game configuration is not a file: " + target);
                continue;
            }
            try (InputStream input = templates[i].open()) {
                try { Files.copy(input, target.toPath()); }
                catch (FileAlreadyExistsException existing) { /* Existing profile wins. */ }
            }
        }
    }

    /** Patch only the control bindings, preserving the original encoding and all other lines. */
    static synchronized void applyControlBindings(File profile, boolean duckHold, boolean aimHold, int keys) throws IOException {
        if (!profile.isDirectory()) return;
        Path root = profile.toPath().toRealPath();
        File folder = profile;
        for (String part : new String[]{"AppData", "Roaming", "Bioshock2Steam"}) {
            folder = child(folder, part);
            if (!folder.isDirectory()) return;
            requireWithinProfile(root, folder);
        }
        File target = child(folder, "User.ini");
        requireWithinProfile(root, target);
        if (!target.isFile()) return;
        byte[] before = Files.readAllBytes(target.toPath());
        byte[] after = controlBindings(before, duckHold, aimHold, keys);
        if (Arrays.equals(before, after)) return;
        File backup = child(folder, "User.ini.w41-controls.bak");
        requireWithinProfile(root, backup);
        if (!backup.exists()) {
            try { Files.write(backup.toPath(), before, java.nio.file.StandardOpenOption.CREATE_NEW); }
            catch (FileAlreadyExistsException existing) { /* First backup wins. */ }
        }
        Path temporary = Files.createTempFile(folder.toPath(), "bioshock-controls-", ".tmp");
        try {
            try (FileOutputStream stream = new FileOutputStream(temporary.toFile())) {
                stream.write(after); stream.getFD().sync();
            }
            if (!Arrays.equals(before, Files.readAllBytes(target.toPath())))
                throw new IOException("User.ini changed while updating controls; retry at next launch");
            try { Files.move(temporary, target.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING); }
            catch (AtomicMoveNotSupportedException unavailable) {
                Files.move(temporary, target.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
        } finally { Files.deleteIfExists(temporary); }
    }

    /** The key page's "Defaults" button reads DefUser_*.ini again. Those files of the private content view get the port's bindings
     * too: a copy takes the place of the link, the prepared files behind the links stay as they are. */
    static void applyDefaultBindings(File binaries, boolean duckHold, boolean aimHold, int keys) throws IOException {
        File[] files = binaries.listFiles((folder, name) -> name.matches("(?i)DefUser.*\\.ini"));
        if (files == null) return;
        for (File file : files) {
            byte[] before = Files.readAllBytes(file.toPath()), after = controlBindings(before, duckHold, aimHold, keys);
            if (Arrays.equals(before, after)) continue;
            Path temporary = Files.createTempFile(binaries.toPath(), "bioshock-controls-", ".tmp");
            try {
                Files.write(temporary, after);
                Files.move(temporary, file.toPath(), StandardCopyOption.REPLACE_EXISTING);
            } finally { Files.deleteIfExists(temporary); }
        }
    }

    static byte[] controlBindings(byte[] before, boolean duckHold, boolean aimHold, int keys) throws IOException {
        Charset encoding = StandardCharsets.UTF_8;
        int bom = 0;
        if (before.length >= 2 && before[0] == (byte)0xff && before[1] == (byte)0xfe) {
            encoding = StandardCharsets.UTF_16LE; bom = 2;
        } else if (before.length >= 2 && before[0] == (byte)0xfe && before[1] == (byte)0xff) {
            encoding = StandardCharsets.UTF_16BE; bom = 2;
        } else if (before.length >= 3 && before[0] == (byte)0xef && before[1] == (byte)0xbb && before[2] == (byte)0xbf) bom = 3;
        String text;
        try { text = encoding.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
            .onUnmappableCharacter(CodingErrorAction.REPORT).decode(ByteBuffer.wrap(before,bom,before.length-bom)).toString(); }
        catch (CharacterCodingException invalid) { throw new IOException("Invalid User.ini encoding", invalid); }
        StringBuilder out = new StringBuilder();
        String section = "";
        for (String line : text.split("(?<=\\n)", -1)) {
            String clean = line.trim();
            if (clean.startsWith("[") && clean.endsWith("]")) section = clean.substring(1, clean.length()-1);
            int equals = line.indexOf('=');
            if (equals >= 0) {
                String key = line.substring(0, equals).trim();
                String value = line.substring(equals+1).trim();
                String replacement = null;
                if (section.equalsIgnoreCase("Engine.Input") && key.equalsIgnoreCase("Aliases[13]") &&
                    (value.equals("(Command=\"Toggle bDuck|Axis aUp Speed=-1200.0\",Alias=Duck)") ||
                     value.equals("(Command=\"Button bDuck\",Alias=Duck)")))
                    replacement = duckHold ? "(Command=\"Button bDuck\",Alias=Duck)" : "(Command=\"Toggle bDuck|Axis aUp Speed=-1200.0\",Alias=Duck)";
                if ((section.equalsIgnoreCase("Default") || section.equalsIgnoreCase("GathererChoice")) && key.equalsIgnoreCase("T") &&
                    (value.isEmpty() || value.equalsIgnoreCase("ZoomCycle") || value.equalsIgnoreCase("ZoomCycle | onRelease ZoomCycle")))
                    replacement = aimHold ? "ZoomCycle | onRelease ZoomCycle" : "ZoomCycle";
                // Community keys: only the shipped value and ours are ever replaced, a player's own binding stays.
                if (section.equalsIgnoreCase("Default")) {
                    if (key.equalsIgnoreCase("F9") && (value.isEmpty() || value.equalsIgnoreCase("InjectBioAmmo")))
                        replacement = (keys & AssignableActions.KEY_EVE) != 0 ? "InjectBioAmmo" : "";
                    if (key.equalsIgnoreCase("F10") && (value.isEmpty() || value.equalsIgnoreCase("SetFOV 105")))
                        replacement = (keys & AssignableActions.KEY_FOV) != 0 ? "SetFOV 105" : "";
                }
                if (section.equalsIgnoreCase("ContainerUIActive")) {
                    for (int slot = 0; slot < 3; slot++) if (key.equalsIgnoreCase("F"+(slot+6)) &&
                        (value.isEmpty() || value.equalsIgnoreCase("EquipAbility"+(slot+6)) ||
                         value.equalsIgnoreCase("CollectContainerItemInSlot " + slot)))
                        replacement = (keys & AssignableActions.KEY_CONTAINER) != 0 ? "CollectContainerItemInSlot " + slot :
                            "EquipAbility" + (slot+6);
                }
                if (replacement != null && !replacement.equals(value)) {
                    String raw = line.substring(equals+1);
                    int start=0,end=raw.length();
                    while(start<end && (raw.charAt(start)==' '||raw.charAt(start)=='\t'))start++;
                    while(end>start && Character.isWhitespace(raw.charAt(end-1)))end--;
                    line=line.substring(0,equals+1)+raw.substring(0,start)+replacement+raw.substring(end);
                }
            }
            out.append(line);
        }
        byte[] body = out.toString().getBytes(encoding);
        byte[] result = Arrays.copyOf(before, bom+body.length);
        System.arraycopy(body,0,result,bom,body.length);
        return result;
    }

    private static void requireWithinProfile(Path profileRoot, File file) throws IOException {
        Path path = file.toPath();
        path = Files.exists(path, LinkOption.NOFOLLOW_LINKS) ? path.toRealPath()
            : file.getParentFile().toPath().toRealPath().resolve(file.getName());
        if (!path.startsWith(profileRoot))
            throw new IOException("Game configuration escapes the selected profile: " + file);
    }

    private static void resizeFullscreen(File target, int width, int height, String language) throws IOException {
        byte[] original = Files.readAllBytes(target.toPath()), configured;
        try { configured = fullscreen(original, width, height, false, language); }
        catch (IOException unknownFormat) { if (language != null) throw unknownFormat; return; }
        if (Arrays.equals(original, configured)) return;
        Path temporary = Files.createTempFile(target.getParentFile().toPath(), "bioshock-display-", ".tmp");
        try {
            try (FileOutputStream output = new FileOutputStream(temporary.toFile())) {
                output.write(configured);
                output.getFD().sync();
            }
            if (!Arrays.equals(original, Files.readAllBytes(target.toPath())))
                throw new IOException("Game configuration changed while updating fullscreen dimensions");
            try { Files.move(temporary, target.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING); }
            catch (AtomicMoveNotSupportedException unavailable) {
                Files.move(temporary, target.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
        } finally {
            Files.deleteIfExists(temporary);
        }
    }

    private static boolean markerExists(File marker, boolean empty) throws IOException {
        BasicFileAttributes attributes;
        try { attributes = Files.readAttributes(marker.toPath(), BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS); }
        catch (NoSuchFileException absent) { return false; }
        if (!attributes.isRegularFile() || (empty && attributes.size() != 0))
            throw new IOException("Unrecognized game runtime marker; preserved: " + marker);
        return true;
    }

    private static void protectAndroidConfiguration(Path profileRoot, File folder, File running) throws IOException {
        requireWithinProfile(profileRoot, folder); // BS2: keep original bootstrap markers untouched.
    }

    private static void keepConfiguration(File folder) throws IOException {
        // The original bootstrap deletes Bioshock2SP.ini and User.ini when both
        // Running.ini and this native marker are absent. FirstRun remains untouched.
        File marker = child(folder, "DoNotDelete.ini");
        if (markerExists(marker, false)) return;
        boolean created = false;
        try {
            Files.createFile(marker.toPath());
            created = true;
            try (FileOutputStream output = new FileOutputStream(marker, true)) {
                output.getFD().sync();
            }
        } catch (FileAlreadyExistsException existing) {
            if (!markerExists(marker, false)) throw existing;
        } catch (IOException failure) {
            if (created) {
                try { Files.delete(marker.toPath()); }
                catch (IOException cleanup) { failure.addSuppressed(cleanup); }
            }
            throw failure;
        }
    }

    static boolean seedMobileShaders(File profile, boolean enabled, Template template) throws IOException {
        if (!enabled) return false;
        File folder = child(profile, "ShaderCache-mobile-v3");
        if (!folder.isDirectory() && !folder.mkdir())
            throw new IOException("Cannot create mobile shader cache directory: " + folder);
        File target = child(folder, "ShaderCache.pcs");
        if (target.isFile()) return false;
        if (target.exists()) throw new IOException("Mobile shader cache is not a file: " + target);
        Path temporary = Files.createTempFile(folder.toPath(), "bioshock-shader-seed-", ".tmp");
        try {
            try (InputStream input = template.open(); FileOutputStream output = new FileOutputStream(temporary.toFile())) {
                byte[] buffer = new byte[16384];
                for (int count; (count = input.read(buffer)) != -1;) output.write(buffer, 0, count);
                output.getFD().sync();
            }
            // Existing engine progress always wins, including a file created during copying.
            try { Files.move(temporary, target.toPath()); }
            catch (FileAlreadyExistsException existing) {
                if (!target.isFile()) throw existing;
                return false;
            }
            return true;
        } finally {
            Files.deleteIfExists(temporary);
        }
    }

    private static byte[] fullscreen(byte[] original, int width, int height) throws IOException {
        return fullscreen(original, width, height, true);
    }

    private static byte[] fullscreen(byte[] original, int width, int height, boolean seed) throws IOException {
        return fullscreen(original, width, height, seed, null);
    }

    private static byte[] fullscreen(byte[] original, int width, int height, boolean seed, String language) throws IOException {
        Charset encoding = StandardCharsets.UTF_8;
        int bom = 0;
        if (original.length >= 2 && original[0] == (byte)0xff && original[1] == (byte)0xfe) {
            encoding = StandardCharsets.UTF_16LE; bom = 2;
        } else if (original.length >= 2 && original[0] == (byte)0xfe && original[1] == (byte)0xff) {
            encoding = StandardCharsets.UTF_16BE; bom = 2;
        } else if (original.length >= 3 && original[0] == (byte)0xef && original[1] == (byte)0xbb && original[2] == (byte)0xbf) {
            bom = 3;
        }
        String text;
        try {
            text = encoding.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT)
                .decode(ByteBuffer.wrap(original, bom, original.length - bom)).toString();
        } catch (CharacterCodingException invalid) {
            throw new IOException("Invalid game configuration template encoding", invalid);
        }
        if (!seed) {
            boolean client = false;
            for (String line : text.split("[\\r\\n]+")) {
                String clean = line.trim();
                if (clean.startsWith("[") && clean.endsWith("]"))
                    client = clean.equalsIgnoreCase("[WinDrv.WindowsClient]");
                else if (client) {
                    int equals = clean.indexOf('=');
                    if (equals >= 0 && clean.substring(0, equals).trim().equalsIgnoreCase("FullscreenViewportY")) {
                        String value = clean.substring(equals + 1).split(";", 2)[0].trim();
                        int selectedHeight;
                        try { selectedHeight = Integer.parseInt(value); }
                        catch (NumberFormatException invalid) { throw new IOException("Invalid fullscreen height", invalid); }
                        long selectedWidth = ((long)selectedHeight * width + height / 2) / height;
                        if (selectedHeight < 8 || selectedHeight > 8192 || selectedWidth < 8 || selectedWidth > 8192)
                            throw new IOException("Fullscreen resolution exceeds display limits");
                        width = (int)selectedWidth;
                        height = selectedHeight;
                        break;
                    }
                }
            }
        }
        // Touch starts in PC mode. Preserve the player's Xbox controller selection on later launches.
        String[] keys = {"FullscreenViewportX", "FullscreenViewportY", "StartupFullscreen", "UseController"};
        String[] values = {Integer.toString(width), seed ? Integer.toString(height) : null, seed ? "True" : null, seed ? "False" : null};
        String[] lowKeys = {"HighDetailShaders", "Shadows", "RealTimeReflection", "UseRippleSystem",
            "UseHighDetailSoftParticles", "UseSpecCubeMap", "UseDistortion", "UseHighDetailPostProcEffects",
            "TextureDetail", "ForceGlobalLighting", "HorizontalFOVLock"};
        // Start from PCOptionsData.LowQuality with the effects that fit the Mali-G76 GPU budget in Medical and Fisheries.
        // HorizontalFOVLock (patch 1.1, default on) keeps the 4:3 horizontal angle, so a 20:9 phone loses 40 % of
        // the vertical view; off keeps the 4:3 vertical angle and widens the horizontal one (Hor+, wiki note 13 D4).
        // Only a new profile is seeded: a player's saved choice in Graphics Options always wins.
        String[] lowValues = {"False", "False", "True", "True",
            "True", "True", "False", "False",
            "Medium", "False", "False"};
        String[] actorKeys = {"HighDetailActors", "SuperHighDetailActors"};
        boolean[] lowSeen = new boolean[lowKeys.length];
        int renderEnd = -1;
        int[] counts = new int[keys.length];
        int sections = 0;
        boolean selected = false;
        boolean render = false;
        boolean renderDevice = false;
        boolean engine = false;
        int languages = 0;
        StringBuilder changed = new StringBuilder(text.length());
        for (int start = 0; start < text.length();) {
            int end = start;
            while (end < text.length() && text.charAt(end) != '\r' && text.charAt(end) != '\n') ++end;
            int next = end;
            if (next < text.length() && text.charAt(next) == '\r') ++next;
            if (next < text.length() && text.charAt(next) == '\n') ++next;
            String line = text.substring(start, end), clean = line.trim();
            if (clean.startsWith("[") && clean.endsWith("]")) {
                if (render) renderEnd = changed.length();
                selected = clean.equalsIgnoreCase("[WinDrv.WindowsClient]");
                render = false;
                renderDevice = false;
                engine = clean.equalsIgnoreCase("[Engine.Engine]");
                if (selected) ++sections;
            } else if (selected || render || renderDevice || engine) {
                int equals = line.indexOf('=');
                if (equals >= 0) {
                    String key = line.substring(0, equals).trim();
                    String[] targets = engine ? new String[]{"RenderDevice"} : selected ? keys : render ? lowKeys : actorKeys;
                    for (int index = 0; index < targets.length; ++index) {
                        if (!key.equalsIgnoreCase(targets[index])) continue;
                        if (engine) ++languages;
                        else if (selected) ++counts[index];
                        else if (render) lowSeen[index] = true;
                        if (selected && values[index] == null) continue;
                        int begin = equals + 1;
                        while (begin < line.length() && Character.isWhitespace(line.charAt(begin))) ++begin;
                        int finish = line.indexOf(';', begin);
                        if (finish < 0) finish = line.length();
                        while (finish > begin && Character.isWhitespace(line.charAt(finish - 1))) --finish;
                        line = line.substring(0, begin) + (engine ? "BioDrv.BioRenderDevice" : selected ? values[index] : render ? lowValues[index] : "False") + line.substring(finish);
                    }
                }
            }
            changed.append(line).append(text, end, next);
            start = next;
        }
        if (sections != 1 || counts[0] != 1 || counts[1] != 1 || counts[2] != 1)
            throw new IOException("Game configuration template lacks unique fullscreen settings");
        if (languages != 1) throw new IOException("Game configuration lacks a unique render device setting");
        if (render) renderEnd = changed.length();
        if (renderEnd >= 0) {
            String newline = text.contains("\r\n") ? "\r\n" : "\n";
            StringBuilder missing = new StringBuilder();
            if (renderEnd > 0 && changed.charAt(renderEnd - 1) != '\n' && changed.charAt(renderEnd - 1) != '\r')
                missing.append(newline);
            for (int index = 0; index < lowKeys.length; ++index)
                if (!lowSeen[index]) missing.append(lowKeys[index]).append('=').append(lowValues[index]).append(newline);
            changed.insert(renderEnd, missing);
        }
        byte[] body = changed.toString().getBytes(encoding);
        byte[] result = new byte[bom + body.length];
        System.arraycopy(original, 0, result, 0, bom);
        System.arraycopy(body, 0, result, bom, body.length);
        return result;
    }

    /** One graphics key written while potato is on. axis 0/1 are the landscape viewport; -1 uses value. */
    private static final class Knob {
        final String section;
        final String key;
        final String value;
        final int axis;
        Knob(String section, String key, String value, int axis) {
            this.section = section;
            this.key = key;
            this.value = value;
            this.axis = axis;
        }
    }

    private static final String[] POTATO_SECTIONS = {
        "WinDrv.WindowsClient",
        "Engine.RenderConfig",
        "BioDrv.BioRenderDevice",
        "D3DDrv10.D3DRenderDevice10"
    };

    /* PC heights from r10_dxgi.c pc_modes. Width is aspect-scaled to the display; do not edit that list. */
    private static final int[][] PC_MODES = {
        {640, 480}, {800, 600}, {1024, 768}, {1152, 864}, {1280, 720}, {1280, 768}, {1280, 800}, {1280, 960},
        {1280, 1024}, {1360, 768}, {1366, 768}, {1440, 900}, {1560, 720}, {1600, 900}, {1600, 1200}, {1680, 1050},
        {1920, 1080}, {2340, 1080}
    };

    // Viewport comes from the display_modes row nearest 2/3 of the current height.
    // RenderConfig TextureDetail=Low is what sub_10ADD320 case 1 expands into the Low texture bytes.
    // TextureDetailInterface stays unset: every preset forces that byte to Normal.
    private static final Knob[] POTATO = {
        new Knob("WinDrv.WindowsClient", "FullscreenViewportX", null, 0),
        new Knob("WinDrv.WindowsClient", "FullscreenViewportY", null, 1),
        new Knob("WinDrv.WindowsClient", "Decals", "False", -1),
        new Knob("WinDrv.WindowsClient", "Coronas", "False", -1),
        new Knob("WinDrv.WindowsClient", "TextureDetailWorld", "Low", -1),
        new Knob("WinDrv.WindowsClient", "TextureDetailWeaponSkin", "Low", -1),
        new Knob("WinDrv.WindowsClient", "TextureDetailPlayerSkin", "Low", -1),
        new Knob("WinDrv.WindowsClient", "TextureDetailTerrain", "Low", -1),
        new Knob("WinDrv.WindowsClient", "TextureDetailRenderMap", "Low", -1),
        new Knob("Engine.RenderConfig", "HighDetailShaders", "False", -1),
        new Knob("Engine.RenderConfig", "Shadows", "False", -1),
        new Knob("Engine.RenderConfig", "RealTimeReflection", "False", -1),
        new Knob("Engine.RenderConfig", "UseDistortion", "False", -1),
        new Knob("Engine.RenderConfig", "UseHighDetailPostProcEffects", "False", -1),
        new Knob("Engine.RenderConfig", "UseHighDetailSoftParticles", "False", -1),
        new Knob("Engine.RenderConfig", "UseRippleSystem", "False", -1),
        new Knob("Engine.RenderConfig", "HardwareOcclusion", "False", -1),
        new Knob("Engine.RenderConfig", "BloomStar", "False", -1),
        new Knob("Engine.RenderConfig", "FluidSurfaceDetail", "Off", -1),
        new Knob("Engine.RenderConfig", "DynamicShadowDetail", "Off", -1),
        new Knob("Engine.RenderConfig", "StreamingDistanceScale", "250", -1),
        new Knob("Engine.RenderConfig", "TextureDetail", "Low", -1),
        new Knob("BioDrv.BioRenderDevice", "LevelOfAnisotropy", "1", -1),
        new Knob("BioDrv.BioRenderDevice", "HighDetailActors", "False", -1),
        new Knob("BioDrv.BioRenderDevice", "SuperHighDetailActors", "False", -1),
        new Knob("BioDrv.BioRenderDevice", "UseHighDetailShadowMaps", "False", -1),
        new Knob("D3DDrv10.D3DRenderDevice10", "LevelOfAnisotropy", "1", -1),
        new Knob("D3DDrv10.D3DRenderDevice10", "HighDetailActors", "False", -1),
        new Knob("D3DDrv10.D3DRenderDevice10", "SuperHighDetailActors", "False", -1),
        new Knob("D3DDrv10.D3DRenderDevice10", "UseHighDetailShadowMaps", "False", -1)
    };

    private static final String[] SHARED_SECTIONS = { "SharedOptions" };

    private static final Knob[] SHARED = {
        new Knob("SharedOptions", "ViewportX", null, 0),
        new Knob("SharedOptions", "ViewportY", null, 1)
    };

    /** AF is a game sampler request, applied before potato captures its restore baseline. */
    static synchronized void applyPotato(File profile, boolean on, int width, int height, int anisotropy) throws IOException {
        int level = anisotropy == 1 || anisotropy == 4 || anisotropy == 8 || anisotropy == 16 ? anisotropy : 16;
        Path root = profile.toPath().toRealPath();
        File folder = profile;
        for (String part : new String[]{"AppData", "Roaming", "Bioshock2Steam"}) {
            folder = child(folder, part);
            requireWithinProfile(root, folder);
        }
        File target = child(folder, "Bioshock2SP.ini");
        File sidecar = child(folder, "Bioshock2SP.ini.potato-restore");
        requireWithinProfile(root, target);
        requireWithinProfile(root, sidecar);
        String[] sections = {"BioDrv.BioRenderDevice", "D3DDrv10.D3DRenderDevice10"};
        if (sidecar.exists()) {
            // Validate the entire sidecar first; change only AF originals and their section flags.
            byte[] before = Files.readAllBytes(sidecar.toPath());
            parseSidecar(before);
            String text = new String(before, StandardCharsets.UTF_8);
            for (String section : sections) {
                text = text.replaceAll("(?m)^[PM]\\t" + java.util.regex.Pattern.quote(section) +
                    "\\tLevelOfAnisotropy(?:\\t[^\\r\\n]*)?\\r?$",
                    java.util.regex.Matcher.quoteReplacement("P\t" + section + "\tLevelOfAnisotropy\t" + level));
                text = text.replace("S\t" + section + "\t0", "S\t" + section + "\t1");
            }
            byte[] after = text.getBytes(StandardCharsets.UTF_8);
            parseSidecar(after);
            replaceFile(folder, sidecar, before, after);
        } else {
            byte[] before = Files.readAllBytes(target.toPath());
            Knob[] knobs = {new Knob(sections[0], "LevelOfAnisotropy", null, -1),
                new Knob(sections[1], "LevelOfAnisotropy", null, -1)};
            String value = Integer.toString(level);
            String decoded = decodeIni(before).text;
            replaceFile(folder, target, before, potatoBytes(before, knobs, sections,
                new String[]{value, value}, null, decoded.endsWith("\n") || decoded.endsWith("\r")));
        }
        applyPotato(profile, on, width, height);
        Log.i("BioShock2", "[settings-af] selected=" + level + " effective=" + (on ? 1 : level) + " potato=" + on);
    }

    /**
     * Patches Bioshock2SP.ini and Shared.ini. The first on-launch stores each original value
     * in Bioshock2SP.ini.potato-restore (format 2) and then writes the potato values. Later
     * on-launches keep that sidecar and size the viewport from the stored original, so a second
     * on does not shrink again. Off with a sidecar restores both files, deletes Shared.ini when
     * potato created it, and deletes the sidecar. Off without a sidecar does not touch either file.
     */
    static synchronized void applyPotato(File profile, boolean on, int width, int height) throws IOException {
        if (profile == null || !profile.isDirectory()) {
            logPotato(on ? "on" : "off", 0);
            return;
        }
        Path root = profile.toPath().toRealPath();
        File folder = profile;
        for (String part : new String[]{"AppData", "Roaming", "Bioshock2Steam"}) {
            folder = child(folder, part);
            if (!folder.isDirectory()) {
                logPotato(on ? "on" : "off", 0);
                if (on) throw new IOException("Game configuration directory is missing: " + folder);
                return;
            }
            requireWithinProfile(root, folder);
        }
        File target = child(folder, "Bioshock2SP.ini");
        File shared = child(folder, "Shared.ini");
        File sidecar = child(folder, "Bioshock2SP.ini.potato-restore");
        requireWithinProfile(root, target);
        requireWithinProfile(root, shared);
        requireWithinProfile(root, sidecar);
        if (sidecar.exists() && !sidecar.isFile())
            throw new IOException("Potato restore sidecar is not a file: " + sidecar);
        if (shared.exists() && !shared.isFile())
            throw new IOException("Shared.ini is not a file: " + shared);
        if (!on && !sidecar.isFile()) {
            logPotato("off", 0);
            return;
        }
        if (!target.isFile()) {
            logPotato(on ? "on" : "off", 0);
            throw new IOException("Bioshock2SP.ini is missing; potato graphics not applied");
        }
        int keys = POTATO.length + SHARED.length;
        byte[] before = Files.readAllBytes(target.toPath());
        if (on) {
            int[] viewport;
            if (!sidecar.isFile()) {
                byte[] sharedBefore = shared.isFile() ? Files.readAllBytes(shared.toPath()) : null;
                viewport = potatoSize(width, height,
                    iniValue(sharedBefore, "SharedOptions", "ViewportX"),
                    iniValue(sharedBefore, "SharedOptions", "ViewportY"),
                    iniValue(before, "WinDrv.WindowsClient", "FullscreenViewportX"),
                    iniValue(before, "WinDrv.WindowsClient", "FullscreenViewportY"));
                writeNewFile(folder, sidecar, captureSidecar(before, sharedBefore));
            } else {
                Restore prior = parseSidecar(Files.readAllBytes(sidecar.toPath()));
                viewport = potatoSize(width, height, prior.sharedValues[0], prior.sharedValues[1], prior.values[0], prior.values[1]);
            }
            String[] gameValues = knobValues(POTATO, viewport[0], viewport[1]);
            String[] sharedValues = knobValues(SHARED, viewport[0], viewport[1]);
            replaceFile(folder, target, before, potatoBytes(before, POTATO, POTATO_SECTIONS, gameValues, null, true));
            if (!shared.isFile()) {
                writeNewFile(folder, shared, newSharedIni(sharedValues[0], sharedValues[1]));
            } else {
                byte[] sharedBefore = Files.readAllBytes(shared.toPath());
                replaceFile(folder, shared, sharedBefore, potatoBytes(sharedBefore, SHARED, SHARED_SECTIONS, sharedValues, null, true));
            }
            logPotato("on", keys);
            return;
        }
        Restore restore = parseSidecar(Files.readAllBytes(sidecar.toPath()));
        replaceFile(folder, target, before, potatoBytes(before, POTATO, POTATO_SECTIONS, restore.values, restore.sectionPresent, restore.endedWithNewline));
        if (!restore.sharedPresent) {
            if (shared.exists() && !shared.delete() && shared.exists())
                throw new IOException("Cannot delete Shared.ini: " + shared);
        } else {
            if (!shared.isFile())
                throw new IOException("Shared.ini is missing; potato graphics not restored");
            byte[] sharedBefore = Files.readAllBytes(shared.toPath());
            replaceFile(folder, shared, sharedBefore, potatoBytes(sharedBefore, SHARED, SHARED_SECTIONS, restore.sharedValues, restore.sharedSectionPresent, restore.sharedEndedWithNewline));
        }
        if (!sidecar.delete() && sidecar.exists())
            throw new IOException("Cannot delete potato restore sidecar: " + sidecar);
        logPotato("restored", keys);
    }

    private static void logPotato(String state, int keys) {
        Log.i("BioShock2", "potato " + state + ", " + keys + " keys");
    }

    private static int[] landscape(int width, int height) {
        if (width < height) {
            int swap = width;
            width = height;
            height = swap;
        }
        if (width < 8) width = 8;
        if (height < 8) height = 8;
        if (width > 8192) width = 8192;
        if (height > 8192) height = 8192;
        return new int[]{width, height};
    }

    /** r10_dxgi.c display_modes: aspect-scaled PC heights, then the display, sorted by area. */
    private static int[][] displayModes(int surfaceW, int surfaceH) {
        ArrayList<int[]> modes = new ArrayList<int[]>();
        int count = PC_MODES.length + 1;
        for (int i = 0; i < count; i++) {
            int h = i == PC_MODES.length ? surfaceH : PC_MODES[i][1];
            long w = ((long) h * surfaceW + surfaceH / 2L) / surfaceH;
            if (w < 8L || w > 8192L || h > surfaceH) continue;
            boolean duplicate = false;
            for (int j = 0; j < modes.size(); j++) {
                int[] have = modes.get(j);
                if (have[0] == w && have[1] == h) {
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) continue;
            modes.add(new int[]{(int) w, h});
        }
        for (int i = 1; i < modes.size(); i++) {
            int j = i;
            while (j > 0) {
                int[] later = modes.get(j);
                int[] earlier = modes.get(j - 1);
                if ((long) later[0] * later[1] >= (long) earlier[0] * earlier[1]) break;
                modes.set(j, earlier);
                modes.set(j - 1, later);
                j--;
            }
        }
        return modes.toArray(new int[modes.size()][]);
    }

    /** sub_1129C280: first mode seeds; replace only when both axis deltas are <= the current best. */
    private static int[] pareto(int[][] modes, int wantW, int wantH) {
        int bestW = modes[0][0];
        int bestH = modes[0][1];
        int bestDw = Math.abs(bestW - wantW);
        int bestDh = Math.abs(bestH - wantH);
        for (int i = 1; i < modes.length; i++) {
            int dw = Math.abs(modes[i][0] - wantW);
            int dh = Math.abs(modes[i][1] - wantH);
            if (dw <= bestDw && dh <= bestDh) {
                bestW = modes[i][0];
                bestH = modes[i][1];
                bestDw = dw;
                bestDh = dh;
            }
        }
        return new int[]{bestW, bestH};
    }

    private static int positiveInt(String text) {
        if (text == null || text.length() == 0) return -1;
        int value = 0;
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c < '0' || c > '9') return -1;
            value = value * 10 + (c - '0');
            if (value > 8192) return -1;
        }
        return value >= 1 ? value : -1;
    }

    /**
     * Height about 2/3 of the current effective viewport, never above it, and an exact display_modes
     * entry so the Pareto snap keeps it. SharedOptions wins, then FullscreenViewport, then the snap
     * of 1280x720 (1152x720 on 2944x1840, 1347x600 on 2424x1080).
     */
    private static int[] potatoSize(int width, int height, String sharedX, String sharedY, String fullX, String fullY) {
        int[] surface = landscape(width, height);
        int[][] modes = displayModes(surface[0], surface[1]);
        int sharedWidth = positiveInt(sharedX);
        int sharedHeight = positiveInt(sharedY);
        int fullWidth = positiveInt(fullX);
        int fullHeight = positiveInt(fullY);
        int baseW;
        int baseH;
        if (sharedWidth > 0 && sharedHeight > 0) {
            int[] base = landscape(sharedWidth, sharedHeight);
            baseW = base[0];
            baseH = base[1];
        } else if (fullWidth > 0 && fullHeight > 0) {
            int[] base = landscape(fullWidth, fullHeight);
            baseW = base[0];
            baseH = base[1];
        } else {
            int[] fallback = pareto(modes, 1280, 720);
            baseW = fallback[0];
            baseH = fallback[1];
        }
        int targetH = (baseH * 2) / 3;
        int[] best = null;
        int bestDist = Integer.MAX_VALUE;
        boolean bestAtOrUnder = false;
        long bestArea = Long.MAX_VALUE;
        for (int i = 0; i < modes.length; i++) {
            int modeW = modes[i][0];
            int modeH = modes[i][1];
            if (modeW > baseW || modeH > baseH) continue;
            int[] snapped = pareto(modes, modeW, modeH);
            if (snapped[0] != modeW || snapped[1] != modeH) continue;
            int dist = Math.abs(modeH - targetH);
            boolean atOrUnder = modeH <= targetH;
            long area = (long) modeW * modeH;
            boolean better = best == null || dist < bestDist
                || (dist == bestDist && atOrUnder && !bestAtOrUnder)
                || (dist == bestDist && atOrUnder == bestAtOrUnder && area < bestArea);
            if (!better) continue;
            best = modes[i];
            bestDist = dist;
            bestAtOrUnder = atOrUnder;
            bestArea = area;
        }
        if (best != null) return new int[]{best[0], best[1]};
        return pareto(modes, baseW, baseH);
    }

    private static String[] knobValues(Knob[] knobs, int viewportX, int viewportY) {
        int[] viewport = {viewportX, viewportY};
        String[] values = new String[knobs.length];
        for (int i = 0; i < knobs.length; i++)
            values[i] = knobs[i].axis < 0 ? knobs[i].value : Integer.toString(viewport[knobs[i].axis]);
        return values;
    }

    private static byte[] newSharedIni(String viewportX, String viewportY) {
        String text = "[SharedOptions]\nViewportX=" + viewportX + "\nViewportY=" + viewportY + "\n";
        return text.getBytes(StandardCharsets.UTF_8);
    }

    private static String iniValue(byte[] file, String section, String key) throws IOException {
        if (file == null) return null;
        ArrayList<Line> lines = parseLines(decodeIni(file).text);
        int[] span = sectionSpan(lines, section);
        if (span == null) return null;
        for (int i = span[0] + 1; i < span[1]; i++) {
            if (!keyEquals(lines.get(i).body, key)) continue;
            return readValue(lines.get(i).body);
        }
        return null;
    }

    /* The game keeps a texture at full size only near the camera: farther than its streaming limit it drops from
     * 512 to 64 texels at once, and thin alpha-tested letters (the ADONIS sign) fall apart. The PC version picks the
     * limits from video memory and RAM (exe 1092E700: 256 MB / 20000, 368 / 25000, 512 / 30000); that detection never
     * ran here, so the engine's own defaults (0 / 9000) stayed. Only those defaults are replaced. */
    private static byte[] textureStreaming(byte[] before) throws IOException {
        long ram = 0;
        try (java.io.BufferedReader in = new java.io.BufferedReader(new java.io.FileReader("/proc/meminfo"))) {
            String line = in.readLine();
            if (line != null) ram = Long.parseLong(line.replaceAll("[^0-9]", "")) >> 10;
        } catch (IOException | NumberFormatException unknown) { return before; }
        if (ram < 3400) return before;
        String[] limits = ram >= 7000 ? new String[]{"512.000000", "30000.000000"}
            : ram >= 5000 ? new String[]{"368.000000", "25000.000000"} : new String[]{"256.000000", "20000.000000"};
        String section = "Engine.RenderConfig";
        String[] keys = {"TextureStreamingMemoryLimit", "TextureStreamingDistanceLimit"};
        float[] engine = {0, 9000};
        IniText ini = decodeIni(before);
        ArrayList<Line> lines = parseLines(ini.text);
        int[] at = {-1, -1}, span = sectionSpan(lines, section);
        for (int i = span == null ? 0 : span[0] + 1; span != null && i < span[1]; i++)
            for (int k = 0; k < 2; k++) if (at[k] < 0 && keyEquals(lines.get(i).body, keys[k])) at[k] = i;
        for (int k = 0; k < 2; k++) {
            if (at[k] < 0) continue;
            try { if (Float.parseFloat(readValue(lines.get(at[k]).body)) != engine[k]) return before; }
            catch (NumberFormatException custom) { return before; }
        }
        for (int k = 0; k < 2; k++) if (at[k] >= 0) lines.get(at[k]).body = replaceValue(lines.get(at[k]).body, limits[k]);
        for (int k = 0; k < 2; k++) if (at[k] < 0) insertKey(lines, section, keys[k], limits[k]);
        android.util.Log.i("BioShock", "texture streaming limits " + limits[0] + " MB, " + limits[1] + " units (RAM " + ram + " MB)");
        return encodeIni(before, ini, joinLines(lines));
    }

    /** Setting "renderResolution": the game's picture as a share of the display. The game offers the same modes (r10_dxgi.c). */
    static final int RENDER_DEFAULT = 75;
    static final String[] RENDER_PERCENT = {"50", "65", "75", "85", "100"};
    static int renderHeight(int height, int percent) { return percent >= 100 ? height : (height * percent + 100) / 200 * 2; }

    /** The height the game will use: Shared.ini wins over Bioshock2SP.ini (the game copies it there at its start); 0 when there is none. */
    static int fullscreenHeight(File profile) {
        try {
            File folder = new File(profile, "AppData/Roaming/Bioshock2Steam"), shared = new File(folder, "Shared.ini");
            String value = shared.isFile() ? iniValue(Files.readAllBytes(shared.toPath()), "SharedOptions", "ViewportY") : null;
            if (value == null) value = iniValue(Files.readAllBytes(new File(folder, "Bioshock2SP.ini").toPath()), "WinDrv.WindowsClient", "FullscreenViewportY");
            return value == null ? 0 : Integer.parseInt(value.trim());
        } catch (IOException | RuntimeException absent) { return 0; }
    }
    /** The first start of a profile ([FirstRun] FirstRun is not 2226 yet): the game ignores both ini files, takes GetSystemMetrics for its
     *  mode and saves that. Until there is a back buffer the answer was 1280x720, on 2340x1080 its mode list made 1300x600 of it.
     *  BIOSHOCK_FIRST_MODE gives the native side (android_main.c) the size that was written into the ini. */
    static void firstStartMode(File profile) throws IOException {
        byte[] ini = Files.readAllBytes(new File(profile, "AppData/Roaming/Bioshock2Steam/Bioshock2SP.ini").toPath());
        String run = iniValue(ini, "FirstRun", "FirstRun");
        int width = positiveInt(iniValue(ini, "WinDrv.WindowsClient", "FullscreenViewportX"));
        int height = positiveInt(iniValue(ini, "WinDrv.WindowsClient", "FullscreenViewportY"));
        try {
            if (run != null && "2226".equals(run.trim()) || width <= 0 || height <= 0) { android.system.Os.unsetenv("BIOSHOCK_FIRST_MODE"); return; }
            android.system.Os.setenv("BIOSHOCK_FIRST_MODE", width + "x" + height, true);
        } catch (android.system.ErrnoException error) { throw new IOException(error); }
        Log.i("BioShock2", "[render-resolution] first start of the profile: " + width + "x" + height);
    }

    static synchronized void renderResolution(File profile, int width, int height, int percent) throws IOException {
        int high = renderHeight(height, percent);
        long wide = ((long)high * width + height / 2) / height;
        File folder = new File(profile, "AppData/Roaming/Bioshock2Steam");
        String[] size = {Long.toString(wide), Integer.toString(high)};
        setKeys(profile, folder, "Bioshock2SP.ini", "WinDrv.WindowsClient", new String[]{"FullscreenViewportX", "FullscreenViewportY"}, size);
        setKeys(profile, folder, "Shared.ini", "SharedOptions", new String[]{"ViewportX", "ViewportY"}, size);
        Log.i("BioShock2", "[render-resolution] " + wide + "x" + high + " (" + percent + " % of " + width + "x" + height + ")");
    }

    /** {section, key, value}... into Bioshock2SP.ini of a new profile; a section the game's file does not have is left out. */
    static synchronized void seedKeys(File profile, String[][] keys) throws IOException {
        File folder = new File(profile, "AppData/Roaming/Bioshock2Steam");
        for (String[] key : keys) setKeys(profile, folder, "Bioshock2SP.ini", key[0], new String[]{key[1]}, new String[]{key[2]});
    }

    /** Sets keys of one section; a missing file or section stays missing. */
    private static void setKeys(File profile, File folder, String name, String section, String[] keys, String[] values) throws IOException {
        File target = new File(folder, name);
        requireWithinProfile(profile.toPath().toRealPath(), target);
        if (!target.isFile()) return;
        byte[] before = Files.readAllBytes(target.toPath());
        IniText ini = decodeIni(before);
        ArrayList<Line> lines = parseLines(ini.text);
        for (int k = 0; k < keys.length; k++) {
            int[] span = sectionSpan(lines, section);
            if (span == null) return;
            int at = -1;
            for (int i = span[0] + 1; i < span[1] && at < 0; i++) if (keyEquals(lines.get(i).body, keys[k])) at = i;
            if (at >= 0) lines.get(at).body = replaceValue(lines.get(at).body, values[k]);
            else insertKey(lines, section, keys[k], values[k]);
        }
        byte[] after = encodeIni(before, ini, joinLines(lines));
        if (!java.util.Arrays.equals(before, after)) replaceFile(folder, target, before, after);
    }

    private static final class IniText {
        final String text;
        final Charset encoding;
        final int bom;
        IniText(String text, Charset encoding, int bom) {
            this.text = text;
            this.encoding = encoding;
            this.bom = bom;
        }
    }

    private static IniText decodeIni(byte[] original) throws IOException {
        Charset encoding = StandardCharsets.UTF_8;
        int bom = 0;
        if (original.length >= 2 && original[0] == (byte) 0xff && original[1] == (byte) 0xfe) {
            encoding = StandardCharsets.UTF_16LE;
            bom = 2;
        } else if (original.length >= 2 && original[0] == (byte) 0xfe && original[1] == (byte) 0xff) {
            encoding = StandardCharsets.UTF_16BE;
            bom = 2;
        } else if (original.length >= 3 && original[0] == (byte) 0xef && original[1] == (byte) 0xbb && original[2] == (byte) 0xbf) {
            bom = 3;
        }
        try {
            String text = encoding.newDecoder().onMalformedInput(CodingErrorAction.REPORT)
                .onUnmappableCharacter(CodingErrorAction.REPORT)
                .decode(ByteBuffer.wrap(original, bom, original.length - bom)).toString();
            return new IniText(text, encoding, bom);
        } catch (CharacterCodingException invalid) {
            throw new IOException("Invalid Bioshock2SP.ini encoding", invalid);
        }
    }

    private static byte[] encodeIni(byte[] original, IniText decoded, String text) {
        byte[] body = text.getBytes(decoded.encoding);
        byte[] result = new byte[decoded.bom + body.length];
        System.arraycopy(original, 0, result, 0, decoded.bom);
        System.arraycopy(body, 0, result, decoded.bom, body.length);
        return result;
    }

    /** values[i] null removes the key. sectionPresent null means "create a missing section and keep it". */
    private static byte[] potatoBytes(byte[] original, Knob[] knobs, String[] sections, String[] values, boolean[] sectionPresent, boolean endedWithNewline) throws IOException {
        IniText decoded = decodeIni(original);
        String text = rewrite(decoded.text, knobs, sections, values, sectionPresent);
        if (!endedWithNewline) text = stripOneNewline(text);
        return encodeIni(original, decoded, text);
    }

    private static String stripOneNewline(String text) {
        if (text.endsWith("\r\n")) return text.substring(0, text.length() - 2);
        if (text.endsWith("\n") || text.endsWith("\r")) return text.substring(0, text.length() - 1);
        return text;
    }

    private static final class Line {
        String body;
        String ending;
        Line(String body, String ending) {
            this.body = body;
            this.ending = ending;
        }
    }

    private static ArrayList<Line> parseLines(String text) {
        ArrayList<Line> lines = new ArrayList<Line>();
        int start = 0;
        while (start < text.length()) {
            int end = start;
            while (end < text.length() && text.charAt(end) != '\r' && text.charAt(end) != '\n') end++;
            int next = end;
            if (next < text.length() && text.charAt(next) == '\r') next++;
            if (next < text.length() && text.charAt(next) == '\n') next++;
            if (next == start) break;
            lines.add(new Line(text.substring(start, end), text.substring(end, next)));
            start = next;
        }
        return lines;
    }

    private static String joinLines(ArrayList<Line> lines) {
        StringBuilder out = new StringBuilder();
        for (int i = 0; i < lines.size(); i++) out.append(lines.get(i).body).append(lines.get(i).ending);
        return out.toString();
    }

    private static String newline(ArrayList<Line> lines) {
        for (int i = 0; i < lines.size(); i++) if (lines.get(i).ending.length() > 0) return lines.get(i).ending;
        return "\n";
    }

    private static String sectionName(String body) {
        String clean = body.trim();
        if (clean.length() < 3 || clean.charAt(0) != '[' || clean.charAt(clean.length() - 1) != ']') return null;
        return clean.substring(1, clean.length() - 1).trim();
    }

    /** Inclusive header index and exclusive end, or null when the section is absent. */
    private static int[] sectionSpan(ArrayList<Line> lines, String name) {
        for (int i = 0; i < lines.size(); i++) {
            String header = sectionName(lines.get(i).body);
            if (header == null || !header.equalsIgnoreCase(name)) continue;
            int end = lines.size();
            for (int j = i + 1; j < lines.size(); j++) {
                if (sectionName(lines.get(j).body) != null) {
                    end = j;
                    break;
                }
            }
            return new int[]{i, end};
        }
        return null;
    }

    private static boolean keyEquals(String body, String key) {
        String clean = body.trim();
        if (clean.length() == 0 || clean.charAt(0) == ';' || clean.charAt(0) == '[') return false;
        int equals = body.indexOf('=');
        if (equals < 0) return false;
        return body.substring(0, equals).trim().equalsIgnoreCase(key);
    }

    private static int valueBegin(String body) {
        int begin = body.indexOf('=') + 1;
        while (begin < body.length() && Character.isWhitespace(body.charAt(begin))) begin++;
        return begin;
    }

    private static int valueEnd(String body, int begin) {
        int finish = body.indexOf(';', begin);
        if (finish < 0) finish = body.length();
        while (finish > begin && Character.isWhitespace(body.charAt(finish - 1))) finish--;
        return finish;
    }

    private static String readValue(String body) {
        int begin = valueBegin(body);
        return body.substring(begin, valueEnd(body, begin));
    }

    private static String replaceValue(String body, String value) {
        int begin = valueBegin(body);
        int finish = valueEnd(body, begin);
        return body.substring(0, begin) + value + body.substring(finish);
    }

    private static int lastContent(ArrayList<Line> lines, int start, int end) {
        int at = start;
        for (int i = start; i < end; i++) if (lines.get(i).body.trim().length() > 0) at = i;
        return at;
    }

    private static void insertKey(ArrayList<Line> lines, String section, String key, String value) {
        int[] span = sectionSpan(lines, section);
        if (span == null) span = ensureSection(lines, section);
        String nl = newline(lines);
        int at = lastContent(lines, span[0], span[1]);
        Line previous = lines.get(at);
        boolean eofBare = at == lines.size() - 1 && previous.ending.length() == 0;
        if (previous.ending.length() == 0) previous.ending = nl;
        lines.add(at + 1, new Line(key + "=" + value, eofBare ? "" : nl));
    }

    private static int[] ensureSection(ArrayList<Line> lines, String name) {
        int[] span = sectionSpan(lines, name);
        if (span != null) return span;
        String nl = newline(lines);
        if (!lines.isEmpty()) {
            Line last = lines.get(lines.size() - 1);
            if (last.ending.length() == 0) last.ending = nl;
            lines.add(new Line("", nl));
        }
        lines.add(new Line("[" + name + "]", nl));
        return sectionSpan(lines, name);
    }

    private static void removeAt(ArrayList<Line> lines, int index) {
        boolean last = index == lines.size() - 1;
        boolean bare = lines.get(index).ending.length() == 0;
        lines.remove(index);
        if (last && bare && !lines.isEmpty()) lines.get(lines.size() - 1).ending = "";
    }

    private static void removeKey(ArrayList<Line> lines, String section, String key) {
        int[] span = sectionSpan(lines, section);
        if (span == null) return;
        for (int i = span[1] - 1; i > span[0]; i--) {
            if (keyEquals(lines.get(i).body, key)) removeAt(lines, i);
        }
    }

    private static void removeCreatedSection(ArrayList<Line> lines, String name) {
        int[] span = sectionSpan(lines, name);
        if (span == null) return;
        for (int i = span[0] + 1; i < span[1]; i++) {
            String clean = lines.get(i).body.trim();
            if (clean.length() == 0 || clean.charAt(0) == ';') continue;
            return;
        }
        int from = span[0];
        if (from > 0 && lines.get(from - 1).body.trim().length() == 0) from--;
        for (int i = span[1] - 1; i >= from; i--) lines.remove(i);
    }

    private static String rewrite(String text, Knob[] knobs, String[] sections, String[] values, boolean[] sectionPresent) {
        ArrayList<Line> lines = parseLines(text);
        for (int i = 0; i < knobs.length; i++) {
            Knob knob = knobs[i];
            if (values[i] == null) {
                removeKey(lines, knob.section, knob.key);
                continue;
            }
            int[] span = sectionSpan(lines, knob.section);
            if (span == null) {
                insertKey(lines, knob.section, knob.key, values[i]);
                continue;
            }
            boolean found = false;
            for (int line = span[0] + 1; line < span[1]; line++) {
                if (!keyEquals(lines.get(line).body, knob.key)) continue;
                lines.get(line).body = replaceValue(lines.get(line).body, values[i]);
                found = true;
            }
            if (!found) insertKey(lines, knob.section, knob.key, values[i]);
        }
        if (sectionPresent != null) {
            for (int s = 0; s < sections.length; s++)
                if (!sectionPresent[s]) removeCreatedSection(lines, sections[s]);
        }
        return joinLines(lines);
    }

    private static final class Restore {
        final boolean endedWithNewline;
        final boolean[] sectionPresent;
        final String[] values;
        final boolean sharedPresent;
        final boolean sharedEndedWithNewline;
        final boolean[] sharedSectionPresent;
        final String[] sharedValues;
        Restore(boolean endedWithNewline, boolean[] sectionPresent, String[] values,
                boolean sharedPresent, boolean sharedEndedWithNewline, boolean[] sharedSectionPresent, String[] sharedValues) {
            this.endedWithNewline = endedWithNewline;
            this.sectionPresent = sectionPresent;
            this.values = values;
            this.sharedPresent = sharedPresent;
            this.sharedEndedWithNewline = sharedEndedWithNewline;
            this.sharedSectionPresent = sharedSectionPresent;
            this.sharedValues = sharedValues;
        }
    }

    private static void appendOriginals(StringBuilder out, ArrayList<Line> lines, Knob[] knobs) throws IOException {
        for (int i = 0; i < knobs.length; i++) {
            Knob knob = knobs[i];
            String value = null;
            int[] span = sectionSpan(lines, knob.section);
            if (span != null) {
                for (int line = span[0] + 1; line < span[1]; line++) {
                    if (!keyEquals(lines.get(line).body, knob.key)) continue;
                    value = readValue(lines.get(line).body);
                    break;
                }
            }
            if (value == null) {
                out.append("M\t").append(knob.section).append('\t').append(knob.key).append('\n');
            } else {
                if (value.indexOf('\t') >= 0 || value.indexOf('\n') >= 0 || value.indexOf('\r') >= 0)
                    throw new IOException("Cannot store potato original for " + knob.section + "." + knob.key);
                out.append("P\t").append(knob.section).append('\t').append(knob.key).append('\t').append(value).append('\n');
            }
        }
    }

    private static byte[] captureSidecar(byte[] game, byte[] shared) throws IOException {
        String text = decodeIni(game).text;
        ArrayList<Line> lines = parseLines(text);
        boolean ended = text.endsWith("\n") || text.endsWith("\r");
        StringBuilder out = new StringBuilder();
        out.append("potato-restore 2\n");
        out.append("E\t").append(ended ? '1' : '0').append('\n');
        for (int s = 0; s < POTATO_SECTIONS.length; s++) {
            boolean present = sectionSpan(lines, POTATO_SECTIONS[s]) != null;
            out.append("S\t").append(POTATO_SECTIONS[s]).append('\t').append(present ? '1' : '0').append('\n');
        }
        appendOriginals(out, lines, POTATO);
        boolean sharedPresent = shared != null;
        out.append("H\t").append(sharedPresent ? '1' : '0').append('\n');
        boolean sharedEnded = false;
        boolean sharedSection = false;
        ArrayList<Line> sharedLines = new ArrayList<Line>();
        if (sharedPresent) {
            String sharedText = decodeIni(shared).text;
            sharedEnded = sharedText.endsWith("\n") || sharedText.endsWith("\r");
            sharedLines = parseLines(sharedText);
            sharedSection = sectionSpan(sharedLines, SHARED_SECTIONS[0]) != null;
        }
        out.append("HE\t").append(sharedEnded ? '1' : '0').append('\n');
        out.append("HS\t").append(sharedSection ? '1' : '0').append('\n');
        appendOriginals(out, sharedLines, SHARED);
        return out.toString().getBytes(StandardCharsets.UTF_8);
    }

    private static boolean sidecarFlag(String line, String marker) throws IOException {
        if (line.equals(marker + "\t1")) return true;
        if (line.equals(marker + "\t0")) return false;
        throw new IOException("Unrecognized potato restore sidecar");
    }

    private static String[] parseKnobs(String[] lines, int offset, Knob[] knobs) throws IOException {
        String[] values = new String[knobs.length];
        for (int i = 0; i < knobs.length; i++) {
            String line = lines[offset + i];
            int tab = line.indexOf('\t');
            int tab2 = tab < 0 ? -1 : line.indexOf('\t', tab + 1);
            int tab3 = tab2 < 0 ? -1 : line.indexOf('\t', tab2 + 1);
            if (tab < 0 || tab2 < 0) throw new IOException("Unrecognized potato restore sidecar");
            String marker = line.substring(0, tab);
            String section = line.substring(tab + 1, tab2);
            if (!section.equals(knobs[i].section)) throw new IOException("Unrecognized potato restore sidecar");
            if (marker.equals("M") && tab3 < 0 && line.substring(tab2 + 1).equals(knobs[i].key)) {
                values[i] = null;
            } else if (marker.equals("P") && tab3 > tab2 && line.substring(tab2 + 1, tab3).equals(knobs[i].key)) {
                values[i] = line.substring(tab3 + 1);
            } else {
                throw new IOException("Unrecognized potato restore sidecar");
            }
        }
        return values;
    }

    private static Restore parseSidecar(byte[] data) throws IOException {
        String text = new String(data, StandardCharsets.UTF_8);
        if (text.startsWith("\uFEFF")) text = text.substring(1);
        String[] raw = text.split("\n", -1);
        int count = raw.length;
        if (count > 0 && raw[count - 1].length() == 0) count--;
        int expected = 2 + POTATO_SECTIONS.length + POTATO.length + 3 + SHARED.length;
        if (count != expected) throw new IOException("Unrecognized potato restore sidecar");
        String[] lines = new String[count];
        for (int i = 0; i < count; i++) lines[i] = raw[i].replace("\r", "");
        if (!lines[0].equals("potato-restore 2"))
            throw new IOException("Unrecognized potato restore sidecar");
        boolean ended = sidecarFlag(lines[1], "E");
        boolean[] present = new boolean[POTATO_SECTIONS.length];
        for (int s = 0; s < POTATO_SECTIONS.length; s++) {
            String line = lines[2 + s];
            String[] fields = line.split("\t", -1);
            if (fields.length != 3 || !fields[0].equals("S") || !fields[1].equals(POTATO_SECTIONS[s]))
                throw new IOException("Unrecognized potato restore sidecar");
            if (fields[2].equals("1")) present[s] = true;
            else if (fields[2].equals("0")) present[s] = false;
            else throw new IOException("Unrecognized potato restore sidecar");
        }
        int cursor = 2 + POTATO_SECTIONS.length;
        String[] values = parseKnobs(lines, cursor, POTATO);
        cursor += POTATO.length;
        boolean sharedPresent = sidecarFlag(lines[cursor], "H");
        boolean sharedEnded = sidecarFlag(lines[cursor + 1], "HE");
        boolean sharedSection = sidecarFlag(lines[cursor + 2], "HS");
        String[] sharedValues = parseKnobs(lines, cursor + 3, SHARED);
        return new Restore(ended, present, values, sharedPresent, sharedEnded, new boolean[]{sharedSection}, sharedValues);
    }

    private static void writeNewFile(File folder, File target, byte[] data) throws IOException {
        if (target.exists()) return;
        Path temporary = Files.createTempFile(folder.toPath(), "bioshock-potato-", ".tmp");
        try {
            try (FileOutputStream stream = new FileOutputStream(temporary.toFile())) {
                stream.write(data);
                stream.getFD().sync();
            }
            try { Files.move(temporary, target.toPath()); }
            catch (FileAlreadyExistsException existing) { /* First sidecar wins. */ }
        } finally {
            Files.deleteIfExists(temporary);
        }
    }

    private static void replaceFile(File folder, File target, byte[] before, byte[] after) throws IOException {
        if (Arrays.equals(before, after)) return;
        Path temporary = Files.createTempFile(folder.toPath(), "bioshock-potato-", ".tmp");
        try {
            try (FileOutputStream stream = new FileOutputStream(temporary.toFile())) {
                stream.write(after);
                stream.getFD().sync();
            }
            if (!Arrays.equals(before, Files.readAllBytes(target.toPath())))
                throw new IOException("Bioshock2SP.ini changed while updating potato graphics; retry at next launch");
            try { Files.move(temporary, target.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING); }
            catch (AtomicMoveNotSupportedException unavailable) {
                Files.move(temporary, target.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
        } finally {
            Files.deleteIfExists(temporary);
        }
    }
}
