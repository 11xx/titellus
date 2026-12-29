# titellus

A small C library that writes and reads lossless JPEG XL pictures, made above all for screens: interfaces, text, terminals and long pages. It writes ordinary `.jxl` files that other programs open.

A page of text repeats the same few letters thousands of times. General picture formats store every one of them again, or spend seconds on finding out. titellus looks for words and letters first, stores each once, and says where it goes. Maps, diagrams and photographs on the page are found as well and written each in the way that suits them. The result is an exact copy of the picture, in a few milliseconds, and in a file about as small as the slowest writers make, or smaller where most of the page is text.

A *titellus* is the little stroke a medieval scribe drew above letters to say that they stand for more. The reader puts the rest back.

## Build and install

It needs a C11 compiler, `make`, and nothing else but libc, its mathematics library and threads. Vector code for x86-64 is chosen when the program runs, and plain C does the same work elsewhere.

    make
    make install PREFIX=/usr/local

A project can also compile the files in `src/` itself. It should give `-ffp-contract=off` to the compiler then, as the `Makefile` does, so that a picture becomes the same file on every machine.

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

[`include/titellus.h`](include/titellus.h) has the rest: rows from a function, output to a function, a number of threads, a way to stop, and a reader that takes any rectangle inside a page of any length for about the cost of that rectangle. Long pages are written in parts while their rows come, within about 256 MiB or what the program allows: one of 2560 by 200,000 pixels with text takes 0.3 seconds.

A program that writes many pictures can keep memory from one to the next. That takes about an eighth off the time on one thread and a quarter on eight, and the files are the same:

    titellus_store *store;
    if (titellus_store_open(&store) == TITELLUS_OK) {
        titellus_options options = {.store = store};
        write_many_pictures(&options);
        titellus_store_close(store);
    }

## Record a screen

What a screen shows over time can be kept without loss too, as a JPEG XL animation. Each frame is given whole, and the library finds out what is new: text that scrolls is moved, words that stand somewhere else already are copied, and only the rest is written, as a difference to the frame before where that is smaller.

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

It also takes raw frames from a pipe and gives them to one, so that `ffmpeg` can capture and `mpv` can show them. Ctrl-C ends the recording:

    ffmpeg -loglevel error -f x11grab -framerate 60 -i "$DISPLAY" -f rawvideo -pix_fmt bgr0 - |
        titellus record -f 60 -v 1920x1080 - screen.jxl
    titellus play screen.jxl - |
        mpv --demuxer=rawvideo --demuxer-rawvideo-mp-format=bgr0 --demuxer-rawvideo-w=1920 \
            --demuxer-rawvideo-h=1080 --demuxer-rawvideo-fps=60 -

## Give a picture to other programs

Not every program opens JPEG XL yet. `libtitellus-convert`, a small library beside this one, gives a file to them as PNG, for example when it is dragged, copied or uploaded:

    #include <titellus-convert.h>

    titellus_sink sink = {.write = send, .context = &pipe};
    titellus_convert(file, size, "image/png", NULL, &sink);

`titellus_convert_types` lists what a file can be given as: `image/jxl`, which passes the file as it is, and `image/png`. The PNG has the same pixels and is made for speed: a screen takes a few milliseconds. `titellus_write_png` writes one from rows of any source, with little memory however long the page is. Programs find the library with `pkg-config --static --cflags --libs titellus-convert`. It is installed along with titellus.

`libtitellus-jpeg`, another one beside it, makes JPEG files about a fifth smaller and loses nothing. Only tiny ones can grow. Viewers of JPEG XL show the new file, and the very same JPEG file comes back from it, byte for byte:

    #include <titellus-jpeg.h>

    titellus_jpeg_write(jpeg, jpeg_size, NULL, &file, &file_size);
    titellus_jpeg_restore(file, file_size, NULL, &jpeg, &jpeg_size);

Before it returns a file, it makes the JPEG from it again and compares both. It takes JPEG files with one or three components of 8 bits, baseline or progressive, and says so when it cannot take one. It also restores the files that `cjxl` makes from JPEG. titellus itself does not show such files yet.

## How it compares

On 50 pictures that the tuning never saw (screens, documents, long pages, maps and photographs), everything in memory, geometric means as multiples of titellus on one thread, which writes such a picture in 12 ms and reads it in 5 ms:

| Program | Size | Writing | Reading |
|---|---|---|---|
| **titellus**, one thread | 1 | 1 | 1 |
| **titellus**, eight threads | 1 | 0.44 | 0.49 |
| jixel, slow, eight threads | 0.95 | 240 | 13.7 |
| libwebp, level 6 | 1.26 | 21 | 2.1 |
| libjxl, effort 7, eight threads | 2.1 | 22 | 12.8 |
| zpng | 2.3 | 1.12 | 1.36 |
| libpng, level 6 | 3.0 | 5.7 | 1.95 |
| libjxl, effort 1, eight threads | 3.1 | 0.39 | 1.48 |
| fast-lossless, eight threads | 3.1 | 0.21 | 1.47 |
| qoir | 3.4 | 0.65 | 1.00 |
| tcom | 3.6 | 0.28 | 0.66 |
| fpnge, level 1 | 5.9 | 0.16 | 1.33 |

These programs took turns on a shared machine, so the ratios count more than the times, and the two slowest were timed once each. libwebp cannot write two of the long pages. An earlier run of an older titellus had 85 entries to compare with, programs at each of their levels and numbers of threads. None was as small and as fast to write at once, and only jixel made smaller files.

Text gains the most: for code in editors and terminals, the files of the faster programs, zpng and libpng are 5 to 16 times as large. Photographs gain little: there the files of the same programs are 12 to 65 percent larger. jixel makes photographs, maps and diagrams 15 to 26 percent smaller than titellus does, and libjxl at effort 7 makes photographs and maps about 11 percent smaller.

Recordings of real programs on a display of 1920 by 1080 pixels, five seconds each at 60 frames a second, in kB. The two on the left are exact; the other two lose detail, and keep colours at half the resolution (quality is the option `-crf`):

| On the screen | **titellus** | x264, lossless | x264, quality 23 | SVT-AV1, quality 30 |
|---|---|---|---|---|
| a build in a terminal | 122 | 4686 | 933 | 663 |
| an editor | 75 | 634 | 179 | 332 |
| a browser that scrolls | 642 | 3308 | 750 | 1262 |
| windows that move | 348 | 1452 | 278 | 381 |
| a film, over most of it | 133,473 | 121,829 | 550 | 1050 |

So what programs draw is often smaller without loss than with it, and a frame is written in a few milliseconds. A film is for video codecs: they find motion, which titellus does not look for, and throw most of the picture away.

## What it does not do

- It writes 8 to 16 bits a channel, RGB or grey, with or without alpha. It is always lossless, and has no levels to choose from.
- It reads its own files and still lossless pictures of other writers with 1, 2, 4 or 8 to 16 bits a channel. Everything else, such as lossy files and floating-point samples, is refused with a status that says so.
- It converts no colours. A file says what its colours are, by the numbers that a PNG has in its chunk `cICP` or with an ICC profile, and `titellus_read_info` tells a program what it has to convert.
- It is made to be fast with colours of 8 bits, and with grey photographs of 8 bits. Deeper ones take three to five times as long to write and to read. Deep pages take up to seven times as long to write, and longer to read.
- Recordings are opaque, in sRGB and with 8 bits a channel. The player also plays other lossless animations of 8 bits, as long as their frames replace what they cover and are not blended with it.

## How far it has been checked

This is a first version. Claude, an AI model, wrote it, and all of it is covered by tests, most of them also with sanitizers. Its pictures and recordings have been compared pixel by pixel in libjxl, jxl-oxide and jxl-rs.

A second model of another maker has read much of the code. Nobody but the author has read these parts yet:

- `libtitellus-jpeg` with an eye to files that are made to do harm. It is tested with sound, odd and damaged files, but no fuzzer has run on it. Do not give it files of strangers where a crash would matter.
- Most of the code for long pages, and two parts of the reader, `src/read_slopes.c` and `src/read_parts.c`. The reader as a whole is fuzzed.
- The memory that can be kept between pictures, and the newest work on the recorder and on the speed of the writer.

## Tests and measurements

    make check         strict build, then with sanitizers, then without vector code
    make check-tool    tries the command line tool; needs Python
    make damage        reads thousands of damaged files
    make search        writes random pages for a minute and compares them

[`bench/`](bench/README.md) compares it with other writers and readers of lossless pictures and draws the graph. The files it writes are checked with libjxl, jxl-oxide and jxl-rs, pixel by pixel.

## Licence

Released into the public domain under the [Unlicense](UNLICENSE), with one exception in `libtitellus-jpeg`. JPEG XL packs the notes in a JPEG file with Brotli, whose readers all share a list of common words. That list, `jpeg/brotli_words.c`, comes from the Brotli Authors under the [MIT licence](jpeg/LICENSE.brotli), so a program that is linked with `libtitellus-jpeg` has to come with that notice. titellus itself and `libtitellus-convert` do not contain it.
