# ROM Analysis Tools

This directory contains standalone Python scripts for disassembling and searching the decompressed ROM directly, rather than relying on live memory dumps during execution. This provides a faster and more accurate way to trace static execution paths and analyze trap tables.

These scripts require `capstone` to be installed (`pip install capstone`).

## Tools

* **`disasm_rom.py`**: Disassembles a specific slice of the ROM.
  * Usage: `python3 disasm_rom.py [ROM_FILE] <START_ADDR> [SIZE]`
  * Example: `python3 disasm_rom.py --rom /tmp/rom901.bin 0x50066050 0x100`

* **`search_rom.py`**: Searches the entire ROM disassembly for a specific string (like an address or mnemonic). Uses `md.skipdata = True` to avoid choking on data blocks.
  * Usage: `python3 search_rom.py [ROM_FILE] <SEARCH_TERM>`
  * Example: `python3 search_rom.py --rom /tmp/rom901.bin "66050"`

* **`map_traps.py`**: A specialized script for finding and mapping A-line trap table entries to specific ROM offsets.

* **`find_writes.py` / `find_clr.py`**: Scripts adapted from `search_rom.py` to trace specific writes/clears to specific low memory addresses (like `$1d2` or `$b9e`).
