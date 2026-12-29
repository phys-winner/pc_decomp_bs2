function PortText(English, Russian)
{
   return _root.PortRussian ? Russian : English;
}
function PortPageKeys(Page)
{
   if(Page == 0) return ["fpsLimit","renderResolution","renderScale","upscaler","anisotropy","playerFov","weaponFov","hudOffset","hdr","hdrOutput","pcColors","shadowDetail"];
   if(Page == 1) return ["touchSensitivity","touchGyro","touchGyroSensitivity","touchAcceleration","steadyLook","touchInvertY","touchFireCamera","touchAimAssist","padAimAssist","padLookAcceleration","helmetMode"];
   if(Page == 2) return ["touchPreset","touchButtonCount","touchSwitch","touchScale","touchOpacity","touchEnabled","touchMore","touchUse","touchDiary","touchVitals","editLayout","resetLayout"];
   if(Page == 3) return ["touchStickVisibility","touchStickDeadZone","touchStaticStick","haptic","hapticStrength","touchButton1","touchButton2","touchButton3","touchDuckMode","touchAimMode","touchPrompts","touchLeftHanded"];
   return ["physics60","fixScrounger","videoFill","cheats","communityEve","communityFov","communityContainer","openSettings"];
}
function PortPageName(Page)
{
   if(Page == 0) return _root.PortText("Graphics","Графика");
   if(Page == 1) return _root.PortText("Look","Обзор");
   if(Page == 2) return _root.PortText("Buttons","Кнопки");
   if(Page == 3) return _root.PortText("Input","Ввод");
   return _root.PortText("Game","Игра");
}
// Slider: [minimum, maximum, units per 1, default in units]. Whole units keep the decimal steps exact.
function PortSpec(Key)
{
   if(Key == "playerFov") return [55,120,1,75];
   if(Key == "weaponFov") return [40,100,1,60];
   if(Key == "hudOffset") return [0,15,1,5];
   if(Key == "touchSensitivity") return [4,300,100,22];
   if(Key == "touchGyroSensitivity") return [10,500,100,100];
   if(Key == "touchScale") return [65,160,100,100];
   if(Key == "touchOpacity") return [20,100,100,50];
   if(Key == "touchStickDeadZone") return [0,40,1,12];
   if(Key == "hapticStrength") return [0,100,100,100];
   return false;
}
// The values of a slider that stands on a few named positions.
function PortChoices(Key)
{
   if(Key == "fpsLimit") return _root.PortFpsChoices;
   if(Key == "anisotropy") return ["1","4","8","16"];
   if(Key == "renderResolution") return ["50","65","75","85","100"];
   if(Key == "renderScale") return ["50","60","70","75","80","90","100"];
   if(Key == "upscaler") return ["0","1","3"];
   if(Key == "touchGyro") return ["0","1","2","3","4"];
   if(Key == "helmetMode" || Key == "touchStickVisibility" || Key == "touchPreset" || Key == "touchButtonCount" || Key == "touchFireCamera") return ["0","1","2"];
   if(Key == "touchSwitch") return ["0","1"];
   if(Key == "touchButton1" || Key == "touchButton2" || Key == "touchButton3") return _root.PortActions;
   return false;
}
function PortKind(Key)
{
   if(Key == "editLayout" || Key == "resetLayout" || Key == "openSettings") return 3;
   if(_root.PortSpec(Key) || _root.PortChoices(Key)) return 2;
   return 1;
}
function PortKnown(Key)
{
   var Value = _root.PortValues[Key];
   return String(Value) != "undefined" && String(Value) != "Undefined" && String(Value) != "";
}
function PortValue(Key)
{
   if(_root.PortDragRow >= 0 && _root.PortKeys[_root.PortDragRow] == Key) return _root.PortDragValue;
   if(_root.PortKnown(Key)) return _root.PortValues[Key];
   var Spec = _root.PortSpec(Key);
   if(Spec) return Spec[3] / Spec[2];
   return "0";
}
function PortChoiceIndex(Key)
{
   var Choices = _root.PortChoices(Key);
   var Value = Number(_root.PortValue(Key));
   var Best = 0;
   var Distance = 1000000;
   for(var Index = 0; Index < Choices.length; Index++)
   {
      var Away = Math.abs(Number(Choices[Index]) - Value);
      if(Away < Distance)
      {
         Best = Index;
         Distance = Away;
      }
   }
   return Best;
}
function PortFraction(Key)
{
   var Spec = _root.PortSpec(Key);
   if(Spec) return Math.max(0,Math.min(1,(Number(_root.PortValue(Key)) * Spec[2] - Spec[0]) / (Spec[1] - Spec[0])));
   // A local first: this player frees a temporary list before it reads a member of it (opcode 4E, 10D902B0).
   var Choices = _root.PortChoices(Key);
   return _root.PortChoiceIndex(Key) / Math.max(1,Choices.length - 1);
}
function PortPercent(Value)
{
   return Math.round(Number(Value) * 100) + "%";
}
function PortCaption(Key)
{
   var Value = _root.PortValue(Key);
   var Index = Number(Value);
   if(Key == "fpsLimit") return _root.PortText("FPS limit: ","Ограничение FPS: ") + (Index == 0 ? _root.PortText("display refresh rate","частота дисплея") : Math.round(Index * 2) / 2);
   if(Key == "renderResolution") return _root.PortText("Game resolution: ","Разрешение игры: ") + Math.round(Index) + " %";
   if(Key == "renderScale") return _root.PortText("Render scale: ","Масштаб рендеринга: ") + Math.round(Index) + " %";
   if(Key == "upscaler") return _root.PortText("Upscaling: ","Увеличение: ") + (Index == 0 ? _root.PortText("bilinear","билинейное") : (Index == 1 ? "FSR 1" : "SGSR 1"));
   if(Key == "videoFill") return _root.PortText("Videos over the whole screen","Видео на весь экран");
   if(Key == "anisotropy") return _root.PortText("Anisotropy: ","Анизотропия: ") + Math.round(Index) + "x";
   if(Key == "playerFov") return _root.PortText("Player FOV: ","Обзор игрока: ") + Math.round(Index) + _root.PortText(" deg"," град.");
   if(Key == "weaponFov") return _root.PortText("Weapon FOV: ","Обзор оружия: ") + Math.round(Index) + _root.PortText(" deg"," град.");
   if(Key == "helmetMode") return Index == 2 ? _root.PortText("Helmet rim: fixed","Обод шлема: фиксированный") : Index == 1 ? _root.PortText("Helmet rim: as in 0.1.1","Обод шлема: как в 0.1.1") : _root.PortText("Helmet rim: off","Обод шлема: выкл.");
   if(Key == "hudOffset") return _root.PortText("HUD offset: ","Отступ интерфейса: ") + Math.round(Index) + " %";
   if(Key == "hdr") return _root.PortText("HDR rendering","HDR-рендеринг");
   if(Key == "hdrOutput") return _root.PortText("HDR output to the display","Вывод HDR на экран");
   if(Key == "pcColors") return _root.PortText("PC colors","Цвета как на ПК");
   if(Key == "shadowDetail") return _root.PortText("Shadow details","Детали в тенях");
   if(Key == "touchSensitivity") return _root.PortText("Sensitivity: ","Чувствительность: ") + Math.round(Index * 100) / 100;
   if(Key == "touchGyro")
   {
      if(Index == 1) return _root.PortText("Gyroscope: while firing","Гироскоп: при огне");
      if(Index == 2) return _root.PortText("Gyroscope: always","Гироскоп: всегда");
      if(Index == 3) return _root.PortText("Gyroscope: while aiming","Гироскоп: при прицеливании");
      if(Index == 4) return _root.PortText("Gyroscope: fire or aim","Гироскоп: огонь или прицел");
      return _root.PortText("Gyroscope: off","Гироскоп: выкл.");
   }
   if(Key == "touchGyroSensitivity") return _root.PortText("Gyro sensitivity: ","Чувствительность гироскопа: ") + Math.round(Index * 100) / 100;
   if(Key == "touchAcceleration") return _root.PortText("Look acceleration","Ускорение обзора");
   if(Key == "steadyLook") return _root.PortText("Steady look speed","Ровная скорость обзора");
   if(Key == "touchInvertY") return _root.PortText("Invert Y","Инверсия по Y");
   if(Key == "touchFireCamera") return Index == 2 ? _root.PortText("Turn while firing: off","Обзор при огне: выкл.") : Index == 1 ? _root.PortText("Turn while firing: weapon","Обзор при огне: оружие") : _root.PortText("Turn while firing: both","Обзор при огне: обе кнопки");
   if(Key == "padLookAcceleration") return _root.PortText("Gamepad acceleration","Ускорение (геймпад)");
   if(Key == "touchAimAssist") return _root.PortText("Aim assist (touch)","Помощь прицела (сенсор)");
   if(Key == "padAimAssist") return _root.PortText("Aim assist (gamepad)","Помощь прицела (геймпад)");
   if(Key == "touchPreset") return Index == 2 ? _root.PortText("Scheme: triggers","Схема: «Триггеры»") : Index == 1 ? _root.PortText("Scheme: two hands","Схема: «Две руки»") : _root.PortText("Scheme: joint","Схема: «Связка»");
   if(Key == "touchButtonCount") return _root.PortText("Buttons on screen: ","Кнопок на экране: ") + (Index == 2 ? 13 : Index == 1 ? 10 : 8);
   if(Key == "touchSwitch") return Index == 1 ? _root.PortText("Separate switch button: on","Отдельная кнопка смены: вкл.") : _root.PortText("Separate switch button: off","Отдельная кнопка смены: выкл.");
   if(Key == "touchScale") return _root.PortText("Button size: ","Размер кнопок: ") + _root.PortPercent(Value);
   if(Key == "touchOpacity") return _root.PortText("Opacity: ","Непрозрачность: ") + _root.PortPercent(Value);
   if(Key == "touchEnabled") return _root.PortText("On-screen controls","Экранные кнопки");
   if(Key == "touchLeftHanded") return _root.PortText("Left-handed","Для левши");
   if(Key == "touchMore") return _root.PortText("More button","Кнопка «Еще»");
   if(Key == "touchUse") return _root.PortText("Use button","Кнопка «Использовать»");
   if(Key == "touchDiary") return _root.PortText("Audio diary always","Аудиодневник всегда");
   if(Key == "touchPrompts") return _root.PortText("Touch prompts","Сенсорные подсказки");
   if(Key == "touchVitals") return _root.PortText("Health gauge","Шкала здоровья");
   if(Key == "touchStickVisibility")
   {
      if(Index == 0) return _root.PortText("Stick: hidden","Стик: скрыт");
      if(Index == 2) return _root.PortText("Stick: always shown","Стик: виден всегда");
      return _root.PortText("Stick: while touching","Стик: виден при касании");
   }
   if(Key == "touchStickDeadZone") return _root.PortText("Stick dead zone: ","Мертвая зона стика: ") + Math.round(Index) + "%";
   if(Key == "touchStaticStick") return _root.PortText("Fixed stick","Фиксированный стик");
   if(Key == "haptic") return _root.PortText("Vibration","Вибрация");
   if(Key == "hapticStrength") return _root.PortText("Vibration strength: ","Сила вибрации: ") + _root.PortPercent(Value);
   if(Key == "touchButton1" || Key == "touchButton2" || Key == "touchButton3")
      return _root.PortText("Button ","Кнопка ") + Key.substring(11,12) + ": " + _root.PortValues["actionName" + _root.PortChoiceIndex(Key)];
   if(Key == "touchDuckMode") return _root.PortText("Crouch: toggle","Присесть: переключать");
   if(Key == "touchAimMode") return _root.PortText("Aim: toggle","Прицел: переключать");
   if(Key == "physics60") return _root.PortText("60 Hz physics","Физика 60 Гц");
   if(Key == "fixScrounger") return _root.PortText("Scrounger: keep items","«Стервятник»: беречь");
   if(Key == "cheats") return _root.PortText("Cheats menu","Меню читов");
   if(Key == "communityEve") return _root.PortText("F9: EVE hypo","F9: EVE-гипо");
   if(Key == "communityFov") return _root.PortText("F10: 105 deg view","F10: обзор 105 град.");
   if(Key == "communityContainer") return _root.PortText("F6-F8: take item 1-3","F6-F8: взять предмет");
   if(Key == "editLayout") return _root.PortText("Move the buttons","Расставить кнопки");
   if(Key == "resetLayout") return _root.PortConfirmReset ? _root.PortText("Tap again to reset","Еще раз для сброса") : _root.PortText("Reset positions","Сбросить расстановку");
   return _root.PortText("All settings in a window","Все настройки в окне");
}
function PortRestart(Key)
{
   return Key == "renderResolution" || Key == "anisotropy" || Key == "hdrOutput" || Key == "shadowDetail" || Key == "touchDuckMode" || Key == "touchAimMode" ||
      Key == "communityEve" || Key == "communityFov" || Key == "communityContainer";
}
function PortHint(Key)
{
   if(Key == "renderResolution") return _root.PortText("Share of the display. Lower: faster and cooler, softer picture.","Доля от экрана. Ниже: быстрее и меньше нагрев, но мягче картинка.");
   if(Key == "renderScale") return _root.PortText("Part of the game resolution, at once. The upscaler brings it back to the full size.","Доля от разрешения игры, меняется сразу. До полного размера картинку доводит увеличение.");
   if(Key == "upscaler") return _root.PortText("Works when the picture is smaller than the display. FSR 1, SGSR 1: sharper edges.","Работает, когда картинка меньше экрана. FSR 1 и SGSR: четче контуры.");
   if(Key == "videoFill") return _root.PortText("On: videos fill the screen, top and bottom are cut. Off: 16:9 with bars.","Вкл.: видео на весь экран, верх и низ обрезаны. Выкл.: 16:9 с полосами.");
   if(Key == "hdr") return _root.PortText("On: as on PC, soft highlights and glow. Off: brighter mid tones and harder contrast.","Вкл.: как на ПК, мягкие блики и свечение. Выкл.: светлее полутона и резче контраст.");
   if(Key == "hdrOutput") return _root.PortText("Vulkan only, needs HDR rendering: lamps and fire become brighter than white.","Только Vulkan и с HDR-рендерингом: лампы и огонь ярче белого.");
   if(Key == "pcColors") return _root.PortText("On: textures and fog as on PC, darker and with more contrast.","Вкл.: текстуры и туман как на ПК, темнее и контрастнее.");
   if(Key == "shadowDetail") return _root.PortText("On: the darkest places keep their details. Off: as on PC, black.","Вкл.: в самых темных местах видны детали. Выкл.: как на ПК, чернота.");
   if(Key == "helmetMode") return _root.PortText("In 0.1.1 the rim follows weapon FOV. Fixed keeps it at 75 degrees.","В 0.1.1 обод зависит от обзора оружия. Фиксированный угол всегда равен 75 градусам.");
   if(Key == "steadyLook") return _root.PortText("The same swipe always turns the view equally, at any FPS.","Одинаковый жест всегда дает одинаковый поворот при любом FPS.");
   if(Key == "touchFireCamera") return _root.PortText("Drag a fire button to turn the view while firing.","Ведите палец по кнопке огня, чтобы поворачивать обзор.");
   if(Key == "touchAimAssist") return _root.PortText("The view follows a close enemy. Needs the game option Auto Aim.","Обзор следит за близким врагом. Нужно автоприцеливание в настройках игры.");
   if(Key == "padAimAssist") return _root.PortText("Soft lock on a close enemy. Needs the game option Auto Aim (on by default).","Мягкий захват близкого врага. Нужно автоприцеливание в настройках игры (обычно включено).");
   if(Key == "touchPreset") return _root.PortText("Choosing a scheme replaces your own positions.","Выбор схемы заменяет вашу собственную расстановку.");
   if(Key == "touchSwitch") return _root.PortText("Reload and plasmid buttons: swipe - switch, hold - wheel.","Кнопки перезарядки и плазмида: смахивание - смена, удержание - колесо.");
   if(Key == "touchDiary") return _root.PortText("Off: the button appears for a few seconds after a pickup.","Выкл.: кнопка появляется на несколько секунд после находки.");
   if(Key == "touchVitals") return _root.PortText("Tap the gauge for a first aid kit, hold it for more.","Касание шкалы - аптечка, удержание - меню «Еще».");
   if(Key == "touchStaticStick") return _root.PortText("Off: the stick starts where you touch.","Выкл.: центр стика там, где вы коснулись экрана.");
   if(Key == "touchDuckMode" || Key == "touchAimMode") return _root.PortText("On: tap to switch. Off: hold.","Вкл.: касание переключает. Выкл.: нужно удерживать.");
   if(Key == "physics60") return _root.PortText("Smoother falling bodies, more work for the processor.","Тела падают плавнее, но выше нагрузка на процессор.");
   if(Key == "fixScrounger") return _root.PortText("Searching again cannot destroy an item placed by hand.","Повторный обыск не уничтожит особый предмет.");
   if(Key == "communityEve" || Key == "communityFov" || Key == "communityContainer") return _root.PortText("Keyboard keys. Off: the keys work as in the original game.","Клавиши клавиатуры. Выкл.: как в оригинальной игре.");
   if(Key == "cheats") return _root.PortText("Adds a cheats entry to the pause choices of the port.","Добавляет пункт «Читы» в меню паузы порта.");
   return "";
}
// The embedded player has no String.split, and its indexOf counts bytes: only for plain ASCII lists.
function PortList(Value)
{
   var Items = [];
   var Begin = 0;
   while(Begin < Value.length)
   {
      var End = Value.indexOf("|",Begin);
      if(End < Begin) End = Value.length;
      Items[Items.length] = Value.substring(Begin,End);
      Begin = End + 1;
   }
   return Items;
}
// Called by the port for every requested key.
function PortSet(Key, Value)
{
   if(Key == "language")
   {
      _root.PortRussian = Value == "rus";
      return;
   }
   if(Key == "fpsChoices")
   {
      _root.PortFpsChoices = _root.PortList(Value);
      return;
   }
   if(Key == "actions")
   {
      _root.PortActions = _root.PortList(Value);
      return;
   }
   if(Key == "status")
   {
      _root.PortStatus = Value;
      return;
   }
   _root.PortValues[Key] = Value;
}
// Full paths only: this player loses clips kept in local variables. It also
// still hit-tests children of a hidden clip, so unused parts leave the stage.
function PortLayout()
{
   var Count = _root.PortKeys.length;
   _root.PortSplit = Math.ceil(Count / 2);
   var Mask = 0;
   for(var Row = 0; Row < 12; Row++)
   {
      if(Row >= Count)
      {
         _root.PortPanel["Row" + Row]._x = -16384;
         continue;
      }
      var Kind = _root.PortKind(_root.PortKeys[Row]);
      _root.PortPanel["Row" + Row]._x = Row < _root.PortSplit ? _root.PortColumnLeft : _root.PortColumnRight;
      _root.PortPanel["Row" + Row]._y = _root.PortRowTop + (Row < _root.PortSplit ? Row : Row - _root.PortSplit) * _root.PortRowPitch;
      _root.PortPanel["Row" + Row].Side._x = Kind == 1 ? 0 : -16384;
      _root.PortPanel["Row" + Row].Toggle._x = Kind == 1 ? _root.PortToggleX : -16384;
      _root.PortPanel["Row" + Row].Middle._x = Kind == 1 ? -16384 : 0;
      _root.PortPanel["Row" + Row].Middle._y = Kind == 3 ? _root.PortActionLabelY : _root.PortSliderLabelY;
      _root.PortPanel["Row" + Row].Slider._x = Kind == 2 ? _root.PortSliderX : -16384;
      _root.PortPanel["Row" + Row].Plate._x = Kind == 3 ? 0 : -16384;
      if(Kind == 2) Mask |= 1 << Row;
   }
   fscommand("PortSettings","layout=" + Count + "|" + Mask);
}
function PortRenderRow(Row)
{
   var Key = _root.PortKeys[Row];
   var Kind = _root.PortKind(Key);
   var Caption = _root.PortCaption(Key);
   var Color = _root.selectorPos == Row ? 3394815 : 13882323;
   if(Kind == 1)
   {
      _root.PortPanel["Row" + Row].Side.OptionLabel = Caption;
      _root.PortPanel["Row" + Row].Side.OptionTextColor.textColor = Color;
      _root.PortPanel["Row" + Row].Toggle.gotoAndStop(Number(_root.PortValue(Key)) == 1 ? 1 : 2);
      return;
   }
   _root.PortPanel["Row" + Row].Middle.OptionLabel = Caption;
   _root.PortPanel["Row" + Row].Middle.OptionTextColor.textColor = Color;
   if(Kind == 2) _root.PortPanel["Row" + Row].Slider.gotoAndStop(1 + Math.round(99 * _root.PortFraction(Key)));
}
function PortRender()
{
   for(var Page = 0; Page < 5; Page++)
   {
      _root.PortPanel["Tab" + Page].OptionLabel = _root.PortPageName(Page);
      _root.PortPanel["Tab" + Page].OptionTextColor.textColor = Page == _root.PortPage ? (_root.selectorPos == -2 ? 3394815 : 16777164) : 9211020;
      _root.PortPanel["Tab" + Page].Lit._x = Page == _root.PortPage ? 0 : -16384;
   }
   for(var Row = 0; Row < _root.PortKeys.length; Row++) _root.PortRenderRow(Row);
   _root.PortPanel.Header.OptionLabel = _root.PortText("Port settings","Настройки порта");
   var Key = _root.selectorPos >= 0 && _root.selectorPos < _root.PortKeys.length ? _root.PortKeys[_root.selectorPos] : "";
   var Hint = Key == "" ? "" : _root.PortHint(Key);
   if(Key != "" && _root.PortRestart(Key)) Hint = Hint + (Hint == "" ? "" : " ") + _root.PortText("Applies after a restart.","Применится после перезапуска.");
   if(_root.PortStatus != "") Hint = _root.PortStatus;
   if(Hint == "") Hint = _root.PortText("Changes are saved at once.","Изменения сохраняются сразу.");
   _root.PortPanel.Status.OptionLabel = Hint;
}
function PortShow(Page)
{
   _root.PortDragRow = -1;
   _root.PortConfirmReset = false;
   _root.PortStatus = "";
   _root.PortPage = Page;
   var Keys = _root.PortPageKeys(Page);
   _root.PortKeys = [];
   for(var Index = 0; Index < Keys.length; Index++)
   {
      if(Keys[Index] != "hdrOutput" || _root.PortValues.hdrAvailable == "1") _root.PortKeys[_root.PortKeys.length] = Keys[Index];
   }
   _root.maxSelections = _root.PortKeys.length + 1;
   for(Index = 0; Index < _root.PortKeys.length; Index++)
   {
      if(_root.PortKind(_root.PortKeys[Index]) != 3) fscommand("PortSettings","get=" + _root.PortKeys[Index]);
   }
   _root.PortLayout();
   _root.PortRender();
}
function PortFocus(Row)
{
   if(_root.PortDragRow >= 0 || _root.selectorPos == Row) return;
   _root.selectorPos = Row;
   _root.PortStatus = "";
   if(_root.PortKeys[Row] != "resetLayout") _root.PortConfirmReset = false;
   fscommand("RunConsoleCommand","Command=PlayFrontEndSound 1");
   _root.PortRender();
}
function PortWrite(Key, Value)
{
   if(_root.PortKnown(Key) && Number(Value) == Number(_root.PortValues[Key])) return;
   fscommand("PortSettings",Key + "=" + Value);
}
function PortTrack()
{
   var Key = _root.PortKeys[_root.PortDragRow];
   var Part = (_root._xmouse - _root.PortPanel["Row" + _root.PortDragRow]._x - _root.PortKnobLeft) / _root.PortKnobTravel;
   if(isNaN(Part)) return;
   Part = Math.max(0,Math.min(1,Part));
   var Spec = _root.PortSpec(Key);
   if(Spec) _root.PortDragValue = (Spec[0] + Math.round(Part * (Spec[1] - Spec[0]))) / Spec[2];
   else
   {
      var Choices = _root.PortChoices(Key);
      _root.PortDragValue = Choices[Math.round(Part * (Choices.length - 1))];
   }
   _root.PortRenderRow(_root.PortDragRow);
}
function PortPress(Row)
{
   if(Row >= _root.PortKeys.length) return;
   _root.PortFocus(Row);
   var Key = _root.PortKeys[Row];
   if(_root.PortKind(Key) != 2) return;
   _root.PortDragValue = _root.PortValue(Key);
   _root.PortDragRow = Row;
   _root.PortTrack();
}
function PortRelease(Row, Inside)
{
   if(_root.PortDragRow >= 0)
   {
      _root.PortTrack();
      var Dragged = _root.PortKeys[_root.PortDragRow];
      var Value = _root.PortDragValue;
      _root.PortDragRow = -1;
      _root.PortWrite(Dragged,Value);
      _root.PortRender();
      return;
   }
   if(!Inside || Row >= _root.PortKeys.length) return;
   var Key = _root.PortKeys[Row];
   if(_root.PortKind(Key) == 3)
   {
      _root.PortAction(Key);
      return;
   }
   // The ON and OFF lamps set their own state, the rest of the row switches.
   var Place = _root._xmouse - _root.PortPanel["Row" + Row]._x;
   var Wanted = Number(_root.PortValue(Key)) == 1 ? "0" : "1";
   if(Place >= _root.PortOffLeft) Wanted = "0";
   else if(Place >= _root.PortOnLeft) Wanted = "1";
   _root.PortToggle(Key,Wanted);
}
function PortToggle(Key, Value)
{
   fscommand("RunConsoleCommand","Command=PlayFrontEndSound 2");
   _root.PortWrite(Key,Value);
   _root.PortRender();
}
function PortAction(Key)
{
   fscommand("RunConsoleCommand","Command=PlayFrontEndSound 2");
   if(Key == "resetLayout")
   {
      if(!_root.PortConfirmReset) _root.PortConfirmReset = true;
      else
      {
         _root.PortConfirmReset = false;
         fscommand("PortSettings","resetLayout=1");
         _root.PortStatus = _root.PortText("The button layout is reset.","Расстановка кнопок сброшена.");
      }
      _root.PortRender();
      return;
   }
   if(Key == "editLayout" && _root.bInMainMenu)
   {
      _root.PortStatus = _root.PortText("Start the game first, then move the buttons.","Сначала войдите в игру, затем расставьте кнопки.");
      _root.PortRender();
      return;
   }
   fscommand("PortSettings",Key + "=1");
   if(Key == "editLayout") fscommand("ResumeSelected");
}
// Keyboard and gamepad: one step per press.
function PortStep(Direction)
{
   if(_root.PortDragRow >= 0) return;
   if(_root.selectorPos == -2)
   {
      _root.PortTab(_root.PortPage + Direction);
      return;
   }
   if(_root.selectorPos < 0 || _root.selectorPos >= _root.PortKeys.length) return;
   var Key = _root.PortKeys[_root.selectorPos];
   var Kind = _root.PortKind(Key);
   if(Kind == 1) _root.PortToggle(Key,Direction > 0 ? "0" : "1");
   if(Kind != 2) return;
   var Spec = _root.PortSpec(Key);
   if(Spec)
   {
      var Units = Number(_root.PortValue(Key)) * Spec[2];
      var Step = Direction > 0 ? Math.floor(Units + 0.000001) + 1 : Math.ceil(Units - 0.000001) - 1;
      _root.PortWrite(Key,Math.max(Spec[0],Math.min(Spec[1],Step)) / Spec[2]);
   }
   else
   {
      var Choices = _root.PortChoices(Key);
      _root.PortWrite(Key,Choices[Math.max(0,Math.min(Choices.length - 1,_root.PortChoiceIndex(Key) + Direction))]);
   }
   _root.PortRender();
}
function PortTab(Page)
{
   if(Page < 0) Page = 4;
   if(Page > 4) Page = 0;
   if(_root.selectorPos != -2) _root.selectorPos = -1;
   fscommand("RunConsoleCommand","Command=PlayFrontEndSound 2");
   _root.PortShow(Page);
}
function PortMove(Direction)
{
   if(_root.PortDragRow >= 0) return;
   if(_root.UpDownMovementKiller._currentframe >= 2) return;
   _root.UpDownMovementKiller.gotoAndPlay(2);
   var Count = _root.PortKeys.length;
   var Row = _root.selectorPos;
   // Order: tabs (-2), rows, Back (Count).
   if(Row == -1) Row = Direction > 0 ? 0 : Count;
   else if(Row == -2) Row = Direction > 0 ? 0 : Count;
   else if(Row + Direction < 0 || Row + Direction > Count) Row = -2;
   else Row = Row + Direction;
   _root.PortFocus(Row);
}
function UIHighlightUp()
{
   _root.PortMove(-1);
}
function UIHighlightDown()
{
   _root.PortMove(1);
}
function UIHighlightLeft()
{
   _root.PortStep(-1);
}
function UIHighlightRight()
{
   _root.PortStep(1);
}
function AcceptOrSelect()
{
   if(_root.selectorPos == -2)
   {
      _root.PortTab(_root.PortPage + 1);
      return;
   }
   if(_root.selectorPos < 0) return;
   if(_root.selectorPos >= _root.PortKeys.length)
   {
      _root.CancelOrExit();
      return;
   }
   var Key = _root.PortKeys[_root.selectorPos];
   var Kind = _root.PortKind(Key);
   if(Kind == 1) _root.PortToggle(Key,Number(_root.PortValue(Key)) == 1 ? "0" : "1");
   else if(Kind == 3) _root.PortAction(Key);
}
function CancelOrExit()
{
   _root.PortDragRow = -1;
   if(_root.bInMainMenu) fscommand("RunConsoleCommand","Command=PlayFrontEndSound 3");
   fscommand("PortSettings","layout=0|0");
   _root.SwitchToPCOptionsScreen();
}
function OnEnterFrame()
{
   if(_root.PortDragRow >= 0) _root.PortTrack();
}
function SetOption(OptionType, Text)
{
}
function StartPressed()
{
}
function ChangeStorage()
{
}
function DeleteSave()
{
}
function UIHighlightUpSpecialCode()
{
}
function UIHighlightDownSpecialCode()
{
}
_root.Gatherer0._visible = false;
_root.Gatherer1._visible = false;
_root.Gatherer2._visible = false;
_root.Gatherer3._visible = false;
_root.Gatherer4._visible = false;
_root.Gatherer5._visible = false;
_root.Gatherer6._visible = false;
_root.Gatherer7._visible = false;
_root.Gatherer8._visible = false;
_root.Gatherer9._visible = false;
_root.Gatherer10._visible = false;
_root.GathererLabel._visible = false;
_root.rightBox._visible = false;
_root.PortValues = new Object();
_root.PortFpsChoices = ["0"];
_root.PortActions = ["0"];
_root.PortStatus = "";
_root.PortDragRow = -1;
_root.PortKeys = [];
_root.selectorPos = -1;
fscommand("PortSettings","open=1");
// The first opening has no page yet, and this player takes undefined for 0 in a comparison: "undefined >= 0" is true.
_root.PortShow(_root.PortPage > 0 && _root.PortPage < 5 ? _root.PortPage : 0);
stop();
