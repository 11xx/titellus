# titellus

The fastest lossless JPEG XL library, made for screenshots and long pages.

<p align="center"><picture>
  <source media="(max-width: 600px) and (prefers-color-scheme: dark)" srcset="docs/images/letters-narrow-dark.svg">
  <source media="(max-width: 600px)" srcset="docs/images/letters-narrow-light.svg">
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/letters-dark.svg">
  <img src="docs/images/letters-light.svg" width="840" alt="In old books, a titellus is the small stroke that a scribe drew over a word. It meant that something was missing. Parchment was dear, and most words could still be read with a few letters gone. The reader would put them back. The red letters spell: nothing is left out.">
</picture></p>

titellus stores each letter on a page once, and after that only where it goes. Photos, maps and diagrams on the page are found and compressed in their own way. You get a normal `.jxl` file, and every pixel comes back exactly.

## File size and speed

<p align="center"><picture>
  <source media="(max-width: 600px) and (prefers-color-scheme: dark)" srcset="docs/images/speed-narrow-dark.svg">
  <source media="(max-width: 600px)" srcset="docs/images/speed-narrow-light.svg">
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/speed-dark.svg">
  <img src="docs/images/speed-light.svg" width="840" alt="Average file size and time to save and open a picture. titellus takes 17 ms for 190 kB, or 30 ms on one thread. jixel takes 5.4 seconds for 191 kB. The next fastest JPEG XL program, fast-lossless, takes 28 ms for 630 kB. Only tcom (12 ms, 730 kB) and fpnge (15 ms, 1,193 kB) are faster than titellus.">
</picture></p>

On a four-core desktop from 2015, titellus takes 17 milliseconds on average to save a picture and open it again. Only jixel makes files as small (about 190 kB), and it takes over five seconds.

Of the JPEG XL programs we timed, titellus was fastest on 46 of 50 pictures, from screenshots to photos. fast-lossless saves in half the time, but its files are over three times the size and take three times as long to open. It often wins on small pictures from web pages.

Two other formats are a little faster overall, but tcom's files take four times the space and fpnge's PNGs take six times as much.

jixel's files are larger on code and documents, but 10% smaller on photos and web pages and 15% smaller on maps and diagrams. On photos, titellus is the fastest of all. PNG files from libpng are 41% larger than ours. [All the numbers](bench/README.md#results).

## Long captures

<p align="center"><picture>
  <source media="(max-width: 600px) and (prefers-color-scheme: dark)" srcset="docs/images/long-page-narrow-dark.svg">
  <source media="(max-width: 600px)" srcset="docs/images/long-page-narrow-light.svg">
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/long-page-dark.svg">
  <img src="docs/images/long-page-light.svg" width="840" alt="One page of text, file size and time to save and open. titellus: 174 kB, 52 ms. jixel: 279 kB, 40 s. zpng: 1,152 kB, 166 ms. libjxl at effort 7: 1,573 kB, 4.5 s. fast-lossless: 1,995 kB, 151 ms. libpng: 2,314 kB, 789 ms.">
</picture></p>

This page of text is 20,958 pixels tall. titellus saves it and opens it again in 52 milliseconds. At 174 kB, its file is the smallest. On pages full of photos, jixel's files are smaller.

Pages are saved while they are still coming in, so even one 200,000 pixels tall needs less than 256 MiB of memory. You can open any part of a page without loading the rest.

[rotulus](https://github.com/11xx/rotulus) uses titellus for Wayland screenshots that grow as you scroll.

## Screen recordings

<p align="center"><picture>
  <source media="(max-width: 600px) and (prefers-color-scheme: dark)" srcset="docs/images/recordings-narrow-dark.svg">
  <source media="(max-width: 600px)" srcset="docs/images/recordings-narrow-light.svg">
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/recordings-dark.svg">
  <img src="docs/images/recordings-light.svg" width="840" alt="Five seconds of recording in kB, for lossless titellus, lossy H.264 and lossy AV1. Terminal: 119, 933 and 663. Editor: 71, 179 and 332. Browser: 617, 750 and 1,262. Moving windows: 331, 278 and 381. Film: 126,191, 550 and 1,050.">
</picture></p>

Five seconds of a 1080p screen at 60 frames a second. titellus keeps every pixel. H.264 (crf 23) and AV1 (crf 30) don't, and for text and windows their files are still bigger most of the time.

But don't record films or camera footage with it. Five seconds of film take 126 MB, about as much as lossless H.264 at 122 MB. Use a normal video codec for those.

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
- Don't open files from people you don't trust. The JPEG library and parts of the code that opens files haven't been fully reviewed.

## Licence

Public domain, under the [Unlicense](UNLICENSE). The JPEG library includes a word list from Brotli, which is under the [MIT licence](jpeg/LICENSE.brotli).
