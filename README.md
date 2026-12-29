# titellus

A small C library that writes and reads lossless JPEG XL pictures, made above all for screens: interfaces, text, terminals and long pages. It writes ordinary `.jxl` files that other programs open.

A page of text repeats the same few letters thousands of times. General picture formats store every one of them again, or spend seconds on finding out. titellus looks for words and letters first, stores each once, and says where it goes. Maps, diagrams and photographs on the page are found as well and written each in the way that suits them. The result is an exact copy of the picture, in a file that is usually smaller than the best that slow writers make, in a few milliseconds.

A *titellus* is the little stroke a medieval scribe drew above letters to say that they stand for more. The reader puts the rest back.

## Build and install

It needs a C11 compiler, `make`, and nothing else but libc, its mathematics library and threads. Vector code for x86-64 is chosen when the program runs, and plain C does the same work elsewhere.

    make
    make install PREFIX=/usr/local

Programs find it with `pkg-config --static --cflags --libs titellus`, or are linked with `-ltitellus -lm -pthread`. Where `pkg-config` does not look into `PREFIX` by itself, `PKG_CONFIG_PATH=PREFIX/lib/pkgconfig` tells it to.

The command line tool turns PNG files into JPEG XL files and back, and needs libpng:

    make tool
    make install-tool PREFIX=/usr/local
    titellus write picture.png picture.jxl
    titellus read -r 0,2000,1280,720 picture.jxl part.png

## Use

    titellus_picture picture = {
        .pixels = pixels, .stride = width * 4, .width = width, .height = height, .layout = TITELLUS_BGRX,
    };
    uint8_t *file;
    size_t size;
    if (titellus_write(&picture, NULL, &file, &size) == TITELLUS_OK) {
        if (fwrite(file, 1, size, out) != size) {
            complain();
        }
        titellus_free(file);
    }

Reading asks for the size first and then fills memory of the caller:

    titellus_info info;
    if (titellus_read_info(file, size, &info) == TITELLUS_OK && info.can_read) {
        size_t stride = (size_t)info.width * 4;
        uint8_t *pixels = malloc(stride * info.height);
        if (pixels != NULL && titellus_read(file, size, NULL, TITELLUS_RGBA, pixels, stride) == TITELLUS_OK) {
            show(pixels, info.width, info.height, stride);
        }
        free(pixels);
    }

[`include/titellus.h`](include/titellus.h) has the rest: rows from a function, output to a function, a number of threads, a way to stop, and a reader that takes any rectangle inside a page of any length for about the cost of that rectangle.

## Record a screen

What a screen shows over time can be kept without loss too, as a JPEG XL animation. Each frame is given whole, and the library finds out what is new: text that scrolls is moved, words that stand somewhere else already are copied, and only the rest is written.

    #include <titellus-recording.h>

    titellus_recording screen = {
        .width = width, .height = height, .layout = TITELLUS_BGRX, .ticks_per_second = 60,
    };
    titellus_recorder *recorder;
    if (titellus_recorder_open(&screen, NULL, &sink, &recorder) == TITELLUS_OK) {
        while (capture(pixels) && titellus_recorder_add(recorder, pixels, stride, 1) == TITELLUS_OK) {
        }
        report(titellus_recorder_finish(recorder));
        titellus_recorder_close(recorder);
    }

A player gives the frames back one by one, tells which rectangle has changed, and goes to any time. [`include/titellus-recording.h`](include/titellus-recording.h) has both. The tool does the same with folders of PNG files:

    titellus record -f 60 frames recording.jxl
    titellus play recording.jxl frames

## Give a picture to other programs

Not every program opens JPEG XL yet. `libtitellus-convert`, a small library beside this one, gives a file to them as PNG, for example when it is dragged, copied or uploaded:

    #include <titellus-convert.h>

    titellus_sink sink = {.write = send, .context = &pipe};
    titellus_convert(file, size, "image/png", NULL, &sink);

`titellus_convert_types` lists what a file can be given as: `image/jxl`, which passes the file as it is, and `image/png`. The PNG has the same pixels and is made for speed: a screen takes a few milliseconds. `titellus_write_png` writes one from rows of any source, with little memory however long the page is. Programs find the library with `pkg-config --static --cflags --libs titellus-convert`. It is installed along with titellus.

`libtitellus-jpeg`, another one beside it, makes JPEG files about a fifth smaller and loses nothing. Viewers of JPEG XL show the new file, and the very same JPEG file comes back from it, byte for byte:

    #include <titellus-jpeg.h>

    titellus_jpeg_write(jpeg, jpeg_size, NULL, &file, &file_size);
    titellus_jpeg_restore(file, file_size, NULL, &jpeg, &jpeg_size);

Before it returns a file, it makes the JPEG from it again and compares both. It takes JPEG files with one or three components of 8 bits, baseline or progressive, and says so when it cannot take one. It also restores the files that `cjxl` makes from JPEG. titellus itself does not show such files yet.

## How it compares

On 50 pictures that the tuning never saw (screens, documents, long pages, maps and photographs), everything in memory, geometric means as multiples of titellus on one thread:

| Program | Size | Writing | Reading |
|---|---|---|---|
| **titellus**, one thread | 1 | 1 | 1 |
| **titellus**, eight threads | 1 | 0.68 | 0.76 |
| jixel, slow, eight threads | 0.94 | 290 | 13.6 |
| libwebp, level 6 | 1.26 | 17 | 1.3 |
| zpng | 2.3 | 0.88 | 0.95 |
| libpng, level 6 | 3.0 | 4.9 | 1.25 |
| libjxl, effort 1, eight threads | 3.1 | 0.55 | 1.9 |
| fast-lossless, eight threads | 3.1 | 0.29 | 1.9 |
| qoir | 3.4 | 0.59 | 0.62 |
| tcom | 3.6 | 0.27 | 0.51 |
| fpnge, level 1 | 5.9 | 0.13 | 0.86 |

Of the 85 other entries (programs at each of their levels and numbers of threads) none is as small and as fast to write at once. Those that write or read faster make files at least 2.3 times as large on average, and only jixel makes smaller files, in hundreds of times as long. Text gains the most. On photographs, maps and diagrams slow writers make files that are 10 to 26 percent smaller. The machine was shared and busy, so programs took turns, and the ratios count more than the times. Slow programs, jixel among them, were timed apart from the others and once each, so their times are rough. Not every program could write every picture in the time allowed: each row covers those that it did, 41 to 50 of them.

## What it does not do

- It writes 8 to 16 bits a channel, RGB or grey, with or without alpha. It is always lossless, and has no levels to choose from.
- It reads its own files and still lossless pictures of other writers with 1, 2, 4 or 8 to 16 bits a channel. Everything else, such as lossy files and floating-point samples, is refused with a status that says so.
- It converts no colours. A file says what its colours are, by the numbers that a PNG has in its chunk `cICP` or with an ICC profile, and `titellus_read_info` tells a program what it has to convert.
- It is made to be fast with colours of 8 bits, and with grey photographs of 8 bits. Deeper ones take three to five times as long to write and to read. Deep pages take up to seven times as long to write, and longer to read.
- Recordings are opaque, in sRGB and with 8 bits a channel. The player also plays other lossless animations of 8 bits, as long as their frames replace what they cover and are not blended with it.

## Tests and measurements

    make check         strict build, then with sanitizers, then without vector code
    make check-tool    tries the command line tool; needs Python
    make damage        reads thousands of damaged files
    make search        writes random pages for a minute and compares them

[`bench/`](bench/README.md) compares it with other writers and readers of lossless pictures and draws the graph. The files it writes are checked with libjxl, jxl-oxide and jxl-rs, pixel by pixel.

## Licence

Released into the public domain under the [Unlicense](UNLICENSE).
