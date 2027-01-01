# Changelog

titellus follows the [PVP](https://pvp.haskell.org/). In `0.1.0` the first two numbers together are the major version: one of them grows when a program that uses the library may have to be changed. The third grows when something is added, and a fourth may follow for repairs alone. There is no stable ABI yet, so programs have to be built again for each version.

## Unreleased

- Files of several layers whose colours are multiplied by alpha show the right colours. Where one layer lies on another by that alpha, they were mixed as if nothing had been multiplied, or the file was refused. Files of this library are not concerned.
- `libtitellus-jpeg` refuses a damaged file of 23 MB or more with over 16 million empty commands in its recipe, or in packed notes. It ended the program.

## 0.1.1

- Writing and reading use the vector code on 64-bit ARM as well. On a Raspberry Pi 4 with one thread, pages and photographs are written in about three fifths of the time that the same version needs without it, and read in about half. Small pictures, as the web has them, take about two thirds of the time. Files are the same as those written on x86.
- Drawings open 3 to 6% faster with one thread: the tokens of a file are numbered without a gap, so that the tables of readers take half the memory. Files are as large as before or a few bytes smaller.
- Large diagrams and maps take about a quarter less time to write and read with four threads, and a sixth less with one. Repeats, colours and symbols are handled in whole vectors, and threads that have nothing left to do take over part of the work of others.
- Writing drawings, and pages with drawings, takes about a sixth less memory with one thread and a quarter less with four.
- Partly clear drawings with costly marks are tried in one piece even when their page is just under a byte per mark.
- Letter sheets up to 256 rows high use groups 256 pixels across, so copies can reach farther along the rows.
- Long patch lists can copy runs of steps and blend modes. The writer keeps the shorter of the two lists.
- On Linux, large pages of memory are only asked for while an eighth of all memory is free. Where files that were read before fill it, waiting for them took up to half of the time with several threads.
- Nothing behind the last pixel of a row is read any more. Of an opaque picture with three bytes a pixel, the first byte of the gap between two rows could be, which ends a program whose memory stops there.
- `make install` and `make install-tool` go into `~/.local` when `PREFIX` is not set. It was `/usr/local`.
- Pictures with 8 bits a channel, of up to 16,384 pixels and up to 1,024 a side, are written with a tree of questions that is learned from their own pixels. Files of icons, small logos and thumbnails are about 18% smaller. Icons take a millisecond or less to write, and the largest of these pictures a few. Tiles and patterns that repeat are also written with copies, and the smaller file is kept.
- Colours of a palette that are used about equally often stand next to those that are most like them. Pages of text are up to 5% smaller, and 1% in the mean.
- Pages of text are smaller: terminals and editors by about 5%, long pages by 1.5%, documents, interfaces and web pages by about half a percent. The list that says where letters stand is written more closely, and letters that follow each other are put on the page together, so that readers have fewer pieces to draw.
- An opaque picture of up to 1,048,576 pixels is written in one piece, as a drawing or a photograph, where a sample of its rows says that this takes less than a page. Plots, maps and pictures of products gain most, up to half.
- Photographs of more than a megapixel are about 10% smaller, and so are smaller ones on a page, or on a plain ground: what lies around a pixel now says in which of many codes it is written. They take about 1.7 times the work to write and to read. Films in recordings are written as before.
- Icons and small pictures on a page are written with a tree of questions that is learned from them, where they fill less than an eighth of it. Pages with many of them are up to 7% smaller, and take up to 1.6 times the work to write.
- Pictures of up to 16,384 pixels, and up to 1,024 a side, are written with one thread, however many are asked for, and touch less memory. A program that writes one icon and ends takes a third less time with four threads, and as long as before with one.
- A photograph with a narrow margin is written in one piece. Its file is about 3% smaller and takes a seventh less work to write.
- Files of other writers that hold trees learned from the picture open faster. On processors with AVX2, a frame of several groups that share one tree without the weighted predictor takes about a sixth of the time, and files by libjxl at effort 7 take an eighth to a half less. Maps and photographs by jixel take about two thirds of the time.
- `libtitellus-jpeg` says that a JPEG file is not supported when it has more Huffman tables than a JPEG XL file can name. It ended the program. Large files with a restart behind every few blocks are no longer refused.
- `libtitellus-jpeg` refuses files whose recipe writes the same part of a picture more than once. A few KiB could ask for gigabytes of JPEG.
- `libtitellus-jpeg` limits the work that a file can ask for by its size and by that of its picture. A few KiB could keep it busy for minutes.

## 0.1.0

- Writes 8-bit pictures, with or without alpha and with red or blue first, as lossless JPEG XL with one default setting: from memory or from a source of rows, to memory or to a sink. Pages of any length take little memory, and are written on many threads. Words and letters that repeat are stored once, those of terminals and editors cell by cell; drawings and photographs on a page are found and written each in their own way.
- Keeps memory from one picture to the next for programs that write many, if they ask for it.
- Writes grey pictures and up to 16 bits a channel. A page with few colours takes about as many bytes as with 8 bits.
- Keeps what colours mean: the numbers of ITU-T H.273, as for Display P3, BT.2020, PQ and HLG, an ICC profile to the byte, and whether alpha is multiplied in. Nothing is converted.
- Reads these files and still lossless files of other writers with 1, 2, 4 or 8 to 16 bits a channel, whole or any rectangle, within a memory limit. Files that are broken, cut off or not supported give a status that says so.
- Writes and plays lossless recordings of a screen, in sRGB with 8 bits, as JPEG XL animations. What scrolls, moves or stands elsewhere on the screen is copied, films and fades are kept as differences where that is smaller, and a player goes to any time.
- `titellus`, a command line tool that turns PNG files into JPEG XL files and back, with their depth, grey and colours, and many of them into a recording. It records raw frames from a pipe and plays them into one too, for programs that capture or show a screen.
- `libtitellus-convert`, a small library beside it that gives a JPEG XL file to programs that want PNG, and writes PNG from rows quickly.
- `libtitellus-jpeg`, another one that makes JPEG files about a fifth smaller as JPEG XL and gives the very same JPEG files back.
- `bench/`, which compares writers and readers of lossless pictures and checks files with libjxl, jxl-oxide and jxl-rs.
