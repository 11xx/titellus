# titellus

A small C library that writes and reads lossless JPEG XL pictures, made above all for screens: interfaces, text, terminals and long pages. It writes ordinary `.jxl` files that other programs open.

A page of text repeats the same few letters thousands of times. General picture formats store every one of them again, or spend seconds on finding out. titellus looks for words and letters first, stores each once, and says where it goes. Maps, diagrams and photographs on the page are found as well and written each in the way that suits them. The result is an exact copy of the picture, in a file that is usually smaller than the best that slow writers make, in a few milliseconds.

A *titellus* is the little stroke a medieval scribe drew above letters to say that they stand for more. The reader puts the rest back.

## Build and install

It needs a C11 compiler, `make`, and nothing else but libc and threads. Vector code for x86-64 is chosen when the program runs, and plain C does the same work elsewhere.

    make
    make install PREFIX=/usr/local

Programs find it with `pkg-config --static --cflags --libs titellus`.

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
        fwrite(file, 1, size, out);
        titellus_free(file);
    }

Reading asks for the size first and then fills memory of the caller:

    titellus_info info;
    if (titellus_read_info(file, size, &info) == TITELLUS_OK && info.can_read) {
        uint8_t *pixels = malloc((size_t)info.width * 4 * info.height);
        titellus_read(file, size, NULL, TITELLUS_RGBA, pixels, (size_t)info.width * 4);
    }

[`include/titellus.h`](include/titellus.h) has the rest: rows from a function, output to a function, a number of threads, a way to stop, and a reader that takes any rectangle out of a page of any length for about the cost of that rectangle.

## What it does not do

- It writes 8 bits a channel, RGB or RGBA, always lossless, and has no levels to choose from.
- It reads its own files and still lossless pictures of other writers with 1, 2, 4 or 8 bits a channel. Everything else, such as lossy files and animations, is refused with a status that says so.
- Colour profiles are neither written nor applied.

## Tests and measurements

    make check         strict build, then with sanitizers, then without vector code
    make damage        reads thousands of damaged files

[`bench/`](bench/README.md) compares it with other writers and readers of lossless pictures and draws the graph. The files it writes are checked with libjxl, jxl-oxide and jxl-rs, pixel by pixel.

## Licence

Released into the public domain under the [Unlicense](UNLICENSE).
