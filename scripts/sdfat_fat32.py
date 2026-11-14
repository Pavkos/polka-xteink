"""Compile SdFat's FAT32 accessors with the reserved high four bits preserved."""

from pathlib import Path

Import("env")


def fat32_entry_access(build_env, node):
    source = Path(node.srcnode().get_abspath())
    if source.parts[-4:] != ("SdFat", "src", "FatLib", "FatPartition.cpp"):
        return node

    # SdFat 2.3.1 treats a chain link such as 0x40029ef9 as end-of-file.
    # FAT32 defines its cluster number in the low 28 bits only.
    src = source.read_text()
    replacements = (
        ("next = getLe32(pc + offset);", "next = getLe32(pc + offset) & 0x0FFFFFFFU;"),
        ("setLe32(pc + offset, value);",
         "setLe32(pc + offset, (getLe32(pc + offset) & 0xF0000000U) | (value & 0x0FFFFFFFU));"),
        ("if (p32[i] == 0)", "if ((p32[i] & 0x0FFFFFFFU) == 0)"),
    )
    for original, corrected in replacements:
        if src.count(original) != 1:
            raise RuntimeError("Check the FAT32 fix against this SdFat version")
        src = src.replace(original, corrected)

    generated = Path(build_env.subst("$BUILD_DIR")) / "sdfat-fat32" / source.name
    generated.parent.mkdir(parents=True, exist_ok=True)
    if not generated.is_file() or generated.read_text() != src:
        generated.write_text(src)
    return build_env.Object(target=node.get_abspath() + ".o", source=str(generated),
                            CPPPATH=[str(source.parent)] + list(build_env.get("CPPPATH", [])))


env.AddBuildMiddleware(fat32_entry_access)
