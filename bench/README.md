# Bench

Programs that check and time lossless picture writers and readers, titellus among them. Built programs, the source of the other codecs and results live in `$XDG_CACHE_HOME/titellus` (`~/.cache/titellus` without that variable), never in the repository.

    make -C bench readers    three programs that check JPEG XL files
    make -C bench rivals     fetch and build the other codecs
    make -C bench bench      build the bench
    make -C bench check-readers    give the three programs files that they must accept or refuse
    make -C bench check-bench      let a library misbehave and see whether the bench notices

Needed: gcc, clang, cargo, cmake, ninja, curl, and the development files of libjxl, libwebp, libpng, liblz4, libzstd and OpenJPH. The rotulus writers are built from a clone of that repository, whose place is given with `ROTULUS=path`. The entries of titellus are there when `TITELLUS_SRC`, which is this repository unless given, holds the sources of the library. No path may hold a space.

## Raw pictures

Every program takes raw pictures: the four bytes `TPIC`, then width, height and channels as little-endian 32-bit integers, then the rows from top to bottom with 8 bits for each sample and no padding. Channels are 3 (RGB) or 4 (RGBA). The name of a picture may not begin with `#`, which marks the comments among the results. `draw`, built from `draw.c` by naming its path in the cache as the target of make, draws a few.

## Checking JPEG XL files

`make readers` puts three programs into `$XDG_CACHE_HOME/titellus/bin` and writes their paths into the file `READY` beside them.

| program | decoder | version |
|---|---|---|
| `read_libjxl` | libjxl, the reference decoder, through its C API | the system library, 0.13 |
| `read_jxl_oxide` | jxl-oxide | 0.12.6 |
| `read_jxl_rs` | jxl-rs, the decoder of Chrome and Firefox | 0.8.0 |

All take the same arguments:

    read_libjxl [-n runs] [-t threads] [-l list] [file.jxl picture.raw]...

A list file holds one pair on each line, with a tab between the two paths. Each pair prints one line: `OK`, the file and the shortest time of all runs, or `FAIL`, the file and the reason, which is the first wrong pixel or the error of the decoder. The program ends with 0 when every file was right, with 1 when one was not and with 2 for wrong arguments.

Samples are asked for as 8-bit integers in the colour space of the file, so nothing is converted. Grey counts as three equal samples and a missing alpha as 255. The time covers decoding from memory to memory, with the start of the threads and the memory for the pixels. Comparing the pixels happens outside the clock. For files with alpha, `read_libjxl` also looks at the description of that channel within it, which takes no time that shows.

These files fail even when their pixels look right:

- Colours or an alpha with another depth than 8 bits in the header, even when all values would fit. jxl-rs does not tell the depth of the alpha, so both readers in Rust take this from the header as jxl-oxide reads it.
- Channels besides colour and alpha, and colours that are multiplied by the alpha.
- Several pictures, or an animation cut after its first picture.
- Boxes that do not fill the file to its last byte, or that do not hold one codestream, whole and in order. All three programs share this check, in `boxes.c`.

Bytes behind a codestream without boxes are not looked for.

`make check-readers` makes such files and others that are right, and ends with an error when a program takes one for the other.

## Running the bench

    bench -o results.tsv pictures/*.raw
    bench --only 'libjxl-e1,webp-*@1' --rounds 15 picture.raw
    bench --library new=./libnew.so --library old=./libold.so --only 'libjxl-e1' picture.raw
    python3 bench/summary.py results.tsv --codec titellus@8 --svg graph.svg

`bench --names` prints the entries: a name with its level, the number of threads after `@`, and the version. `bench --help` prints the options. The class of a picture is the part of its file name before the first dash or dot, or what a list file says after a tab. Such a list comes out of a manifest whose first two columns are file and class:

    awk -F'\t' -v dir=pictures/tune 'NR > 1 { sub(/\.[^.]*$/, "", $1); print dir "/" $1 ".tpic\t" $2 }' \
        pictures/tune/manifest.tsv > list.txt

The results are tab-separated lines, one for each picture and entry: the threads that writing and reading were allowed, the library that read the file when the codec has no reader of its own, the size of the file, then wall time and processor time of writing and of reading, each as median, lower quartile and upper quartile in milliseconds. The bench ends with 0 when every entry was right, did not support the picture or was too slow, with 1 when one failed or the results could not be saved, and with 2 for wrong arguments.

`summary.py` prints for each class and for all pictures a table, and the entries that no other one matches in time and size at once. With `--codec` it also lists every other entry that this one does not beat in both, for the totals and as a count of pictures, and with `--pictures` for each picture. To beat is to be smaller and faster: a tie is none. Times relative to another entry use only pictures that both could write, and the summary says how many those are. It claims a win over all others only when every one of them has a result for every picture. `--leave-out 'long/*'` drops pictures. A file from a bench that stopped early or could not load a picture is refused unless `--partial` is given.

A picture is known by its class and name, and must have the same pixels in all files given. Two versions of a codec do not mix: `--replace` keeps the one that comes last.

## Reading the numbers

- Totals follow the largest pictures. One very long page can weigh more than all windows together, so look at the classes too.
- An entry marked `partly` lacks some pictures, and its total and its share of the raw size are those of the others. Compare it with `--codec`, which takes only pictures that both wrote.
- The number after `@` is what the entry was asked to use. The columns `write_threads` and `read_threads` say what each side was allowed, and are 1 where the codec has only one. The thread that makes the call is one of them when it works too, and not when it only waits for the others. A codec may use fewer: libwebp starts its second thread only at the densest level, and rotulus and others follow the size of the picture.
- Under load the times of entries with several threads suffer most, and medians move. The quartiles beside them and the load in each line say how far to trust a difference. File sizes do not depend on load.
- `kept` results come from another moment than the lines around them.

## What is measured

- Everything stays in memory. The clock covers the call that turns RGB or RGBA pixels into a file in memory, or back, with all memory the codec takes for it. A codec that wants another layout, planes of 32-bit samples for example, makes it inside the call.
- Each turn is one write and one read in a new process, forked from the bench. So a call stands for one complete call in a program that has just started: what a codec would keep for the next call, such as threads or tables, has to be made again and counts. Between the two calls the threads of OpenMP are ended and free memory goes back to the system. Only loading the library is not counted. What a codec has found out once about the processor while writing, as fpng does, it still knows when it reads.
- Wall time is the monotonic clock. Processor time is that of all threads of the process.
- What is read is compared with the picture pixel by pixel after every turn, outside the clock.
- One turn of every entry comes first and does not count. Then the entries take turns for 9 rounds, or 3 for those that take over a second. Each round starts at another entry and every second one goes backwards.
- Entries marked slow run once, with no turn before it. Their results are kept in `kept.tsv` in the cache, for the same version, adapter, reader, number of threads, memory limit and picture, and count for time limits that they keep. They carry a 1 in the column `kept` and the load of their own time when they come from there, or `nan` when nobody noted it. A single run at another time is rough.
- A write and a read together may take 30 seconds, then the process is ended and the entry says `too-slow`. Loading a library and comparing the pixels have two minutes each and say `stuck-loading` and `stuck-checking`.
- An entry may hold 8 GB of memory. One that needs more fails or crashes, and the machine goes on.
- Each process has an empty directory in `/dev/shm`, which is also its home and the place for its temporary files. It is removed after every turn, and when the bench itself is killed.
- A lock file, `bench.lock` in the cache, keeps two benches from running at once. A script can hold it around several with `flock`, since a bench goes on under a lock that it inherits. Other work on the machine is not kept away: the load average of the last minute is printed at the start and at the end, and every line carries the median of those at the end of its turns.

Codecs that only write files (rotulus and l1c) write them there, and the cost counts.

## Results

The pictures are 50 that the tuning never saw: screens, documents, web pages, long pages, maps, diagrams and photographs. The machine is a quiet Intel Core i7-6700 from 2015 with four cores, eight threads and AVX2, and the compiler GCC 16. Everything stays in memory, and the fast programs took 15 rounds.

The table gives geometric means over the pictures: of the size in kB, and of the median time in milliseconds to save a picture, to open it, and for both together.

| Program | Size | Save | Open | Both |
|---|---|---|---|---|
| **titellus**, one thread | 190 | 18.6 | 11.3 | 30.4 |
| **titellus**, four threads | 190 | 9.4 | 7.0 | 16.6 |
| **titellus**, eight threads | 190 | 9.5 | 7.2 | 16.8 |
| jixel, extra slow, eight threads | 191 | 6991 | 117 | 7139 |
| jixel, slow, eight threads | 191 | 5266 | 120 | 5435 |
| libwebp, level 6 | 254 | 349 | 16.3 | 367 |
| libjxl, effort 7, four threads | 426 | 436 | 94 | 531 |
| zpng | 461 | 22.1 | 14.9 | 37.2 |
| libpng, level 6, zlib-ng | 611 | 91.0 | 17.2 | 109 |
| fast-lossless, one thread | 630 | 9.6 | 50.8 | 60.6 |
| fast-lossless, eight threads | 630 | 4.6 | 23.0 | 27.7 |
| libjxl, effort 1, eight threads | 630 | 6.3 | 22.8 | 29.3 |
| qoir | 679 | 12.8 | 10.0 | 23.0 |
| tcom | 730 | 4.7 | 7.4 | 12.4 |
| fpnge, level 1 | 1193 | 3.2 | 12.0 | 15.2 |

Every program saves and opens in a new process, as "What is measured" says. jixel and libjxl at effort 7 were timed once for each picture, jixel without the limit of 30 seconds, libwebp twice, zpng and libpng three times. libjxl at effort 7 takes longer with eight threads than with four on this processor, 788 ms. libwebp cannot write two of the long pages, so its line is for the other 48, on which titellus takes 191 kB and 14.7 ms.

Of the JPEG XL writers, titellus takes the least time for both on 46 of the 50. On the other four, a document, two interfaces and a web page, fast-lossless is faster. That happens more often with small pictures: of 52 others from web pages, 21 kB in the mean, fast-lossless is faster on 19. Over all 52 titellus takes 5.0 ms against 6.8, and its files are 37% smaller. Two formats that are not JPEG XL, tcom and the PNG files of fpnge, take less time over all, and four and six times the space.

In the mean the files of titellus take 190.3 kB, those of jixel 190.6 at its slowest setting and 191.4 at the one before. Single pictures differ more. Text gains the most with titellus: on code in editors and terminals the files of jixel (slow) are 32% larger, on documents 26%, on long pages 18%, and those of the faster programs, zpng and libpng are 5 to 17 times as large. On photographs and web pages jixel's files are 10% smaller, on maps and diagrams 15%. libjxl at effort 7 makes photographs 5% and maps 3% smaller.

On seven of these pictures that are photographs, titellus takes 16.9 ms for both on eight threads, less than all others here. fast-lossless takes 29.0 ms and its files are 18% larger, libpng takes 207 ms and its files are 41% larger.

Four of the 50 pictures are long pages. Sizes in kB, and the time to save and open in milliseconds, for fast-lossless with the better of four and eight threads:

| Page | **titellus**, eight threads | jixel, slow | fast-lossless | libpng, level 6 |
|---|---|---|---|---|
| text, 1200 x 18,825 | 177, 43 | 262, 12,951 | 2655, 94 | 2332, 464 |
| photographs, 1600 x 12,191 | 7217, 91 | 6786, 67,320 | 9625, 118 | 11,288, 798 |
| text with pictures, 1440 x 16,000 | 1631, 63 | 1408, 33,158 | 4618, 109 | 3732, 636 |
| text, 1920 x 20,958 | 174, 52 | 279, 40,216 | 1995, 151 | 2314, 789 |

On a Raspberry Pi 4 with one thread, and one process for all rounds, 25 pages, drawings and photographs take 158 ms to save and open against 246 ms with fast-lossless, at a quarter of the size. 37 small pictures from web pages take 34 ms against 15, at three fifths of the size. The tuning did see these pictures. The files are the same as those written on x86.

Recordings of real programs on a display of 1920 by 1080 pixels, five seconds each at 60 frames a second, in kB. The two on the left are exact; the other two lose detail, and keep colours at half the resolution (quality is the option `-crf`):

| On the screen | **titellus** | x264, lossless | x264, quality 23 | SVT-AV1, quality 30 |
|---|---|---|---|---|
| a build in a terminal | 119 | 4686 | 933 | 663 |
| an editor | 71 | 634 | 179 | 332 |
| a browser that scrolls | 617 | 3308 | 750 | 1262 |
| windows that move | 331 | 1452 | 278 | 381 |
| a film, over most of it | 126,191 | 121,829 | 550 | 1050 |

So what programs draw is often smaller without loss than with it, and a frame is written in a few milliseconds. A film is for video codecs: they find motion, which titellus does not look for, and throw most of the picture away.

## Rivals

`rivals.txt` lists the versions, addresses and checksums of what `fetch.sh` downloads. Crates are pinned by `rivals/rust/Cargo.lock`. "System" is the library installed on the machine, and its version is in the results, in the column `reader` for the codecs that borrow it to read. The version of titellus is its commit and a hash of its sources, so two states of a changed tree are not taken for one. Options of the compiler are what the authors advise, or `-O3`.

| entries | what it is | version |
|---|---|---|
| `libjxl-e1` to `e10`, `-e5-fd4` | the reference JPEG XL encoder, by effort, and effort 5 with decoding speed 4, the fastest to decode | system |
| `fast-lossless`, `-0`, `-127` | the stand-alone fast encoder inside libjxl, built with Clang: its default effort 2, and both ends of its scale | 0.13.0 |
| `zune-jpegxl`, `-0`, `-127` | JPEG XL in Rust, a port of the fast encoder: its default effort 4, and both ends of its scale | 0.5.5 |
| `jixel-fast`, `-ultrafast`, `-s0` to `-s2`, `-slow`, `-extraslow`, `-s1-fd` | JPEG XL in Rust: its fast lossless call, the speeds UltraFast, Fastest, Fast, Medium, Slow and ExtraSlow, and Fast with its fastest decoding | 0.6.0 |
| `jxl-encoder-e1` to `e10`, `-e5-fd` | JPEG XL in Rust, by effort, and effort 5 made for fast decoding | 0.4.1 |
| `jpxl-e1` to `e9` | JPEG XL in Rust, by effort | 0.5.0 |
| `rotulus-jxl`, `rotulus-png` | the writers of the rotulus screenshot program | a4997c6 |
| `webp-z0` to `z9` | libwebp, lossless presets, exact under transparent pixels; 2 threads is its `thread_level` 1 | system |
| `zenwebp-m0-q0`, `m0`, `m4`, `m6-q100` | lossless WebP in Rust, by method, with quality 75 where none is named | 0.5.2 |
| `fpnge-1` to `5` | PNG with AVX2, by level, built with Clang; 4 is the default | 731e17d |
| `fpng`, `fpng-slower` | PNG with SSE 4.1, one pass and two | 9257965 |
| `libpng-1`, `-6`, `-9`, `libspng-1`, `-6`, `-9` | the PNG libraries with zlib-ng, by level | 1.6.59, 0.7.4, zlib-ng 2.3.3 |
| `image-png-0` to `3` | the `png` crate: Fastest, Fast, Balanced and High | 0.18.1 |
| `pnjet` | PNG in Rust with libdeflate level 1 | 0.2.2 |
| `zenpng-0` to `4` | PNG in Rust: Fastest, Turbo, Fast, Balanced and Thorough; the last works on one thread, whatever it may use | 0.2.1 |
| `mtpng-1`, `-6`, `-9` | PNG in Rust with many threads, by zlib level; it needs two, one that copies rows and writes the file and one that codes | 0.4.1 |
| `pngenc-huffman`, `pngenc-rle` | PNG with many threads, without matches or with run lengths only | a8adda5 |
| `qoi`, `qoir` | the Quite OK format and its successor with tiles and LZ4 | ffb2d2c, ce7b583 |
| `zpng` | a filter and zstd, that of the system; sides up to 65,535 | ead281b |
| `tcom` | TinyCodec, a byte-oriented format of 2026 | 86137bf |
| `phf-best`, `phf-fast` | PHF, a palette or a predictor with Huffman codes; OpenMP | fd2dff2 |
| `palic` | a predictor with rANS, RGB only | 7e0080d |
| `fnbli` | NBLI, the fast version, RGB only | 6561fc8 |
| `nbli`, `nbli-ga` | NBLI, slower and denser than the one above, and with both of its slower switches, RGB only | 6561fc8 |
| `l1c-0`, `l1c-1`, `l1c-3` | L1 codec, effort 0 is meant for screens, 3 is its highest, RGB only | 449c117 |
| `qb3-default`, `qb3-best` | QB3, small blocks of bits, the modes that it calls fastest and best | 2d71b83 |
| `charls`, `charls-hp1` | JPEG-LS, and with the colour transformation of HP; RGBA by lines, since the version loses alpha otherwise | 2.4.6 |
| `openjph` | JPEG 2000 with the high-throughput coder, reversible | system |

Files of PNG writers without a reader are read by libspng with zlib-ng on one thread, those of all JPEG XL writers but titellus by libjxl with the same number of threads. That holds for jpxl too, although it has a reader of its own, since that one cannot be told how many threads to use; bound to one processor it needed 71 ms for a map of 2560x1536 pixels that titellus opens from its own file in 25 ms. The readers of PNG refuse a file without its end and verify the CRC of the chunks and the Adler-32 of the pixels, but for that of fpng, which skips both for the pixels and has no option for it, so its reading times are flattered. libspng also computes the Adler-32 of the files of pngenc, but stops before it compares it. All give the pixels as they are in the file, RGB for RGB.

Limits that show on long pages: WebP takes sides up to 16,383 pixels, fnbli and nbli up to 32,000, and palic, phf, zpng and JPEG-LS (as CharLS writes it) up to 65,535. These say `unsupported`. The reader of pnjet stops at 256 MiB of pixels and says `failed`. qb3-best returned wrong pixels for a few screens, which the bench reports as `wrong-pixels`.

Not here:

- HALIC: the source is closed. Version 1.3.1 is a Windows program, the last build for Linux is 0.7.2, and both only turn files into files.
- Zing, which TinyCodec compares itself with: no public source was found.
- PALIC-3 (in the repository plt2): research code without a licence.
- jxlite: meant for scientific rasters. hydrium: lossy only. gjxl and cujpegxl: need a graphics card.
- oxipng and other optimisers: they work on finished PNG files and take seconds.
- Levels that store pixels without compression, such as `fpnge` 0 and those named None.
- Settings that take from many seconds to minutes for each megapixel, so nothing here says how small these make a file:
  - libjxl effort 11, which has to be allowed as an expert option.
  - `jxl-encoder` efforts 11 to 13: they write the picture under about 22 combinations of transforms and header settings, learn trees from 2 or 16 different samples, and keep the smallest file.
  - `zenpng` High, Aggressive, Intense, Crush, Maniac, Brag and Minutes, and its efforts up to 200: each step adds filters that it tries row by row and passes over the stream, up to 184 of these.

## Adding an entry

Write one file in `rivals/` that defines a `bench_codec` (see `bench.h`): a version, a function that writes, one that reads, and the most threads that each can use. A change of what an adapter measures raises its `revision`, which retires the results that were kept. `bench_read_jxl` can be the reader of any JPEG XL writer. Name the file in `RIVALS_C` or `RIVALS_CXX` of the Makefile, with `name_FLAGS`, `name_SOURCES` and `name_LIBS` where needed, and add a line to `table.c`:

    {"titellus-1", &bench_titellus, .level = 1, .threads = 8},

To compare builds of one library with each other nothing needs to be added: `--library name=path` takes a shared library that exports these two functions, and runs it with 1 and with 8 threads. The bench copies the library when it starts, so building it again meanwhile changes nothing. Libraries that it needs itself are not looked for beside it (`$ORIGIN`), but in absolute paths and those of the system. Both return 0 on success and give memory from `malloc`.

    int bench_write(const uint8_t *pixels, uint32_t width, uint32_t height, uint32_t channels, uint32_t threads,
                    uint8_t **out, size_t *out_len);
    int bench_read(const uint8_t *data, size_t len, uint32_t threads, uint8_t **pixels, uint32_t *width,
                   uint32_t *height, uint32_t *channels);
