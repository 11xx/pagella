# pagella

A PNG library that saves and opens pictures faster than libpng, even on one thread.

pagella saves long pages in strips, several at a time. It puts a note in the file saying how many rows there are in a strip, so it can open them in parallel too. Other programs skip the note and read a normal `.png` file.

## Speed and size

<p align="center"><picture>
  <source media="(max-width: 600px) and (prefers-color-scheme: dark)" srcset="docs/images/speed-narrow-dark.svg">
  <source media="(max-width: 600px)" srcset="docs/images/speed-narrow-light.svg">
  <source media="(prefers-color-scheme: dark)" srcset="docs/images/speed-dark.svg">
  <img src="docs/images/speed-light.svg" width="840" alt="Average PNG size and time to save and open. pagella makes the smallest files at 387 kB and takes 12 ms on eight threads or 21 ms on one. The fastest setting of image-png takes 15 ms for 915 kB. libpng at level 6 takes 164 ms for 458 kB.">
</picture></p>

On eight threads, pagella was the quickest to save a picture and open it again, and made the smallest files. fpnge and the fastest setting of image-png saved faster, in 4.1 and 5.7 ms instead of 6.8, but their files took another 14.5 and 9.3 ms to open. pagella opened its own in 5.2.

On one thread, fpnge and the fastest setting of image-png beat pagella's time. Their files came to 638 and 915 kB against pagella's 387 kB.

These are geometric means over 25 screens, documents, maps, diagrams and photographs, each saved and opened in a fresh process on a four-core Intel i7-6700. Compared with libpng at level 6, pagella's files were 4% larger for the map, 2% for the desktop and 1% for the photos. On 52 pictures from the web they were 20% smaller.

## Files from other programs

You don't have to save your pictures again to open them faster. We took 27 files made by libpng and opened them on one thread. pagella used about seven processor cycles per pixel, zune-png and Wuffs about 14, and libpng with zlib about 50.

## Long pages

You can start saving a page while the rows are still coming in. A page a hundred screens tall needs only a few megabytes per thread. When you open it, you can take a few rows at a time too, or only the part you need. Only interlaced pictures need room for all the pixels at once.

## Install

```sh
make && make install
make tool && make install-tool
```

You need a C11 compiler and GNU Make. Everything goes into `~/.local`. Set `PREFIX` to install somewhere else. On Linux, `make install-shared` adds the shared library.

Run `pagella logo.png` and you get `logo-smaller.png` beside it if the picture shrinks. For a logo you save once and serve on every page, try `pagella -r logo.png`. On the 25 pictures above, that setting saved another 5% but took about 45 times as long to write on one thread.

In [the library](include/pagella.h), it's called `is_read_often`. [How it works](docs/how-it-works.md).

## Before you rely on it

This is a research preview. pagella reads and writes colour and grey pictures with up to 16 bits a channel, and saves animations (APNG) with 8. It can keep colour profiles, Exif and XMP.

The tests compare pixels with libpng. They run on x86-64, 32-bit x86, 64-bit ARM and macOS.

## Licence

Public domain, under the [Unlicense](UNLICENSE).
