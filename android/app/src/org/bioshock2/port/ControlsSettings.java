package org.bioshock2.port;

import android.app.AlertDialog;
import android.view.View;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;

/** Android controls page: works without the BS1 Flash/native settings hooks. */
final class ControlsSettings {
    private final GameActivity activity;
    private final PortPreferences prefs;
    private final boolean russian;
    private final LinearLayout rows;
    private ControlsSettings(GameActivity activity) {
        this.activity = activity;
        prefs = activity.portSettings();
        russian = "RUS".equalsIgnoreCase(prefs.getString("language", "RUS"));
        rows = new LinearLayout(activity);
        rows.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(16 * activity.getResources().getDisplayMetrics().density);
        rows.setPadding(pad, pad / 2, pad, pad / 2);
    }
    private String text(String en, String ru) { return russian ? ru : en; }
    private TextView label(String value) {
        TextView view = new TextView(activity);
        view.setText(value); view.setTextSize(16);
        rows.addView(view);
        return view;
    }
    private void choice(String title, String key, String[] choices, int selected, boolean ini) {
        label(title);
        Spinner spinner = new Spinner(activity);
        ArrayAdapter<String> adapter = new ArrayAdapter<>(activity, android.R.layout.simple_spinner_item, choices);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        spinner.setAdapter(adapter); spinner.setSelection(selected);
        rows.addView(spinner);
        spinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            private int previous = selected;
            @Override public void onNothingSelected(AdapterView<?> parent) {}
            @Override public void onItemSelected(AdapterView<?> parent, View view, int index, long id) {
                if (previous == index) return;
                previous = index;
                prefs.put(key, index);
                activity.controlsSettingsChanged(ini);
            }
        });
    }
    private void slider(String title, String key, int low, int high, int fallback) {
        int initial = Math.max(low, Math.min(high, prefs.getInt(key, fallback)));
        String unit = "hudOffset".equals(key) ? "" : "°";
        TextView caption = label(title + ": " + initial + unit);
        SeekBar slider = new SeekBar(activity);
        slider.setMax(high - low); slider.setProgress(initial - low);
        rows.addView(slider);
        slider.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar, int progress, boolean user) {
                caption.setText(title + ": " + (low + progress) + unit);
            }
            @Override public void onStartTrackingTouch(SeekBar bar) {}
            @Override public void onStopTrackingTouch(SeekBar bar) {
                prefs.put(key, low + bar.getProgress()); activity.controlsSettingsChanged(false);
            }
        });
    }
    private void number(String title, String key, int low, int high, int fallback, int divisor, String unit) {
        int initial = Math.max(low, Math.min(high, Math.round(prefs.getFloat(key, (float) fallback / divisor) * divisor)));
        TextView caption = label(title + ": " + displayValue(initial, divisor, unit));
        SeekBar slider = new SeekBar(activity);
        slider.setMax(high - low); slider.setProgress(initial - low);
        rows.addView(slider);
        slider.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar bar, int progress, boolean user) {
                caption.setText(title + ": " + displayValue(low + progress, divisor, unit));
            }
            @Override public void onStartTrackingTouch(SeekBar bar) {}
            @Override public void onStopTrackingTouch(SeekBar bar) {
                GameActivity.portSetting(key, value(low + bar.getProgress(), divisor));
                activity.controlsSettingsChanged(false);
            }
        });
    }
    private static String value(int raw, int divisor) {
        return divisor == 1 ? Integer.toString(raw) : Float.toString((float) raw / divisor);
    }
    private static String displayValue(int raw, int divisor, String unit) {
        return "%".equals(unit) ? raw + "%" : value(raw, divisor) + unit;
    }
    private void values(String title, String key, String[] captions, String[] values, String current, boolean restart) {
        int selected = 0;
        for (int i = 0; i < values.length; i++)
            if (values[i].equals(current)) selected = i;
        final int initial = selected;
        label(title);
        Spinner spinner = new Spinner(activity);
        ArrayAdapter<String> adapter = new ArrayAdapter<>(activity, android.R.layout.simple_spinner_item, captions);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        spinner.setAdapter(adapter); spinner.setSelection(initial); rows.addView(spinner);
        spinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            private int previous = initial;
            @Override public void onNothingSelected(AdapterView<?> parent) {}
            @Override public void onItemSelected(AdapterView<?> parent, View view, int index, long id) {
                if (previous == index) return;
                previous = index;
                GameActivity.portSetting(key, values[index]);
                activity.controlsSettingsChanged(restart);
            }
        });
    }
    private void fps() {
        String available = GameActivity.portSetting("fpsChoices", null);
        if (available == null || available.length() == 0) return;
        String[] values = available.split(",");
        String[] captions = new String[values.length];
        String current = GameActivity.portSetting("fpsLimit", null);
        for (int i = 0; i < values.length; i++) {
            float rate = Float.parseFloat(values[i]);
            captions[i] = rate == 0 ? text("Display refresh rate", "Частота дисплея") :
                Float.toString(Math.round(rate * 2f) / 2f) + " FPS";
            if (current != null && Float.parseFloat(current) == rate) current = values[i];
        }
        values(text("FPS limit", "Ограничение FPS"), "fpsLimit", captions, values, current, false);
    }
    private void toggle(String title, String key, boolean fallback) {
        toggle(title, key, fallback, false);
    }
    private void toggle(String title, String key, boolean fallback, boolean restart) {
        CheckBox view = new CheckBox(activity);
        view.setText(title); view.setChecked(prefs.getBoolean(key, fallback));
        rows.addView(view);
        view.setOnCheckedChangeListener((button, checked) -> {
            if ("padLookAcceleration".equals(key) || key.startsWith("pipeline")) prefs.put(key, checked);
            // null: the key has no case in GameActivity.portSettingValue (hdrOutput, shadowDetail, touchDiary, physics60, steadyLook, community...), save it here.
            else if (GameActivity.portSetting(key, checked ? "1" : "0") == null) prefs.put(key, checked);
            activity.controlsSettingsChanged(restart);
        });
    }
    static AlertDialog.Builder page(GameActivity activity, Runnable edit) {
        ControlsSettings page = new ControlsSettings(activity);
        page.label(page.text("Graphics settings", "Настройки графики"));
        page.fps();
        page.values(page.text("Game resolution", "Разрешение игры"), "renderResolution",
            new String[]{"50 %", "65 %", "75 %", "85 %", "100 %"}, NativeProfile.RENDER_PERCENT,
            Integer.toString(page.prefs.getInt("renderResolution", NativeProfile.RENDER_DEFAULT)), true);
        page.label(page.text("Share of the display's resolution, applies at the next game launch. Lower = faster and cooler; the picture is sharpened on its way to the display.",
            "Доля от разрешения экрана, применится при следующем запуске. Ниже = быстрее и меньше нагрев; при выводе на экран картинка делается чётче."));
        page.values(page.text("Render scale", "Масштаб рендеринга"), "renderScale",
            new String[]{"50 %", "60 %", "70 %", "75 %", "80 %", "90 %", "100 %"}, new String[]{"50", "60", "70", "75", "80", "90", "100"},
            GameActivity.portSetting("renderScale", null), false);
        page.values(page.text("Upscaling", "Увеличение"), "upscaler",
            new String[]{page.text("Bilinear", "Билинейное"), "FSR 1", "SGSR 1"}, new String[]{"0", "1", "3"},
            GameActivity.portSetting("upscaler", null), false);
        page.label(page.text("Render scale: a part of the game resolution, applied at once. Upscaling works when the picture is smaller than the display.",
            "Масштаб рендеринга: доля от разрешения игры, меняется сразу. Увеличение работает, когда картинка меньше экрана."));
        page.toggle(page.text("Videos over the whole screen", "Видео на весь экран"), "videoFill", false);
        page.label(page.text("On: full-screen videos fill the screen, their top and bottom are cut. Off: 16:9 with bars at the sides.",
            "Вкл.: видео заполняет экран, верх и низ обрезаны. Выкл.: 16:9 с полосами по бокам."));
        int af = page.prefs.getInt("anisotropy", 16);
        if (af != 1 && af != 4 && af != 8 && af != 16) af = 16;
        page.values(page.text("Anisotropy", "Анизотропия"), "anisotropy",
            new String[]{"1x", "4x", "8x", "16x"}, new String[]{"1", "4", "8", "16"}, Integer.toString(af), true);
        page.label(page.text("Anisotropy applies at the next game launch. Low graphics forces 1x; your choice returns when it is off.",
            "Анизотропия применится при следующем запуске. Низкая графика задаёт 1x; после отключения вернётся ваш выбор."));
        page.toggle(page.text("HDR rendering", "HDR-рендеринг"), "hdr", true);
        page.label(page.text("The game's own lighting mode, applied at once. On: as on PC, soft highlights and glow. Off: brighter mid tones and harder contrast, bright spots lose detail; dark places do not get lighter.",
            "Режим освещения самой игры, меняется сразу. Включён: как на ПК, мягкие блики и свечение. Выключен: средние тона ярче, контраст жёстче, яркие пятна теряют детали; тёмные места светлее не становятся."));
        if (RenderStartupSettings.hdrPeak(activity.gameDisplay()) > 0) {
            page.toggle(page.text("HDR output to the display (Vulkan)", "Вывод HDR на экран (Vulkan)"), "hdrOutput", false, true);
            page.label(page.text("Applies at the next game launch; needs \"HDR rendering\" and the Vulkan renderer. Lamps, fire and highlights that the game cuts off at white become brighter than white; the rest of the picture and the HUD stay as they are. Screen brightness and battery use may rise.",
                "Применится при следующем запуске; нужны «HDR-рендеринг» и рендерер Vulkan. Лампы, огонь и блики, которые игра обрезает до белого, становятся ярче белого; остальная картинка и HUD не меняются. Яркость экрана и расход заряда могут вырасти."));
        }
        page.toggle(page.text("PC colors", "Цвета как на ПК"), "pcColors", false);
        page.label(page.text("Applied at once. On: textures and fog as in the original PC game, darker and with more contrast, no milky veil in the fog. Off: a brighter picture.",
            "Меняется сразу. Включено: текстуры и туман как в оригинале на ПК, картинка темнее и контрастнее, без белёсой пелены в тумане. Выключено: картинка светлее."));
        page.toggle(page.text("Shadow details", "Детали в тенях"), "shadowDetail", false, true);
        page.label(page.text("Applies at the next game launch. On: the darkest places keep their details. Off: as on PC, where the game itself turns them black.",
            "Применится при следующем запуске. Включено: в самых тёмных местах видны детали. Выключено: как на ПК, где игра сама делает их чёрными."));
        page.slider(page.text("Player FOV", "Обзор игрока"), "playerFov", 55, 120, 75);
        page.slider(page.text("Weapon FOV", "Обзор оружия"), "weaponFov", 40, 100, 60);
        page.choice(page.text("Helmet rim", "Обод шлема"), "helmetMode",
            page.russian ? new String[]{"Выкл.", "Как в 0.1.1", "Фиксированный"} :
                new String[]{"Off", "As in 0.1.1", "Fixed"}, page.prefs.helmetMode(), false);
        page.label(page.text("In 0.1.1 the rim follows the weapon FOV. Fixed keeps the rim at 75 degrees.",
            "В режиме 0.1.1 обод зависит от обзора оружия. В фиксированном режиме угол обода всегда 75 градусов."));
        page.slider(page.text("HUD offset from the sides, %", "Отступ интерфейса от краёв, %"), "hudOffset", 0, 15, 5);
        page.label(page.text("FOV sliders are persistent. F10 requests 105° once and does not change the slider; the saved FOV may return. Zoom and cinematics retain their own FOV.",
            "Ползунки сохраняют обзор. F10 разово задаёт 105° без изменения ползунка; сохранённый обзор может вернуться. Приближение и ролики используют свой обзор."));
        page.label(page.text("Touch controls", "Сенсорное управление"));
        page.toggle(page.text("On-screen controls", "Наэкранное управление"), "touchEnabled", true);
        page.number(page.text("Sensitivity", "Чувствительность"), "touchSensitivity", 4, 300, 22, 100, "");
        page.toggle(page.text("Invert Y", "Инверсия по Y"), "touchInvertY", false);
        page.choice(page.text("Gyroscope", "Гироскоп"), "touchGyro",
            page.russian ? new String[]{"Выкл.", "При огне", "Всегда", "При прицеле", "Огонь/прицел"} :
                new String[]{"Off", "While firing", "Always", "While aiming", "Fire or aim"},
            Math.max(0, Math.min(4, page.prefs.getInt("touchGyro", 0))), false);
        page.number(page.text("Gyro sensitivity", "Гироскоп, чувств."), "touchGyroSensitivity", 10, 500, 100, 100, "");
        page.choice(page.text("Button scheme", "Схема кнопок"), "touchPreset",
            page.russian ? new String[]{"Связка", "Две руки", "Триггеры"} : new String[]{"Joint", "Two hands", "Triggers"},
            Math.max(0, Math.min(2, page.prefs.getInt("touchPreset", 0))), false);
        page.choice(page.text("Buttons on screen", "Кнопок на экране"), "touchButtonCount", new String[]{"8", "10", "13"},
            Math.max(0, Math.min(2, page.prefs.getInt("touchButtonCount", 0))), false);
        page.choice(page.text("Legacy separate switch button", "Старая отдельная кнопка переключения"), "touchSwitch",
            page.russian ? new String[]{"Скрыта (переключение жестами)", "Показать старую кнопку"} : new String[]{"Hidden (swipe on reload/plasmid)", "Show legacy switch"},
            Math.max(0, Math.min(1, page.prefs.getInt("touchSwitch", 0))), false);
        page.label(page.text("Reload button: swipe left or right to change the weapon, up or down for the plasmid; a longer swipe passes several. Hold, then up or down: wheel. The left plasmid button does the same for plasmids.",
            "Кнопка перезарядки: смахните влево или вправо — оружие, вверх или вниз — плазмид; длинное движение проходит несколько. Удержите и ведите вверх или вниз — колесо. Левая кнопка плазмида так же меняет плазмиды."));
        page.choice(page.text("Camera while firing", "Камера при стрельбе"), "touchFireCamera",
            page.russian ? new String[]{"Обе кнопки", "Только оружие", "Нет"} : new String[]{"Both buttons", "Weapon only", "None"},
            Math.max(0, Math.min(2, page.prefs.getInt("touchFireCamera", 0))), false);
        page.label(page.text("Hold Pause in the game to move the buttons and to change one of them.",
            "Чтобы расставить кнопки или настроить одну из них, удерживайте паузу в игре."));
        page.number(page.text("Size", "Размер"), "touchScale", 65, 160, 100, 100, "%");
        page.number(page.text("Opacity", "Непрозрачность"), "touchOpacity", 20, 100, 50, 100, "%");
        page.toggle(page.text("Left-handed", "Для левши"), "touchLeftHanded", false);
        page.toggle(page.text("More button", "Кнопка Еще"), "touchMore", false);
        page.toggle(page.text("Use button", "Кнопка Использовать"), "touchUse", true);
        page.toggle(page.text("Audio diary button always on screen", "Кнопка аудиодневника всегда на экране"), "touchDiary", false);
        page.toggle(page.text("Touch prompts", "Сенсорные подсказки"), "touchPrompts", true);
        page.toggle(page.text("Health gauge", "Шкала здоровья"), "touchVitals", true);
        page.label(page.text("Movement stick", "Стик движения"));
        page.number(page.text("Dead zone", "Мёртвая зона"), "touchStickDeadZone", 0, 40, 12, 1, "%");
        page.choice(page.text("Stick display", "Отображение стика"), "touchStickVisibility",
            page.russian ? new String[]{"Скрыт", "При касании", "Всегда"} : new String[]{"Hidden", "While touching", "Always"},
            Math.max(0, Math.min(2, page.prefs.getInt("touchStickVisibility", 1))), false);
        page.toggle(page.text("Fixed stick", "Фиксированный стик"), "touchStaticStick", false);
        page.label(page.text("Input and prompts", "Ввод и подсказки"));
        page.toggle(page.text("Vibration", "Вибрация"), "haptic", true);
        page.number(page.text("Vibration strength", "Сила вибрации"), "hapticStrength", 0, 100, 100, 100, "%");
        page.label(page.text("Vibration settings control the phone motor.", "Настройки вибрации управляют вибромотором телефона."));
        for (int slot = 1; slot <= 3; slot++) page.choice(page.text("Button ", "Кнопка ") + slot,
            "touchButton" + slot, page.russian ? AssignableActions.RU : AssignableActions.EN,
            AssignableActions.index(page.prefs, slot), false);
        String[] modes = {page.text("Hold", "Удерживать"), page.text("Toggle", "Переключать")};
        page.choice(page.text("Crouch", "Приседание"), "touchDuckMode", modes,
            Math.max(0, Math.min(1, page.prefs.getInt("touchDuckMode", 1))), true);
        page.choice(page.text("Aim", "Прицел"), "touchAimMode", modes,
            Math.max(0, Math.min(1, page.prefs.getInt("touchAimMode", 1))), true);
        page.label(page.text("Crouch/aim modes apply at the next game launch.",
            "Режимы приседания и прицела применятся при следующем запуске игры."));
        page.toggle(page.text("Look acceleration (touch)", "Ускорение обзора (сенсор)"), "touchAcceleration", true);
        page.toggle(page.text("Steady look speed (touch, mouse)", "Ровная скорость обзора (сенсор, мышь)"), "steadyLook", false);
        page.label(page.text("Applied at once. The original mouse smoothing makes the same swipe turn the view more or less depending on the FPS. On: always the same turn. The view may feel slower, then raise the sensitivity.",
            "Действует сразу. Из-за сглаживания мыши в оригинале одно и то же движение пальца поворачивает обзор то больше, то меньше, в зависимости от FPS. Вкл.: поворот всегда одинаковый. Если обзор станет медленнее, увеличьте чувствительность."));
        page.toggle(page.text("Look acceleration (gamepad)", "Ускорение обзора (геймпад)"), "padLookAcceleration", false);
        page.toggle(page.text("Aim assist (touch)", "Помощь прицела (сенсор)"), "touchAimAssist", true);
        page.toggle(page.text("Aim assist (gamepad)", "Помощь прицела (геймпад)"), "padAimAssist", true);
        page.label(page.text("The game's own aim assist: the view follows a close enemy while you move and is drawn to the enemy after a shot (soft lock). It also needs the game's option Auto Aim, which is on by default. There is no assist with a mouse.",
            "Помощь прицела самой игры: обзор следит за близким врагом, пока вы двигаетесь, и притягивается к нему после выстрела (мягкий захват). Нужна и настройка игры «Автоприцеливание», по умолчанию она включена. С мышью помощи нет."));
        page.label(page.text("Gameplay", "Игра"));
        page.toggle(page.text("60 Hz physics", "Физика 60 Гц"), "physics60", false);
        page.label(page.text("Applied at once. On: falling bodies and thrown objects move more smoothly, more work for the processor. Off: 30 Hz as in the original game.",
            "Действует сразу. Вкл.: падающие тела и брошенные предметы движутся плавнее, но процессор занят сильнее. Выкл.: 30 Гц, как в оригинале."));
        page.label(page.text("Community fixes", "Исправления от сообщества"));
        page.toggle(page.text("Scrounger tonic: keep one-of-a-kind items", "Тоник «Стервятник»: беречь особые предметы"), "fixScrounger", true);
        page.label(page.text("Applied at once. In the original game \"search again\" destroys an item that the level put into the container by hand. On: such a container cannot be searched again until you take the item.",
            "Действует сразу. В оригинале «обыскать ещё» уничтожает предмет, который положен в контейнер самим уровнем. Вкл.: такой контейнер нельзя обыскать ещё раз, пока вы не заберёте предмет."));
        page.toggle(page.text("F9: EVE hypo", "F9: EVE-гипо"), "communityEve", true, true);
        page.toggle(page.text("F10: 105° view, once", "F10: обзор 105°, разово"), "communityFov", true, true);
        page.toggle(page.text("F6-F8 in a container: take item 1-3", "F6–F8 в контейнере: взять предмет 1–3"), "communityContainer", true, true);
        page.label(page.text("Keyboard keys; they change at the next game launch. Off: the keys do what the original game set. A key that one of the buttons 1-3 above uses stays on.",
            "Клавиши клавиатуры, меняются при следующем запуске игры. Выкл.: клавиши работают как в оригинале. Если клавишу использует одна из кнопок 1–3 выше, она остаётся включённой."));
        // Off by default; on, the pause menu gets a Cheats entry (GameActivity.openPauseChoices).
        page.toggle(page.text("Cheats menu in pause", "Меню читов в паузе"), "cheats", false);
        page.toggle(page.text("Port settings in the game's options menu", "Настройки порта в меню игры"), "nativeMenu", true, true);
        page.label(page.text("On: the options menu of the game has the entry \"Port settings\". Off: the original menu. This window stays in both cases.",
            "Вкл.: в настройках игры есть пункт «Настройки порта». Выкл.: меню как в оригинале. Это окно остаётся в любом случае."));
        android.widget.Button reset = new android.widget.Button(activity);
        reset.setText(page.text("Reset positions", "Сбросить расстановку"));
        page.rows.addView(reset);
        reset.setOnClickListener(view -> new AlertDialog.Builder(activity)
            .setMessage(page.text("Reset button positions, sizes and visibility?", "Сбросить позиции, размеры и видимость кнопок?"))
            .setNegativeButton(page.text("Cancel", "Отмена"), null)
            .setPositiveButton(page.text("Reset", "Сброс"), (dialog, which) -> {
                GameActivity.portSetting("resetLayout", "1"); activity.controlsSettingsChanged(false);
            }).show());
        ScrollView scroll = new ScrollView(activity); scroll.addView(page.rows);
        return new AlertDialog.Builder(activity).setTitle(page.text("Graphics and controls", "Графика и управление"))
            .setView(scroll).setPositiveButton(page.text("Done", "Готово"), null)
            .setNeutralButton(page.text("Edit layout", "Изменить раскладку"), (dialog, which) -> edit.run());
    }
}
