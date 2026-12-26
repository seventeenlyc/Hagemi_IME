"""Validate the two static candidate palettes, not actual Weasel rendering."""
from pathlib import Path
import yaml

patch = yaml.safe_load(Path("weasel_config/weasel.custom.yaml").read_text(encoding="utf-8"))["patch"]
assert patch["style/layout/type"] == "horizontal"
light = patch["style/color_scheme"]
dark = patch["style/color_scheme_dark"]
assert light != dark
def lum(v):
    rgb = [(v >> (8 * i) & 255) / 255 for i in range(3)]
    linear = [x / 12.92 if x <= 0.04045 else ((x + 0.055) / 1.055) ** 2.4 for x in rgb]
    return sum(x * w for x, w in zip(linear, (0.2126, 0.7152, 0.0722)))
def contrast(a, b):
    a, b = sorted((lum(a), lum(b)), reverse=True)
    return (a + .05) / (b + .05)
palettes = []
for name in [light, dark]:
    p = patch["preset_color_schemes/" + name]
    palettes.append(p)
    assert p["color_format"] == "abgr"
    for key, val in p.items():
        if key.endswith("_color"):
            assert type(val) is int and 0 <= val <= 0xffffff, key
    for fg, bg in [
        ("text_color","back_color"), ("candidate_text_color","back_color"),
        ("comment_text_color","back_color"), ("label_color","back_color"),
        ("hilited_text_color","hilited_back_color"),
        ("hilited_candidate_text_color","hilited_candidate_back_color"),
        ("hilited_comment_text_color","hilited_candidate_back_color"),
        ("hilited_label_color","hilited_candidate_back_color")
    ]:
        assert contrast(p[fg],p[bg]) >= 4.5, (name, fg, bg, contrast(p[fg],p[bg]))
assert palettes[0]["back_color"] != palettes[1]["back_color"]
print("Both theme palettes: YAML, type, BGR and contrast static checks passed.")
