"""GNU ld map cross references for post-link firmware checks."""

from __future__ import annotations


def parse_cref_table(map_text: str, symbols: tuple[str, ...]) -> dict[str, list[str]]:
    """Parse GNU ld `--cref` Cross Reference Table entries for the named symbols.

    Returns `{symbol: [defining_file, ref_file_1, ref_file_2, ...]}` for each symbol
    present in the Cross Reference Table. Raises ValueError if the map file has no
    Cross Reference Table.
    """
    lines = map_text.splitlines()
    table_start = -1
    for idx, line in enumerate(lines):
        if line.strip() == "Cross Reference Table":
            table_start = idx + 1
            break
    if table_start < 0:
        raise ValueError("Linker map does not contain a GNU ld 'Cross Reference Table'")

    wanted = set(symbols)
    entries: dict[str, list[str]] = {}
    active_symbol: str | None = None

    for line in lines[table_start:]:
        if not line.strip():
            continue
        if line.startswith("Symbol") and "File" in line:
            continue
        if line[0].isspace():
            if active_symbol is not None:
                entries[active_symbol].append(line.strip())
            continue
        parts = line.split(None, 1)
        if len(parts) != 2:
            active_symbol = None
            continue
        sym, file_ref = parts[0], parts[1].strip()
        if sym in wanted:
            active_symbol = sym
            entries.setdefault(sym, []).append(file_ref)
        else:
            active_symbol = None

    return entries
