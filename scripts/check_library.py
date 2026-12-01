#!/usr/bin/env python3
"""Checks one built STEP reader library before it is published.

    python3 scripts/check_library.py <linux|macos|windows> <library file> <expected OCCT version>

1. Neutral paths: the file holds no `/home/`, `/Users/` or `:\\Users\\`. Compilers record the paths they are handed,
   and a host such as Polygon refuses a shipped file that names a personal directory.
2. Exports: exactly the five calls of include/polygon_step_reader.h, so no OCCT symbol leaks out of the library.
3. Dependencies: no OCCT shared library (a name starting `libTK` or `TK`) among the files it loads.
4. Loading: the library loads, reports the layout version and the OCCT version, and turns bytes that are not a
   STEP file into an error, not a crash, through both the check and the table read; the table it fills is freed.

Exit status 0 when every check holds, 1 otherwise. Every check is in Python or in the platform's own tools, so the
same script runs on the three CI runners.
"""

import ctypes
import re
import struct
import subprocess
import sys

PERSONAL_PATH_MARKERS = [b"/home/", b"/Users/", b":\\Users\\"]
EXPORTS = {
    "polygon_step_reader_layout_version", "polygon_step_reader_occt_version", "polygon_step_reader_check",
    "polygon_step_reader_table_read", "polygon_step_reader_table_free",
}
LAYOUT_VERSION = 3
MESSAGE_BYTES = 256
UNIT_NAME_BYTES = 64
VERSION_BYTES = 32
ERROR_READ = 2


class Check(ctypes.Structure):
    _fields_ = [
        ("error", ctypes.c_int32), ("valid", ctypes.c_int32),
        ("solids", ctypes.c_int64), ("shells", ctypes.c_int64), ("faces", ctypes.c_int64),
        ("edges", ctypes.c_int64), ("vertices", ctypes.c_int64),
        ("volume", ctypes.c_double), ("area", ctypes.c_double), ("lengthUnitInMillimetres", ctypes.c_double),
        ("maxTolerance", ctypes.c_double),
        ("message", ctypes.c_char * MESSAGE_BYTES),
    ]


class TableHeader(ctypes.Structure):
    _fields_ = [
        ("layoutVersion", ctypes.c_uint32), ("padding", ctypes.c_int32),
        ("lengthUnitInMillimetres", ctypes.c_double),
        ("looseEdges", ctypes.c_int64), ("looseVertices", ctypes.c_int64),
        ("lengthUnitName", ctypes.c_char * UNIT_NAME_BYTES),
        ("occtVersion", ctypes.c_char * VERSION_BYTES),
    ]


# The table's arrays are read here only as pointers and counts: the check needs the error and that the free empties it.
class Table(ctypes.Structure):
    _fields_ = [("error", ctypes.c_int32), ("padding", ctypes.c_int32), ("header", TableHeader),
                ("message", ctypes.c_char * MESSAGE_BYTES)] + [
        field for name in ("bodies", "shells", "faces", "loops", "edgeUses", "edges", "vertices", "surfaces", "curves")
        for field in ((name + "Count", ctypes.c_int64), (name, ctypes.c_void_p))
    ]


def personal_paths(content):
    found = []
    for marker in PERSONAL_PATH_MARKERS:
        start = 0
        while True:
            index = content.find(marker, start)
            if index < 0:
                break
            low = index
            while low > 0 and 32 <= content[low - 1] < 127 and index - low < 40:
                low -= 1
            high = index
            while high < len(content) and 32 <= content[high] < 127 and high - low < 160:
                high += 1
            found.append(content[low:high].decode("ascii", "replace"))
            start = index + len(marker)
    return found


def pe_sections(content):
    header = struct.unpack_from("<I", content, 0x3C)[0]
    sections_count = struct.unpack_from("<H", content, header + 6)[0]
    optional_size = struct.unpack_from("<H", content, header + 20)[0]
    optional = header + 24
    magic = struct.unpack_from("<H", content, optional)[0]
    directories = optional + (112 if magic == 0x20B else 96)
    table = optional + optional_size
    sections = []
    for number in range(sections_count):
        entry = table + 40 * number
        virtual_size, virtual_address, raw_size, raw_pointer = struct.unpack_from("<IIII", content, entry + 8)
        sections.append((virtual_address, max(virtual_size, raw_size), raw_pointer))
    return directories, sections


def pe_offset(sections, address):
    for virtual_address, size, raw_pointer in sections:
        if virtual_address <= address < virtual_address + size:
            return address - virtual_address + raw_pointer
    raise ValueError(f"address {address:#x} is in no section")


def pe_string(content, offset):
    return content[offset:content.index(b"\0", offset)].decode("ascii", "replace")


def pe_exports(content):
    directories, sections = pe_sections(content)
    address, size = struct.unpack_from("<II", content, directories)
    if size == 0:
        return set()
    table = pe_offset(sections, address)
    names_count, = struct.unpack_from("<I", content, table + 24)
    names_address, = struct.unpack_from("<I", content, table + 32)
    names = pe_offset(sections, names_address)
    return {pe_string(content, pe_offset(sections, struct.unpack_from("<I", content, names + 4 * n)[0])) for n in range(names_count)}


def pe_imports(content):
    directories, sections = pe_sections(content)
    address, size = struct.unpack_from("<II", content, directories + 8)
    imports = []
    if size == 0:
        return imports
    entry = pe_offset(sections, address)
    while True:
        name_address = struct.unpack_from("<I", content, entry + 12)[0]
        if name_address == 0:
            break
        imports.append(pe_string(content, pe_offset(sections, name_address)))
        entry += 20
    return imports


def exports_and_dependencies(platform, path, content):
    if platform == "linux":
        symbols = subprocess.run(["nm", "-D", "--defined-only", path], check=True, capture_output=True, text=True).stdout
        exports = {line.split()[-1] for line in symbols.splitlines() if line.strip()}
        dynamic = subprocess.run(["readelf", "-d", path], check=True, capture_output=True, text=True).stdout
        dependencies = re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", dynamic)
    elif platform == "macos":
        symbols = subprocess.run(["nm", "-gU", path], check=True, capture_output=True, text=True).stdout
        exports = {line.split()[-1].lstrip("_") for line in symbols.splitlines() if line.strip()}
        loads = subprocess.run(["otool", "-L", path], check=True, capture_output=True, text=True).stdout
        # otool -L lists a dylib's own install name among what it loads: that line is the library itself.
        own = subprocess.run(["otool", "-D", path], check=True, capture_output=True, text=True).stdout.splitlines()[1:]
        dependencies = [line.strip().split(" ")[0] for line in loads.splitlines()[1:] if line.strip()]
        dependencies = [name for name in dependencies if name not in [o.strip() for o in own]]
    else:
        exports = pe_exports(content)
        dependencies = pe_imports(content)
    return exports, dependencies


def library_load_check(path, occt_version):
    library = ctypes.CDLL(path)
    library.polygon_step_reader_layout_version.restype = ctypes.c_uint32
    library.polygon_step_reader_occt_version.restype = ctypes.c_char_p
    library.polygon_step_reader_check.restype = ctypes.c_int32
    library.polygon_step_reader_check.argtypes = [ctypes.c_char_p, ctypes.c_uint64, ctypes.POINTER(Check)]
    failures = []
    layout = library.polygon_step_reader_layout_version()
    version = library.polygon_step_reader_occt_version().decode()
    print(f"  layout version {layout}, OCCT {version}")
    if layout != LAYOUT_VERSION:
        failures.append(f"layout version {layout}, expected {LAYOUT_VERSION}")
    if not version.startswith(occt_version):
        failures.append(f"OCCT version {version}, expected {occt_version}")
    result = Check()
    garbage = b"this is not a STEP file\n"
    error = library.polygon_step_reader_check(garbage, len(garbage), ctypes.byref(result))
    print(f"  bytes that are not STEP: error {error}, \"{result.message.decode()}\"")
    if error != ERROR_READ:
        failures.append(f"bytes that are not STEP gave error {error}, expected {ERROR_READ}")

    library.polygon_step_reader_table_read.restype = ctypes.c_int32
    library.polygon_step_reader_table_read.argtypes = [ctypes.c_char_p, ctypes.c_uint64, ctypes.c_void_p, ctypes.POINTER(Table)]
    library.polygon_step_reader_table_free.restype = None
    library.polygon_step_reader_table_free.argtypes = [ctypes.POINTER(Table)]
    table = Table()
    error = library.polygon_step_reader_table_read(garbage, len(garbage), None, ctypes.byref(table))
    print(f"  table read of bytes that are not STEP: error {error}, layout {table.header.layoutVersion}, OCCT {table.header.occtVersion.decode()}")
    if error != ERROR_READ:
        failures.append(f"the table read of bytes that are not STEP gave error {error}, expected {ERROR_READ}")
    if table.header.layoutVersion != LAYOUT_VERSION:
        failures.append(f"the table's header has layout version {table.header.layoutVersion}, expected {LAYOUT_VERSION}")
    library.polygon_step_reader_table_free(ctypes.byref(table))
    if table.bodiesCount != 0 or table.bodies is not None:
        failures.append("the table free left the bodies")
    return failures


def main(argv):
    if len(argv) != 3 or argv[0] not in ("linux", "macos", "windows"):
        print(__doc__)
        return 2
    platform, path, occt_version = argv
    content = open(path, "rb").read()
    failures = []
    print(f"check_library: {path}, {len(content)} bytes")

    leaks = personal_paths(content)
    for leak in leaks:
        failures.append(f"personal path: \"{leak}\"")
    print(f"  personal paths: {len(leaks)}")

    exports, dependencies = exports_and_dependencies(platform, path, content)
    print(f"  exports: {', '.join(sorted(exports))}")
    if exports != EXPORTS:
        failures.append(f"exports differ from the header's calls: extra {sorted(exports - EXPORTS)}, missing {sorted(EXPORTS - exports)}")
    print(f"  dependencies: {', '.join(dependencies)}")
    for dependency in dependencies:
        name = dependency.replace("\\", "/").split("/")[-1]
        if name.startswith("libTK") or re.match(r"TK[A-Za-z0-9]+\.dll$", name):
            failures.append(f"loads an OCCT shared library: {dependency}")

    failures.extend(library_load_check(path, occt_version))

    for failure in failures:
        print(f"check_library: FAILED: {failure}")
    if failures:
        return 1
    print("check_library: every check holds")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
