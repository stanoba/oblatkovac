"""Packs web/app.html into include/web_bundle.h (gzip, kept in flash).

PlatformIO runs it before each ESP32 build; it can also be run by hand:
    python tools/build_web.py
"""
import gzip
import os

try:
    Import("env")  # noqa: F821  (defined when PlatformIO runs this file)
    ROOT = env["PROJECT_DIR"]  # noqa: F821
except NameError:
    ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

SOURCE = os.path.join(ROOT, "web", "app.html")
TARGET = os.path.join(ROOT, "include", "web_bundle.h")


def build():
    with open(SOURCE, encoding="utf-8") as f:
        # Only indentation and empty lines are removed; gzip takes care of the rest.
        text = "\n".join(line.strip() for line in f if line.strip())
    data = gzip.compress(text.encode("utf-8"), compresslevel=9, mtime=0)
    rows = [",".join(str(b) for b in data[i:i + 24]) for i in range(0, len(data), 24)]
    header = (
        "#pragma once\n\n"
        "// Generated from web/app.html by tools/build_web.py. Do not edit by hand.\n"
        "static const uint8_t WEB_APP_GZ[] PROGMEM = {\n"
        + ",\n".join(rows)
        + "\n};\n"
        "static const size_t WEB_APP_GZ_LEN = sizeof(WEB_APP_GZ);\n"
    )
    old = None
    if os.path.exists(TARGET):
        with open(TARGET, encoding="utf-8") as f:
            old = f.read()
    if old != header:
        with open(TARGET, "w", encoding="utf-8", newline="\n") as f:
            f.write(header)
    print("web bundle: %d bytes of HTML, %d bytes gzipped" % (len(text.encode("utf-8")), len(data)))


build()
