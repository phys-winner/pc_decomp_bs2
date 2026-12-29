// Runs android/flash/port_settings_bs2.as (valid JavaScript) against a small model of the movie and of the port.
// usage: node tests/test_native_settings.js [folder for page0..4.json (preview input) and captions.json]
"use strict";
const fs = require("fs"), path = require("path"), assert = require("assert");
const file = path.join(__dirname, "../android/flash/port_settings_bs2.as");
const source = fs.readFileSync(file, "utf8");
const names = [...source.matchAll(/^function (\w+)\(/gm)].map(m => m[1]);
assert.strictEqual(new Set(names).size, names.length, "a function is defined twice");

// The names the port really sends (AssignableActions.java).
const java = fs.readFileSync(path.join(__dirname, "../android/app/src/org/bioshock2/port/AssignableActions.java"), "utf8");
const list = name => [...new RegExp(`String\\[\\] ${name} = \\{([^}]*)\\}`).exec(java)[1].matchAll(/"([^"]*)"/g)].map(m => m[1]);
const actionNames = {rus: list("RU"), int: list("EN")};
assert(actionNames.rus.length > 3 && actionNames.rus.length === actionNames.int.length);

function clip() {
  const own = {frame: 1, textColor: 0};
  return new Proxy(own, {
    get(target, key) {
      if (key === "gotoAndStop" || key === "gotoAndPlay") return frame => { target.frame = frame; };
      if (key === "_currentframe") return 1;
      if (key in target || typeof key === "symbol") return target[key];
      return /^(_|Option(?!TextColor))/.test(key) ? undefined : (target[key] = clip());
    }});
}
// The movie is SWF 6: the game's player counts undefined as 0 in < and > (to_number 10D872B0, opcode 49 at 10D91AFD).
const number = value => value === undefined ? 0 : value;
const player = source.replace(/(_root\.\w+) (>=|<=|>|<) /g, "_number($1) $2 ");
assert(player.includes("_number(_root.PortPage) "));
// before: the _root of an earlier opening; the movie keeps its variables until the game loads it again.
function start(language, settings = {}, menu = false, before = undefined) {
  const log = [], stored = Object.assign({}, settings);
  const root = before || {PortPanel: clip(), UpDownMovementKiller: clip(), rightBox: clip(), GathererLabel: clip(), _xmouse: 0,
    bInMainMenu: menu, SwitchToPCOptionsScreen() { log.push("hub"); }};
  for (let i = 0; i < 11; i++) root["Gatherer" + i] = clip();
  const fscommand = (command, args) => {
    log.push(command + " " + (args || ""));
    if (command !== "PortSettings") return;
    const at = args.indexOf("="), key = args.slice(0, at), value = args.slice(at + 1);
    if (key === "open") {
      root.PortSet("language", language);
      root.PortSet("fpsChoices", "0|30|60|90|120|144");
      root.PortSet("hdrAvailable", "1");
      root.PortSet("actions", actionNames[language].map((name, i) => i).join("|"));
      actionNames[language].forEach((name, i) => root.PortSet("actionName" + i, name));
    } else if (key === "get") { if (value in stored) root.PortSet(value, stored[value]); }
    else if (key !== "layout" && !/Layout$|^openSettings$/.test(key)) { stored[key] = value; root.PortSet(key, value); }
  };
  const expose = names.map(n => `_root.${n}=${n};`).join("");
  // FFDec's compiler puts undeclared loop variables on _root; strict mode would hide that, so run it sloppy.
  new Function("_root", "fscommand", "stop", "_number", expose + player
    .replace("_root.PortValues = new Object();", "_root.PortColumnLeft=412;_root.PortColumnRight=870;_root.PortRowTop=212;" +
      "_root.PortRowPitch=61;_root.PortToggleX=2;_root.PortOnLeft=81;_root.PortOffLeft=151;_root.PortSliderX=-161;" +
      "_root.PortKnobLeft=-134;_root.PortKnobTravel=277;_root.PortSliderLabelY=-27;_root.PortActionLabelY=-9;$&"))(root, fscommand, () => {}, number);
  return {root, log, stored};
}
const row = (g, key) => { const i = g.root.PortKeys.indexOf(key); assert(i >= 0, key); return i; };
const x = (g, r) => g.root.PortPanel["Row" + r]._x;

const shows = (g, page, first) => {
  assert.strictEqual(g.root.PortPage, page, "page of the opened menu");
  assert.strictEqual(g.root.PortKeys[0], first);
  assert.deepStrictEqual([0, 1, 2, 3, 4].filter(tab => g.root.PortPanel["Tab" + tab].Lit._x === 0), [page], "one marked tab");
};
for (const menu of [true, false]) { // the first opening shows the first tab; a later one the tab that was left
  let g = start("rus", {}, menu); shows(g, 0, "fpsLimit");
  g.root.CancelOrExit(); g = start("rus", {}, menu, g.root); shows(g, 0, "fpsLimit");
  g.root.PortTab(2); shows(g, 2, "touchPreset"); // touch and mouse
  g.root.CancelOrExit(); g = start("rus", {}, menu, g.root); shows(g, 2, "touchPreset");
  g.root.PortTab(4); g.root.CancelOrExit(); g = start("rus", {}, menu, g.root); shows(g, 4, "physics60");
  g = start("rus", {}, menu); // keyboard and gamepad, from the first opening
  g.root.UIHighlightDown(); g.root.UIHighlightUp(); assert.strictEqual(g.root.selectorPos, -2);
  g.root.UIHighlightRight(); shows(g, 1, "touchSensitivity");
  g.root.UIHighlightLeft(); g.root.UIHighlightLeft(); shows(g, 4, "physics60");
  g.root.AcceptOrSelect(); shows(g, 0, "fpsLimit");
}
for (const language of ["rus", "int"]) {
  const g = start(language), r = g.root;
  assert(g.log.includes("PortSettings open=1"));
  const seen = new Set();
  for (let page = 0; page < 5; page++) {
    r.PortTab(page);
    assert(r.PortKeys.length > 0 && r.PortKeys.length <= 12, "page size");
    r.PortKeys.forEach((key, i) => {
      assert(!seen.has(key), key + " is on two pages"); seen.add(key);
      const text = r.PortCaption(key);
      assert(text && !/undefined|NaN/.test(text), key + ": " + text);
      if (key !== "openSettings") assert(text !== r.PortCaption("openSettings"), key + " has no caption");
      assert([412, 870].includes(x(g, i)));
      if (r.PortKind(key) !== 3) assert(g.log.includes("PortSettings get=" + key), key + " is not read");
    });
    for (let i = r.PortKeys.length; i < 12; i++) assert.strictEqual(x(g, i), -16384);
  }
  assert.strictEqual(/[А-я]/.test(r.PortCaption("hdr")), language === "rus");
}
for (const language of ["rus", "int"]) {
  const g = start(language), r = g.root;
  r.PortTab(1);
  const i = row(g, "helmetMode"), labels = new Set();
  assert.strictEqual(r.PortChoiceIndex("helmetMode"), 0);
  for (const mode of [1, 2, 0]) {
    r._xmouse = x(g, i) - 134 + 277 * mode / 2;
    r.PortPress(i); r.PortRelease(i, true);
    assert.strictEqual(g.stored.helmetMode, String(mode));
    labels.add(r.PortCaption("helmetMode"));
  }
  assert.strictEqual(labels.size, 3);
}
{ // toggle: the lamps set, the rest of the row switches; the value comes back from the port
  const g = start("int", {hdr: "1", pcColors: "0"}), r = g.root, i = row(g, "hdr");
  const tap = at => { r._xmouse = x(g, i) + at; r.PortFocus(i); r.PortPress(i); r.PortRelease(i, true); };
  tap(110); assert.strictEqual(g.stored.hdr, "1");
  assert(!g.log.includes("PortSettings hdr=1"), "no write without a change");
  tap(180); assert.strictEqual(g.stored.hdr, "0");
  assert.strictEqual(r.PortPanel["Row" + i].Toggle.frame, 2);
  tap(-100); assert.strictEqual(g.stored.hdr, "1");
  assert.strictEqual(r.PortPanel["Row" + i].Toggle.frame, 1);
  r.PortPress(i); r.PortRelease(i, false); assert.strictEqual(g.stored.hdr, "1", "release outside does nothing");
}
{ // slider: follows the pointer, writes once at the release, inside or outside of the row
  const g = start("int", {playerFov: "75"}), r = g.root, i = row(g, "playerFov");
  r._xmouse = x(g, i) - 134; r.PortPress(i);
  for (const at of [-100, 0, 143, 500]) { r._xmouse = x(g, i) + at; r.OnEnterFrame(); }
  assert.strictEqual(g.stored.playerFov, "75");
  assert.strictEqual(r.PortPanel["Row" + i].Slider.frame, 100);
  r.PortFocus(0); assert.strictEqual(r.selectorPos, i, "focus stays on the dragged row");
  r.PortRelease(i, false); assert.strictEqual(g.stored.playerFov, "120");
  assert.strictEqual(g.log.filter(l => /^PortSettings playerFov=/.test(l)).length, 1);
  assert.strictEqual(r.PortDragRow, -1);
  const f = row(g, "fpsLimit"); r._xmouse = x(g, f) - 134 + 277 * .4; r.PortPress(f); r.PortRelease(f, true);
  assert.strictEqual(g.stored.fpsLimit, "60");
}
{ // keyboard and gamepad
  const g = start("int", {touchSensitivity: "0.22", touchGyro: "4", steadyLook: "0"}), r = g.root;
  r.PortTab(1); r.UIHighlightDown(); assert.strictEqual(r.selectorPos, 0);
  r.UIHighlightRight(); assert.strictEqual(Number(g.stored.touchSensitivity), .23);
  r.UIHighlightLeft(); r.UIHighlightLeft(); assert.strictEqual(Number(g.stored.touchSensitivity), .21);
  r.UIHighlightDown(); r.UIHighlightRight(); assert.strictEqual(g.stored.touchGyro, "4");
  r.UIHighlightLeft(); assert.strictEqual(g.stored.touchGyro, "3");
  r.PortFocus(row(g, "steadyLook")); r.AcceptOrSelect(); assert.strictEqual(g.stored.steadyLook, "1");
  r.PortFocus(0); r.UIHighlightUp(); assert.strictEqual(r.selectorPos, -2);
  r.UIHighlightRight(); assert.strictEqual(r.PortPage, 2); assert.strictEqual(r.selectorPos, -2);
  r.UIHighlightUp(); assert.strictEqual(r.selectorPos, r.PortKeys.length);
  r.AcceptOrSelect(); assert.strictEqual(g.log[g.log.length - 1], "hub");
}
{ // actions
  const g = start("int", {}, true), r = g.root; r.PortTab(2);
  const reset = row(g, "resetLayout"), edit = row(g, "editLayout");
  const tap = i => { r.PortFocus(i); r.PortPress(i); r.PortRelease(i, true); };
  tap(reset); assert(!g.log.includes("PortSettings resetLayout=1"));
  tap(edit); assert(!g.log.includes("PortSettings editLayout=1"), "no layout editor in the main menu");
  tap(reset); assert(!g.log.includes("PortSettings resetLayout=1"), "the question is asked again after another row");
  tap(reset); assert(g.log.includes("PortSettings resetLayout=1"));
  r.bInMainMenu = false; tap(edit);
  assert.deepStrictEqual(g.log.slice(-2), ["PortSettings editLayout=1", "ResumeSelected "]);
}
if (process.argv[2]) {
  const captions = [];
  for (const language of ["rus", "int"]) {
    const g = start(language), r = g.root;
    for (let page = 0; page < 5; page++) {
      r.PortTab(page);
      const hints = r.PortKeys.map((key, i) => { r.PortFocus(i); return r.PortPanel.Status.OptionLabel; });
      for (const key of r.PortKeys) {
        const all = r.PortChoices(key) || (r.PortSpec(key) ? [r.PortSpec(key)[1] / r.PortSpec(key)[2]] : [""]);
        for (const value of all) { r.PortValues[key] = value; captions.push([language, r.PortKind(key), r.PortCaption(key)]); }
        r.PortValues[key] = undefined;
      }
      hints.forEach(h => captions.push([language, 4, h]));
      captions.push([language, 5, r.PortPageName(page)]);
      if (language === "rus") fs.writeFileSync(path.join(process.argv[2], `page${page}.json`), JSON.stringify({page,
        title: r.PortPanel.Header.OptionLabel, status: hints[Math.min(5, hints.length - 1)], tabs: [0, 1, 2, 3, 4].map(p => r.PortPageName(p)),
        rows: r.PortKeys.map(key => [r.PortKind(key), r.PortCaption(key)])}));
    }
  }
  fs.writeFileSync(path.join(process.argv[2], "captions.json"), JSON.stringify(captions));
}
console.log("native settings script: ok (" + names.length + " functions)");
