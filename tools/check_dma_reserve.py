"""Reject additional DMA pool reservations when IDF already reserves internal RAM."""

from pathlib import Path
import re
import sys

from ld_cref import parse_cref_table


def check_dma_reserve(map_text: str) -> None:
    symbol = "esp_psram_extram_reserve_dma_pool"
    files = parse_cref_table(map_text, (symbol,)).get(symbol, [])
    if len(files) != 2 or not re.search(
        r"(?:^|[/\\])libfreertos\.a\(app_startup\.c\.obj\)$", files[1]
    ):
        raise ValueError(
            f"CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL requires IDF startup to be the only "
            f"caller of {symbol}, found {files[1:]}"
        )


if __name__ == "__main__":
    try:
        check_dma_reserve(Path(sys.argv[1]).read_text(encoding="utf-8", errors="replace"))
    except ValueError as exc:
        sys.exit(str(exc))
