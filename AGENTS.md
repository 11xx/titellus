# titellus

Public-domain C11 library that writes and reads lossless JPEG XL, with no dependencies beyond libc and threads. `convert/` is a second library that hands such files to other programs, and `jpeg/` a third that turns JPEG files into JPEG XL and back. titellus itself knows nothing of them.

## Rules that are easy to miss

- Files follow the JPEG XL standard. That a reader opens a file is not enough: check djxl, jxl-oxide and jxl-rs, with exact pixels.
- libjxl refuses files with more than 65,536 sections.
- Copy no code from other codecs. Rivals are fetched for benchmarks and never stored here.
- Test pictures are drawn or come from public, freely licensed sources. Never capture a real person's screen, and keep user paths out of tests and logs.
- Benchmarks time every writer and reader in memory and give wall time, processor time, the number of threads and the load of the machine.
