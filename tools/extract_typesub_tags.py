#!/usr/bin/env python3
"""Extract the TypeSub editor tag metadata embedded in csriapi.cpp.

The renderer exports csri_typesub_tags_json() so editors can merge this
build's extension tags into their autocompletion without a synchronous
editor release.  The same JSON document is also emitted as a plain file
(vsfiltermod-tags.json) next to the build outputs so editors that prefer
simple file IO over GetProcAddress/dlsym can read it instead.  Both
representations are byte-identical because this script copies the raw
string literal payload verbatim.

Usage:
    extract_typesub_tags.py <path-to-csriapi.cpp> <output.json>

Exits nonzero (failing the build) when the embedded document is missing,
malformed JSON, or structurally invalid -- a broken editor manifest must
never ship silently.
"""

import json
import re
import sys

REQUIRED_TAG_KEYS = ("name", "signature", "help")


def extract_payload(cpp_path):
    with open(cpp_path, "rb") as fh:
        text = fh.read()

    matches = list(re.finditer(rb'R"json\((.*?)\)json"', text, re.DOTALL))
    if not matches:
        raise RuntimeError("%s: no R\"json(...)json\" literal found" % cpp_path)
    # MSVC C2026：单字面量超 ~16K 无法编译，payload 分块成相邻拼接的
    # 多个 raw string（C++ 翻译阶段 6 自动拼接，字节与原单块一致）。
    # 这里要求它们两两之间只隔空白——出现别的东西说明有第二份独立文档，报错。
    for prev, nxt in zip(matches, matches[1:]):
        if text[prev.end():nxt.start()].strip():
            raise RuntimeError("%s: multiple separate R\"json(...)json\" literals found" % cpp_path)
    payload = b"".join(m.group(1) for m in matches)

    # C++ translation phase 1 maps every line terminator inside the raw
    # string to a single newline, so the bytes the compiler embeds are the
    # LF-normalized form regardless of the source file's line endings.
    # Normalize here too, keeping the file byte-identical with the export.
    return payload.replace(b"\r\n", b"\n").replace(b"\r", b"\n")


def validate(payload):
    try:
        doc = json.loads(payload.decode("utf-8"))
    except (UnicodeDecodeError, ValueError) as exc:
        raise RuntimeError("embedded tag metadata is not valid UTF-8 JSON: %s" % exc)

    if doc.get("version") not in (1, 2):
        raise RuntimeError("tag metadata version must be 1 or 2, got %r" % doc.get("version"))
    if not isinstance(doc.get("renderer"), str) or not doc["renderer"]:
        raise RuntimeError("tag metadata requires a non-empty 'renderer' string")
    tags = doc.get("tags")
    if not isinstance(tags, list) or not tags:
        raise RuntimeError("tag metadata requires a non-empty 'tags' array")

    seen = set()
    for index, tag in enumerate(tags):
        if not isinstance(tag, dict):
            raise RuntimeError("tag #%d is not an object" % index)
        for key in REQUIRED_TAG_KEYS:
            if not isinstance(tag.get(key), str) or not tag[key]:
                raise RuntimeError("tag #%d (%r): missing or empty %r" %
                                   (index, tag.get("name"), key))
        if tag["name"] in seen:
            raise RuntimeError("duplicate tag name %r" % tag["name"])
        seen.add(tag["name"])
    if doc["version"] >= 2:
        validate_effects(doc)
    return doc

PARAM_TYPES = ("float", "int", "percent", "angle", "bool", "color",
               "enum", "file", "point", "string", "variadic")


def validate_effects(doc):
    """v2 deep validation: a broken effect manifest must fail the build."""
    cats = doc.get("effect_categories")
    if not isinstance(cats, list) or not cats:
        raise RuntimeError("version 2 requires a non-empty 'effect_categories' array")
    cat_ids = set()
    for index, cat in enumerate(cats):
        if not isinstance(cat, dict) or not cat.get("id") or not cat.get("label"):
            raise RuntimeError("effect category #%d needs non-empty id/label" % index)
        cat_ids.add(cat["id"])

    effects = doc.get("effects")
    if not isinstance(effects, list) or not effects:
        raise RuntimeError("version 2 requires a non-empty 'effects' array")
    seen = set()
    for index, fx in enumerate(effects):
        if not isinstance(fx, dict):
            raise RuntimeError("effect #%d is not an object" % index)
        for key in ("id", "label"):
            if not isinstance(fx.get(key), str) or not fx[key]:
                raise RuntimeError("effect #%d: missing or empty %r" % (index, key))
        if fx["id"] in seen:
            raise RuntimeError("duplicate effect id %r" % fx["id"])
        seen.add(fx["id"])
        if fx.get("category") not in cat_ids:
            raise RuntimeError("effect %r: unknown category %r" %
                               (fx["id"], fx.get("category")))
        params = fx.get("params")
        if not isinstance(params, list):
            raise RuntimeError("effect %r: 'params' must be an array" % fx["id"])
        pseen = set()
        for pindex, p in enumerate(params):
            if not isinstance(p, dict) or not p.get("id"):
                raise RuntimeError("effect %r param #%d: missing id" % (fx["id"], pindex))
            if p["id"] in pseen:
                raise RuntimeError("effect %r: duplicate param id %r" % (fx["id"], p["id"]))
            pseen.add(p["id"])
            ty = p.get("type")
            if ty not in PARAM_TYPES:
                raise RuntimeError("effect %r param %r: unknown type %r" %
                                   (fx["id"], p["id"], ty))
            if ty == "enum" and not p.get("options"):
                raise RuntimeError("effect %r param %r: enum needs options" %
                                   (fx["id"], p["id"]))
            if ty == "variadic" and not isinstance(p.get("item"), dict):
                raise RuntimeError("effect %r param %r: variadic needs item.type" %
                                   (fx["id"], p["id"]))
    return True


def main(argv):
    if len(argv) != 3:
        print("usage: extract_typesub_tags.py <csriapi.cpp> <output.json>",
              file=sys.stderr)
        return 2

    payload = extract_payload(argv[1])
    doc = validate(payload)

    # Write the payload verbatim (binary, no newline translation) so the
    # file stays byte-identical with the string the DLL exports.
    with open(argv[2], "wb") as fh:
        fh.write(payload)

    print("vsfiltermod-tags.json: %d tags, version %d" %
          (len(doc["tags"]), doc["version"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
