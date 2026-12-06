"""Packs the web interface into include/web_bundle.h (kept in flash).

- web/app.html, gzipped (indentation and empty lines removed first; gzip takes care of the rest)
- web/lang/*.json, the UI translations, gzipped byte for byte
- web/favicon.svg, as is
- WEB_ETAG, a hash of all of the above: browsers keep a copy and download again only after it changes

PlatformIO runs it before each ESP32 build; it can also be run by hand:
    python tools/build_web.py
"""
import gzip
import json
import hashlib
import os

try:
    Import("env")  # noqa: F821  (defined when PlatformIO runs this file)
    ROOT = env["PROJECT_DIR"]  # noqa: F821
    BUILD_DIR = env.subst("$BUILD_DIR")  # noqa: F821
except NameError:
    ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    BUILD_DIR = None

WEB = os.path.join(ROOT, "web")
TARGET = os.path.join(ROOT, "include", "web_bundle.h")
LANGUAGES = ["en", "sk"]


def c_array(name, data):
    rows = [",".join(str(b) for b in data[i:i + 24]) for i in range(0, len(data), 24)]
    return (
        "static const uint8_t %s[] PROGMEM = {\n" % name
        + ",\n".join(rows)
        + "\n};\n"
        "static const size_t %s_LEN = sizeof(%s);\n" % (name, name)
    )


def read_bytes(*parts):
    # Line endings normalised to LF, so the bundle (and its ETag) does not depend on how git checked the file out.
    with open(os.path.join(WEB, *parts), "rb") as f:
        return f.read().replace(b"\r\n", b"\n")


def build():
    with open(os.path.join(WEB, "app.html"), encoding="utf-8") as f:
        text = "\n".join(line.strip() for line in f if line.strip())
    html = text.encode("utf-8")
    app = gzip.compress(html, compresslevel=9, mtime=0)
    # The translations must be valid JSON and have the same keys in every language: a mistake fails the build.
    keys = {code: set(json.loads(read_bytes("lang", code + ".json").decode("utf-8"))) for code in LANGUAGES}
    first = keys[LANGUAGES[0]]
    for code in LANGUAGES[1:]:
        if keys[code] != first:
            raise SystemExit("lang/%s.json and lang/%s.json differ in keys: %s" % (LANGUAGES[0], code, sorted(first ^ keys[code])))
    langs = {code: gzip.compress(read_bytes("lang", code + ".json"), compresslevel=9, mtime=0) for code in LANGUAGES}
    favicon = read_bytes("favicon.svg")
    digest = hashlib.sha1(app + b"".join(langs[c] for c in LANGUAGES) + favicon).hexdigest()[:16]
    header = (
        "#pragma once\n\n"
        "// Generated from web/ by tools/build_web.py. Do not edit by hand.\n"
        + c_array("WEB_APP_GZ", app)
        + "".join(c_array("WEB_LANG_%s_GZ" % code.upper(), langs[code]) for code in LANGUAGES)
        + c_array("WEB_FAVICON_SVG", favicon)
        + '#define WEB_ETAG "\\"%s\\""\n' % digest
    )
    old = None
    if os.path.exists(TARGET):
        with open(TARGET, encoding="utf-8") as f:
            old = f.read()
    if old != header:
        with open(TARGET, "w", encoding="utf-8", newline="\n") as f:
            f.write(header)
    print("web bundle: %d bytes of HTML, %d bytes gzipped; translations %s bytes gzipped; ETag %s"
          % (len(html), len(app), "+".join(str(len(langs[c])) for c in LANGUAGES), digest))


def refresh_build_time():
    """Deletes the object of src/ESP32/build_info.cpp, so it is compiled again and holds this build's time."""
    if not BUILD_DIR:
        return
    obj = os.path.join(BUILD_DIR, "src", "ESP32", "build_info.cpp.o")
    if os.path.exists(obj):
        os.remove(obj)


build()
refresh_build_time()
