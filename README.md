# pagella

Saves and opens PNG files several times faster than libpng, and makes them a little smaller.

| 25 screens, documents, maps and photos | Size | Save | Open |
|---|---:|---:|---:|
| pagella, 8 threads | 420 kB | 4.4 ms | 2.2 ms |
| pagella, 1 thread | 420 kB | 10.3 ms | 6.2 ms |
| image-png (Rust) | 454 kB | 24.3 ms | 7.9 ms |
| libpng with zlib-ng | 452 kB | 53.2 ms | 8.4 ms |
| libpng with zlib | 458 kB | 111.6 ms | 22.5 ms |
| fpnge | 638 kB | 2.4 ms | 8.6 ms |

These are averages, each call in a new process. libpng and image-png run at their usual level, fpnge at level 4. fpnge saves faster than the others, but its files are half as large again.

You get a normal `.png` file that every program can open. On photos it is as small as libpng's, on desktops and maps about 5% larger.

## Files from other programs

PNG files from anywhere open faster too. On one thread, libpng's own files take about four times as long with libpng and zlib as with this library.

Files that it wrote itself open on several threads. They are cut into pieces that can be read on their own, and a small extra chunk says so. Other programs skip that chunk.

## Install

```sh
make && make install
```

Everything goes into `~/.local`. Set `PREFIX` to install somewhere else.

You need a C11 compiler and GNU Make, but neither libpng nor zlib. [The header](include/pagella.h) explains the library, and `pkg-config --static --cflags --libs pagella` says how to link it:

```c
pagella_picture picture = {pixels, stride, width, height, PAGELLA_BGRX};
uint8_t *file;
size_t size;
pagella_write(&picture, NULL, &file, &size);
```

## Before you rely on it

This is a research preview.

- It reads every kind of still PNG, but writes only 8 bits a channel.
- It doesn't write colour profiles yet. When it opens a file, it says whether there is one.
- The whole picture has to be in memory. It can't save a page while that is still coming in.
- Its files are checked pixel by pixel with libpng. The reader has been given broken files and fuzzed, but nobody else has reviewed it.
- It is fastest on x86 processors with AVX2. Elsewhere it is plain C, which writes the same files but has only been tested on x86.

If the programs you use can open JPEG XL, use [titellus](https://github.com/11xx/titellus) instead. Its files are a third of the size. For WebP there is [tabella](https://github.com/11xx/tabella).

[How it works](docs/how-it-works.md).

## The name

Pagella is Latin for a little page.

## Licence

Public domain, under the [Unlicense](UNLICENSE).
