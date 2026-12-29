# Changelog

titellus follows the [PVP](https://pvp.haskell.org/) (`MAJOR.MINOR.PATCH`). It promises no stable ABI yet.

## 0.1.0

- Writes 8-bit pictures, with or without alpha and with red or blue first, as lossless JPEG XL with one default setting: from memory or from a source of rows, to memory or to a sink. Words and letters that repeat are stored once, those of terminals and editors cell by cell; drawings and photographs on a page are found and written each in their own way.
- Reads these files and still lossless files of other writers with 1, 2, 4 or 8 bits a channel, whole or any rectangle, within a memory limit. Files that are broken, cut off or not supported give a status that says so.
- `titellus`, a command line tool that turns PNG files into JPEG XL files and back.
- `libtitellus-convert`, a small library beside it that gives a JPEG XL file to programs that want PNG, and writes PNG from rows quickly.
- `bench/`, which compares writers and readers of lossless pictures and checks files with libjxl, jxl-oxide and jxl-rs.
