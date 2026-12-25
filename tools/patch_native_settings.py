"""Add the port's settings page to the original BioShock 2 pause movie (pausePC.swf).

The original frames 1-24 stay as they are, except for one more entry in the options hub (frame 6).
The page itself is a new root frame 25 built from the movie's own backdrop, lamps, slider, buttons and
fonts; its script is android/flash/port_settings_bs2.as. The owner's file is only read.

usage: patch_native_settings.py [--source pausePC.swf] [--output out.swf] [--preview page.json]
--preview writes a copy with the Russian captions of one page as static text, for a picture check with FFDec.
"""
import argparse
import copy
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zlib

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "gamedata/gog/SP/Content/FlashMovies/pausePC.swf"
SOURCE_SHA256 = "7a6c09d11b96e19907da863ca949eb396fb68a0ceb3d2309db353b8f4f627566"
SCRIPT = ROOT / "android/flash/port_settings_bs2.as"
OUTPUT = ROOT / "build/native-settings/pausePC.swf"
JAVA = Path(os.environ.get("PORT_JAVA") or Path(os.environ.get("JAVA_HOME", "")) / "bin/java.exe")
FFDEC = Path(os.environ.get("PORT_FFDEC", "ffdec-cli.jar"))   # JPEXS Free Flash Decompiler

FRAME = 25
HUB_FRAME = 6
HUB_COLOUR = """function PortHubColor()
{
   _root.SlotHolder.Slot4.OptionTextColor.textColor = _root.selectorPos == 4 ? 8121586 : 16777164;
}
"""         # 7BECF2 and FFFFCC, the colours of the other rows
ROWS = 12
# Stage pixels (1280x720); the inner field of the original option panel is about 183..1099 x 125..615.
COLUMNS = (412, 870)
ROW_WIDTH, ROW_TOP, ROW_PITCH, ROW_HEIGHT = 444, 212, 61, 58
TAB_Y, TAB_PITCH, TAB_WIDTH, TAB_HEIGHT = 152, 176, 168, 44
STATUS_Y = 556
TOGGLE_X = 2                              # char 286: lamps at 79..218 from its origin
ON_LEFT, OFF_LEFT = TOGGLE_X + 79, TOGGLE_X + 149
SLIDER_X, SLIDER_Y = -161, 9              # char 295: knob centre 27.2 + 2.8 per frame
KNOB_LEFT, KNOB_TRAVEL = SLIDER_X + 27, 277
SLIDER_LABEL_Y, ACTION_LABEL_Y = -27, -9
# Stock characters
LABEL_RIGHT, LABEL_CENTRE = ("274", "275"), ("291", "292")
TITLE, TOGGLE, SLIDER, PLATE_UP, PLATE_OVER = ("383", "384"), "286", "295", "145", "147"
HIT_BUTTON, HUB_BUTTON, HUB_HOLDER, HUB_SLOT = "376", "262", "258", "257"
# Backdrop of frame 9 and the Back button of frame 6: depth, character, x, y, scale x, scale y
BACKDROP = ((1, "132", 636.3, 390.4, 11.480, 6.631), (2, "134", 221.9, -11.1, .660, .660),
            (4, "136", 1025.9, -44.4, .661, .661), (6, "90", 795.0, -54.5, .472, .472),
            (8, "92", 457.9, -5.8, .434, .434), (10, "93", 637.1, 68.6, .842, .842),
            (11, "97", 435.4, 35.9, 1, 1), (13, "97", 842.0, 35.9, -1, 1),
            (17, "139", 155.6, 96.5, 1, 1), (35, "199", 811.8, 627.0, -1, 1),
            (94, "239", 589.0, 628.5, 1, 1), (96, "200", 633.0, 676.8, .829, .829),
            (100, "240", 532.8, 668.4, .829, .829), (101, "241", 531.5, 667.2, .829, .829))
PANEL_DEPTH = 120


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def ffdec(*args):
    result = subprocess.run([str(JAVA), "-Xmx2g", "-jar", str(FFDEC), "-onerror", "abort", *map(str, args)],
                            capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300)
    if result.returncode:
        raise RuntimeError(result.stdout[-2000:] + result.stderr[-2000:])
    return result.stdout


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"Original script changed: {text.count(old)} x {old!r}")
    return text.replace(old, new)


class Movie:
    def __init__(self, xml):
        self.tree = ET.parse(xml)
        self.root = self.tree.getroot()
        self.tags = self.root.find("tags")
        self.definitions = {}
        used = set()
        for tag in self.tags:
            for key in ("spriteId", "buttonId", "characterID", "shapeId", "fontID", "fontId", "characterId"):
                if tag.get(key, "").isdecimal():
                    used.add(int(tag.get(key)))
                    if tag.get("type", "").startswith("Define"):
                        self.definitions.setdefault(tag.get(key), tag)
                        break
            if tag.get("type") == "UnknownTag" and tag.get("unknownData"):
                used.add(int.from_bytes(bytes.fromhex(tag.get("unknownData")[:4]), "little"))
        self.next = max(used) + 1000        # far from every original id, unknown image tags included
        self.added, self.scripts = [], {}

    def allocate(self):
        self.next += 1
        if self.next >= 65535:
            raise ValueError("SWF character ID overflow")
        return str(self.next)

    def clone(self, ident, key):
        node = copy.deepcopy(self.definitions[ident])
        new = self.allocate()
        node.set(key, new)
        self.added.append(node)
        return node, new

    def text(self, ident, width=None, height=None, variable="OptionLabel", initial="", size=None, lines=False):
        node, new = self.clone(ident, "characterID")
        node.set("variableName", variable)
        node.set("html", "false")
        node.set("hasText", "true" if initial else "false")
        if initial:
            node.set("initialText", initial)
        elif "initialText" in node.attrib:
            del node.attrib["initialText"]
        if size:
            node.set("fontHeight", str(round(size * 20)))
        if lines:
            node.set("multiline", "true")
            node.set("wordWrap", "true")
        bounds = node.find("bounds")
        for key, value in (("Xmax", width), ("Ymax", height)):
            if value:
                bounds.set(key, str(round(value * 20)))
        for key in ("nbits",):
            bounds.attrib.pop(key, None)
        return new

    @staticmethod
    def place(character, depth, x=0, y=0, name=None, sx=1, sy=1):
        node = ET.Element("item", {
            "type": "PlaceObject2Tag", "characterId": str(character), "depth": str(depth), "forceWriteAsLong": "true",
            "placeFlagHasCharacter": "true", "placeFlagHasClipActions": "false", "placeFlagHasClipDepth": "false",
            "placeFlagHasColorTransform": "false", "placeFlagHasMatrix": "true",
            "placeFlagHasName": str(name is not None).lower(), "placeFlagHasRatio": "false", "placeFlagMove": "false"})
        if name is not None:
            node.set("name", name)
        ET.SubElement(node, "matrix", {
            "type": "MATRIX", "hasRotate": "false", "hasScale": str(sx != 1 or sy != 1).lower(), "scaleX": str(sx),
            "scaleY": str(sy), "rotateSkew0": "0", "rotateSkew1": "0", "translateX": str(round(x * 20)),
            "translateY": str(round(y * 20))})
        return node

    def sprite(self, children):
        new = self.allocate()
        node = ET.Element("item", {"type": "DefineSpriteTag", "spriteId": new, "frameCount": "1", "hasEndTag": "true",
                                   "forceWriteAsLong": "true"})
        sub = ET.SubElement(node, "subTags")
        sub.extend(children)
        ET.SubElement(sub, "item", {"type": "ShowFrameTag", "forceWriteAsLong": "false"})
        self.added.append(node)
        return new

    def label(self, pair, x, y, width, height=20, initial="", size=None, lines=False):
        """Dark copy below, coloured text above: the look of every original caption."""
        dark, face = (self.text(ident, width, height, initial=initial, size=size, lines=lines) for ident in pair)
        return [self.place(dark, 1, x + 1, y + 1), self.place(face, 2, x, y, "OptionTextColor")]

    def hit(self, width, height, **events):
        """Invisible button: the hit shape (48x32, centred) and the event records of the original slider button."""
        node, new = self.clone(HIT_BUTTON, "buttonId")
        records = list(node.find("characters"))
        if len(records) != 1 or records[0].get("buttonStateHitTest") != "true" or records[0].get("characterId") != "1":
            raise ValueError("Original slider button changed")
        records[0].find("placeMatrix").attrib.update({
            "hasScale": "true", "scaleX": str(width / 48), "scaleY": str(height / 32), "translateX": "0", "translateY": "0"})
        for key in ("nScaleBits", "nTranslateBits", "nRotateBits"):
            records[0].find("placeMatrix").attrib.pop(key, None)
        actions = node.find("actions")
        original = {}
        for item in actions:
            flags = [key for key, value in item.attrib.items() if key.startswith("cond") and value == "true"]
            original[tuple(flags)] = item
        wanted = {"press": "condOverUpToOverDown", "release": "condOverDownToOverUp", "rollOver": "condIdleToOverUp",
                  "rollOut": "condOverUpToIddle", "releaseOutside": "condOutDownToIdle"}
        template = next(iter(original.values()))
        for item in list(actions):
            actions.remove(item)
        for event, body in events.items():
            item = copy.deepcopy(template)
            for key in item.attrib:
                if key.startswith("cond") and item.get(key) in ("true", "false"):
                    item.set(key, "false")
            if wanted[event] not in item.attrib:
                raise ValueError("Unknown button condition " + wanted[event])
            item.set(wanted[event], "true")
            actions.append(item)
            self.scripts[f"DefineButton2_{new}/BUTTONCONDACTION on({event}).as"] = f"on({event}){{\n   {body}\n}}\n"
        return new


def page_rows(script, page):
    """Row keys of one page, read from the script itself (used by the preview and by the tests)."""
    lists = re.findall(r'return (\[(?:"\w+",?)+\]);', script.split("function PortPageName")[0])
    return json.loads(lists[page])


def build_panel(movie, preview=None):
    place, rows = movie.place, []
    captions = preview["rows"] if preview else []
    split = -(-len(captions) // 2) if preview else ROWS // 2
    for row in range(ROWS):
        shown = captions[row] if row < len(captions) else None
        kind = shown[0] if shown else 0
        text = shown[1] if shown else ""
        away = -16384
        side = movie.sprite(movie.label(LABEL_RIGHT, -ROW_WIDTH / 2 + 2, -10, ROW_WIDTH / 2 + TOGGLE_X + 70, initial=text))
        middle = movie.sprite(movie.label(LABEL_CENTRE, -ROW_WIDTH / 2, 0, ROW_WIDTH - 2, initial=text))
        plate = movie.sprite([place(PLATE_UP, 1, -1.9 * 1.65, .8 * .5, sx=1.65, sy=.52)])
        hit = movie.hit(ROW_WIDTH, ROW_HEIGHT, press=f"_root.PortPress({row});", release=f"_root.PortRelease({row},true);",
                        releaseOutside=f"_root.PortRelease({row},false);", rollOver=f"_root.PortFocus({row});")
        children = [place(plate, 1, 0 if kind == 3 or not preview else away, 0, "Plate"),
                    place(TOGGLE, 2, TOGGLE_X if kind == 1 or not preview else away, 0, "Toggle"),
                    place(SLIDER, 3, SLIDER_X if kind == 2 or not preview else away, SLIDER_Y, "Slider"),
                    place(side, 4, 0 if kind == 1 or not preview else away, 0, "Side"),
                    place(middle, 5, 0 if kind in (2, 3) or not preview else away,
                          ACTION_LABEL_Y if kind == 3 else SLIDER_LABEL_Y, "Middle"),
                    place(hit, 6, name="Hit")]
        column, line = (0, row) if row < split else (1, row - split)
        x = COLUMNS[column] if not preview or shown else away
        rows.append(place(movie.sprite(children), 20 + row, x, ROW_TOP + line * ROW_PITCH, f"Row{row}"))
    tabs = []
    for tab in range(5):
        name = preview["tabs"][tab] if preview else ""
        up = movie.sprite([place(PLATE_UP, 1, -1.9 * .83, .5, sx=.83, sy=.5)])
        lit = movie.sprite([place(PLATE_OVER, 1, -2.4 * .83, .5, sx=.83, sy=.5)])
        hit = movie.hit(TAB_WIDTH, TAB_HEIGHT, release=f"_root.PortTab({tab});")
        children = [place(up, 1), place(lit, 2, 0 if not preview or tab == preview["page"] else -16384, 0, "Lit"),
                    place(hit, 5, name="Hit")]
        dark, face = movie.label(LABEL_CENTRE, -TAB_WIDTH / 2, -9, TAB_WIDTH - 2, initial=name)
        dark.set("depth", "3")
        face.set("depth", "4")
        children[2:2] = [dark, face]
        tabs.append(place(movie.sprite(children), 10 + tab, 641 + (tab - 2) * TAB_PITCH, TAB_Y, f"Tab{tab}"))
    header = movie.sprite([place(movie.text(TITLE[0], initial=preview["title"] if preview else ""), 1, 463.4, 47.5),
                           place(movie.text(TITLE[1], initial=preview["title"] if preview else ""), 2, 461.4, 46.0)])
    status = movie.sprite(movie.label(LABEL_CENTRE, 0, 0, 860, 44, initial=preview["status"] if preview else "", lines=True))
    return movie.sprite([place(header, 1, name="Header"), place(status, 2, 211, STATUS_Y, "Status"), *tabs, *rows])


def build(source=SOURCE, output=OUTPUT, preview=None):
    source, output = Path(source), Path(output)
    if digest(source) != SOURCE_SHA256:
        raise ValueError(f"{source}: not the pausePC.swf this patch was made for")
    identity = {"source_sha256": SOURCE_SHA256, "script_sha256": digest(SCRIPT), "generator_sha256": digest(__file__),
                "ffdec_sha256": digest(FFDEC)}
    receipt_path = output.with_suffix(".json")
    if not preview and output.is_file() and receipt_path.is_file():
        old = json.loads(receipt_path.read_text(encoding="utf-8"))
        if all(old.get(key) == value for key, value in identity.items()) and old.get("sha256") == digest(output):
            return old
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="native-settings-", dir=output.parent) as temporary:
        stage = Path(temporary)
        ffdec("-swf2xml", source, stage / "source.xml")
        ffdec("-export", "script", stage / "export", source)
        exported = stage / "export/scripts"
        movie = Movie(stage / "source.xml")
        root, tags, place = movie.root, movie.tags, movie.place
        if root.get("frameCount") != "24" or tags[-1].get("type") != "ShowFrameTag":
            raise ValueError("Original frame list changed")

        # Hub: a fifth slot in a copy of the holder, a fifth hit button below the fourth.
        holder, holder_id = movie.clone(HUB_HOLDER, "spriteId")
        slot, slot_id = movie.clone(HUB_SLOT, "spriteId")
        for field in {node.get("characterId") for node in slot.iter("item") if node.get("characterId")}:
            new = movie.text(field, variable="OptionLabel", initial="Настройки порта" if preview else "")
            for node in slot.iter("item"):
                if node.get("characterId") == field:
                    node.set("characterId", new)
        # The game's player leaves a text empty that appears with the second frame, only its dark copy is seen. So the
        # text of the first frame stays, and HUB_COLOUR marks the chosen row as the game's own pages do (textColor).
        steps = slot.find("subTags")
        second = next(i for i, node in enumerate(steps) if node.get("type") == "ShowFrameTag") + 1
        kinds = [node.get("type") for node in list(steps)[second:]]
        if kinds != ["RemoveObject2Tag", "PlaceObject2Tag", "ShowFrameTag"]:
            raise ValueError(f"Original options slot changed: {kinds}")
        for node in list(steps)[second:second + 2]:
            steps.remove(node)
        face = next(node for node in steps if node.get("depth") == "2")
        face.set("placeFlagHasName", "true"), face.set("name", "OptionTextColor")
        # The player multiplies textColor by the text's own colour (FFFFCC here), so that one has to be white.
        for node in movie.added:
            if node.get("characterID") == face.get("characterId"):
                node.find("textColor").attrib.update(red="255", green="255", blue="255")
        movie.added.remove(holder), movie.added.remove(slot)
        movie.added += [slot, holder]        # a character is defined before the sprite that places it
        holder.find("subTags").insert(list(holder.find("subTags")).index(
            next(node for node in holder.find("subTags") if node.get("type") == "ShowFrameTag")),
            place(slot_id, 13, 612.0, 507.2, "Slot4"))
        button, button_id = movie.clone(HUB_BUTTON, "buttonId")
        for event in ("release", "rollOut", "rollOver"):
            original = (exported / f"DefineButton2_{HUB_BUTTON}/BUTTONCONDACTION on({event}).as").read_text(encoding="utf-8")
            if event == "rollOver":
                original = replace_once(original, "_root.SelectSlot(3);", "_root.SelectSlot(4);")
            movie.scripts[f"DefineButton2_{button_id}/BUTTONCONDACTION on({event}).as"] = original

        panel_id = build_panel(movie, preview)
        frame, hub_place, hub_button, first = 1, None, None, None
        for index, tag in enumerate(tags):
            kind = tag.get("type")
            if kind == "ShowFrameTag":
                frame += 1
            elif frame == HUB_FRAME and first is None:
                first = index
            if frame == HUB_FRAME and tag.get("name") == "SlotHolder":
                hub_place = tag
            if frame == HUB_FRAME and tag.get("name") == "Slot_F6_3":
                hub_button = (index, tag)
        if hub_place.get("characterId") != HUB_HOLDER or hub_button[1].get("characterId") != HUB_BUTTON:
            raise ValueError("Original options hub changed")
        hub_place.set("characterId", holder_id)
        fifth = copy.deepcopy(hub_button[1])
        fifth.set("characterId", button_id)
        fifth.set("name", "Slot_F6_4")
        depths = {tag.get("depth") for tag in tags}
        depth = next(str(value) for value in range(327, 467) if str(value) not in depths)
        fifth.set("depth", depth)
        fifth.find("matrix").set("translateY", str(round(518.2 * 20)))
        remove = ET.Element("item", {"type": "RemoveObject2Tag", "depth": depth, "forceWriteAsLong": "false"})
        after = next(i for i in range(hub_button[0], len(tags)) if tags[i].get("type") == "ShowFrameTag")
        tags.insert(after + 1, remove)
        tags.insert(hub_button[0] + 1, fifth)
        for node in reversed(movie.added):
            tags.insert(first, node)

        # Frame 24 keeps only the clips of frame 1, so the new frame just adds its own.
        for depth, character, x, y, sx, sy in BACKDROP:
            tags.append(place(character, depth, x, y, sx=sx, sy=sy))
        tags.append(place(panel_id, PANEL_DEPTH, name="PortPanel"))
        action = copy.deepcopy(next(tag for tag in tags if tag.get("type") == "DoActionTag"))
        tags.append(action)
        tags.append(ET.Element("item", {"type": "ShowFrameTag", "forceWriteAsLong": "false"}))
        root.set("frameCount", str(FRAME))
        movie.tree.write(stage / "widgets.xml", encoding="utf-8", xml_declaration=True)
        ffdec("-xml2swf", stage / "widgets.xml", stage / "widgets.swf")

        common = (exported / "frame_1/DoAction_3.as").read_text(encoding="utf-8")
        head, tail = common.split("function SwitchToPCOptionsScreen()", 1)
        tail = tail.replace("_root.maxSelections = 4;", "_root.maxSelections = 5;", 1)
        common = head + "function SwitchToPCOptionsScreen()" + tail
        chosen = '   _root.SlotHolder["Slot" + _root.selectorPos].gotoAndStop(2);\n}\n'
        common = replace_once(common, chosen, chosen.replace("}\n", (
            f"   if(_root._currentframe == {HUB_FRAME})\n   {{\n      _root.PortHubColor();\n   }}\n}}\n")))
        common = replace_once(common, "_root.bGoToDLC = false;\n", (
            f"function SwitchToPortSettings()\n{{\n   _root.DeleteASave._alpha = 0;\n   _root.SetLastScreen();\n"
            f"   _root.gotoAndStop({FRAME});\n}}\n_root.bGoToDLC = false;\n"))
        movie.scripts["frame_1/DoAction_3.as"] = common
        hub = (exported / f"frame_{HUB_FRAME}/DoAction.as").read_text(encoding="utf-8")
        hub = replace_once(hub, "      _root.SwitchToSubOptionsScreen4();\n   }\n", (
            "      _root.SwitchToSubOptionsScreen4();\n   }\n   else if(_root.selectorPos == 4)\n   {\n"
            "      _root.SwitchToPortSettings();\n   }\n"))
        hub = replace_once(hub, "_root.maxSelections = 4;\n", (
            "_root.maxSelections = 5;\n"
            'function PortSet(Key, Value)\n{\n   if(Key == "language") _root.PortRussian = Value == "rus";\n}\n'
            'fscommand("PortSettings","get=language");\n'
            '_root.SlotHolder.Slot4.OptionLabel = _root.PortRussian ? "Настройки порта" : "Port settings";\n'))
        hub, count = re.subn(r"( *)(_root\.SlotHolder\S*(?: \+ _root\.selectorPos\])?\.gotoAndStop\(2\);\n)", r"\1\2\1_root.PortHubColor();\n", hub)
        if count != 5 or hub.count("gotoAndStop(2)") != count:
            raise ValueError(f"Original options hub changed: {count} highlights")
        movie.scripts[f"frame_{HUB_FRAME}/DoAction.as"] = HUB_COLOUR + hub
        geometry = "".join(f"_root.{name} = {value};\n" for name, value in (
            ("PortColumnLeft", COLUMNS[0]), ("PortColumnRight", COLUMNS[1]), ("PortRowTop", ROW_TOP),
            ("PortRowPitch", ROW_PITCH), ("PortToggleX", TOGGLE_X), ("PortOnLeft", ON_LEFT), ("PortOffLeft", OFF_LEFT),
            ("PortSliderX", SLIDER_X), ("PortKnobLeft", KNOB_LEFT), ("PortKnobTravel", KNOB_TRAVEL),
            ("PortSliderLabelY", SLIDER_LABEL_Y), ("PortActionLabelY", ACTION_LABEL_Y)))
        script = SCRIPT.read_text(encoding="utf-8")
        # This player frees a temporary object before it reads a member of it (opcode 4E at 10D902B0): use a local.
        for number, line in enumerate(script.splitlines(), 1):
            if re.search(r"_root\.Port(?:Choices|Spec|PageKeys|List)\([^()]*\)\s*[.\[]", line):
                raise ValueError(f"{SCRIPT.name}:{number}: member of a temporary list crashes the game's player")
        movie.scripts[f"frame_{FRAME}/DoAction.as"] = replace_once(
            script, "_root.PortValues = new Object();\n", geometry + "_root.PortValues = new Object();\n")
        for name, text in movie.scripts.items():
            target = stage / "patch" / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(text, encoding="utf-8")
        log = ffdec("-importScript", stage / "widgets.swf", stage / "patched.swf", stage / "patch")
        data = (stage / "patched.swf").read_bytes()
        plain = zlib.decompress(data[8:]) if data[:3] == b"CWS" else data[8:]
        for needle in (b"PortSettings", b"SwitchToPortSettings", b"PortRenderRow", "Настройки порта".encode()):
            if needle not in plain:
                raise ValueError(f"ActionScript import failed: {needle!r} is missing\n{log[-1500:]}")
        output.write_bytes(data)
    receipt = {**identity, "sha256": digest(output), "bytes": output.stat().st_size, "frame": FRAME,
               "slider_hit": {"columns": COLUMNS, "width": ROW_WIDTH, "top": ROW_TOP, "pitch": ROW_PITCH, "height": ROW_HEIGHT}}
    if not preview:
        receipt_path.write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
    return receipt


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, default=SOURCE)
    parser.add_argument("--output", type=Path, default=OUTPUT)
    parser.add_argument("--preview", type=Path, help="JSON written by tests/test_native_settings.js: rows, tabs, title, status, page")
    args = parser.parse_args()
    preview = json.loads(args.preview.read_text(encoding="utf-8")) if args.preview else None
    print(json.dumps(build(args.source, args.output, preview), indent=2))


if __name__ == "__main__":
    main()
