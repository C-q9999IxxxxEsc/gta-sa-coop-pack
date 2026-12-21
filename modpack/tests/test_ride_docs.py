"""Keep the driver's code, shipped INI and documentation in agreement."""
import configparser
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MOD = ROOT / "modpack/mods/ask-for-ride"
SECTIONS = {"GENERAL": "General", "PLANNER": "Planner", "KEYS": "Keys"}
KEY_CODES = {"HOST": 0, "F6": 0x75, "I": ord("I")}


def value(text):
    text = text.strip().rstrip("f")
    if text in KEY_CODES:
        return KEY_CODES[text]
    named = {"true": 1, "false": 0, "kUseHostKey": 0, "'I'": ord("I")}
    return float(named[text] if text in named else int(text, 0) if re.fullmatch(r"-?\w+", text) else text)


def code_defaults():
    """Map each INI key the parser reads to its section and the default in the headers."""
    fields = {}
    for name in ("config.h", "planner_settings.h"):
        text = (MOD / name).read_text(encoding="utf-8")
        fields.update(re.findall(r"^\s+(?:bool|int|float|uint32_t) (\w+) = ([^;]+);", text, re.M))
    result, section = {}, None
    source = (MOD / "config.cpp").read_text(encoding="utf-8")
    for match in re.finditer(r'section == "([A-Z]+)"\)|key == "([A-Z0-9]+)"\)[^=]*?cfg\.(?:planner\.)?(\w+) =', source):
        if match[1]:
            section = SECTIONS[match[1]]
        else:
            result[match[2]] = section, value(fields[match[3]])
    assert len(result) == source.count('key == "')
    return result


class RideDocsTests(unittest.TestCase):
    def test_settings_agree(self):
        code = code_defaults()
        ini = configparser.ConfigParser()
        ini.optionxform = str
        ini.read(MOD / "AskForRide.ini", encoding="utf-8")
        shipped = {key.upper(): (section, value(text)) for section in ini.sections() for key, text in ini[section].items()}
        self.assertEqual(shipped, code)

        doc = (ROOT / "docs/ask-for-ride.md").read_text(encoding="utf-8")
        doc = doc.split("## Settings\n")[1].split("\n## ")[0]
        documented, section = {}, None
        for line in doc.splitlines():
            if heading := re.match(r"\| \*\*(\w+)\*\* \|", line):
                section = heading[1]
            elif row := re.match(r"\| `(\w+)` \| `([^`]+)` \|", line):
                documented[row[1].upper()] = section, value(row[2])
        self.assertEqual(documented, code)

    def test_doc_links_exist(self):
        docs = [*ROOT.glob("*.md"), *(ROOT / "docs").glob("*.md"), *(ROOT / "modpack").glob("*.md")]
        missing = []
        for path in docs:
            text = re.sub(r"```.*?```", "", path.read_text(encoding="utf-8"), flags=re.S)
            for link in re.findall(r"\]\(([^)#\s]+)", text):
                if "://" not in link and not link.startswith("mailto:") and not (path.parent / link).exists():
                    missing.append(f"{path.name}: {link}")
        self.assertEqual(missing, [])


if __name__ == "__main__":
    unittest.main()
