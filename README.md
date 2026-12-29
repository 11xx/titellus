# titellus

The fastest lossless JPEG XL library, made for screenshots and long pages.

<p align="center"><picture>
  <source media="(max-width: 600px) and (prefers-color-scheme: dark)" srcset="docs/images/letters-narrow-dark.svg">
  <source media="(max-width: 600px)" srcset="docs/images/letters-narrow-light.svg">
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/letters-dark.svg">
  <img src="docs/images/letters-light.svg" width="840" alt="In old books, a titellus is the small stroke that a scribe drew over a word. It meant that something was missing. Parchment was dear, and most words could still be read with a few letters gone. The reader would put them back. The red letters spell: nothing is left out.">
</picture></p>

titellus stores each letter on a page once, and after that only where it goes. Photos, maps and diagrams on the page are found and compressed in their own way. You get a normal `.jxl` file, and every pixel comes back exactly.

## Fastest, and almost the smallest

<p align="center"><picture>
  <source media="(max-width: 600px) and (prefers-color-scheme: dark)" srcset="docs/images/speed-narrow-dark.svg">
  <source media="(max-width: 600px)" srcset="docs/images/speed-narrow-light.svg">
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/speed-dark.svg">
  <img src="docs/images/speed-light.svg" width="840" alt="File size against time for eleven programs. titellus sits alone in the small and fast corner, at 201 kB and 8 milliseconds. jixel makes 191 kB but takes 3 seconds. fast-lossless takes 10 milliseconds but makes 630 kB.">
</picture></p>

No other JPEG XL program we timed saves a picture and opens it again this quickly. fast-lossless comes closest. It saves faster, in 2.5 ms instead of 5.2, but its files are three times the size and take three times as long to open.

jixel's files are 5% smaller, but take 3 seconds instead of 8 milliseconds.

These are averages over 50 screens, documents, maps and photos. Code and terminals shrink the most. Photos shrink less, but titellus is still the fastest there, and PNG files are a third larger. [All the numbers](bench/README.md#results).

## Long captures

<p align="center"><picture>
  <source media="(max-width: 600px) and (prefers-color-scheme: dark)" srcset="docs/images/long-page-narrow-dark.svg">
  <source media="(max-width: 600px)" srcset="docs/images/long-page-narrow-light.svg">
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/long-page-dark.svg">
  <img src="docs/images/long-page-light.svg" width="840" alt="One page of text, file size and time to save and open. titellus: 181 kB, 27 ms. jixel: 279 kB, 18 s. zpng: 1,152 kB, 153 ms. libjxl at effort 7: 1,573 kB, 2.4 s. fast-lossless: 1,995 kB, 54 ms. libpng: 2,314 kB, 564 ms.">
</picture></p>

This page of text is 20,958 pixels tall. titellus makes the smallest file and is done in 27 milliseconds. On pages full of photos, jixel's files are smaller.

Pages are saved while they are still coming in, so even one 200,000 pixels tall needs only about 256 MiB of memory. You can open any part of a page without loading the rest.

[rotulus](https://github.com/11xx/rotulus) uses titellus for Wayland screenshots that grow as you scroll.

## Screen recordings

<p align="center"><picture>
  <source media="(max-width: 600px) and (prefers-color-scheme: dark)" srcset="docs/images/recordings-narrow-dark.svg">
  <source media="(max-width: 600px)" srcset="docs/images/recordings-narrow-light.svg">
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/recordings-dark.svg">
  <img src="docs/images/recordings-light.svg" width="840" alt="Five seconds of recording in kB, for titellus, H.264 and AV1. Terminal: 122, 933, 663. Editor: 75, 179, 332. Browser: 642, 750, 1,262. Moving windows: 348, 278, 381. Film: 133,473, 550, 1,050.">
</picture></p>

Five seconds of a 1080p screen at 60 frames a second. titellus keeps every pixel. H.264 (crf 23) and AV1 (crf 30) don't, and for text and windows their files are still bigger most of the time.

But don't record films or camera footage with it. Five seconds take 133 MB, and lossless H.264 isn't much better at 122 MB. Use a normal video codec for those.

## Install

```sh
make && make install
make tool && make install-tool   # the command line tool, needs libpng
```

Everything goes into `~/.local`. Set `PREFIX` to install somewhere else.

You need a C11 compiler and GNU Make. Run `titellus` to see what the tool can do. The headers in [`include/`](include) explain the library, and `pkg-config --static --cflags --libs titellus` says how to link it.

Two smaller libraries come with it. One turns `.jxl` files into PNG for programs that can't open them. The other makes JPEG files about a fifth smaller and gives back the original, byte for byte.

## Before you rely on it

This is version 0.1. Its files are checked pixel by pixel in libjxl, jxl-oxide and jxl-rs.

- It is lossless only, and won't open lossy JPEG XL files.
- Nobody has reviewed or fuzzed the JPEG library yet. Don't give it files you don't trust.
- The code for long pages and recordings is tested, but parts of it haven't had a second review.

## Licence

Public domain, under the [Unlicense](UNLICENSE). The JPEG library includes a word list from Brotli, which is under the [MIT licence](jpeg/LICENSE.brotli).
