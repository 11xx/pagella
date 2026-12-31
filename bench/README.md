# Pictures as the web uses them

`pictures.tsv` names freely licensed logos, icons, drawings, photographs and other pictures with their address, author, licence and sum. `pictures.py` fetches them into the cache (`$XDG_CACHE_HOME/titellus/pictures/web`) and writes their pixels as `.tpic` files, the form that titellus's benchmark reads. No picture is stored in this repository.

## Three sides

A hash of its series puts every picture on one of three sides. A series is an author or a set that belongs together, so pictures that look alike are never on two sides, and nobody chooses.

- **tune**: about half of the pictures. The writer is tuned on them: `score.py -w`.
- **check**: for measuring at the end of a piece of work.
- **held**: for releases. No codec writes, times or looks at them before that.

## Adding a picture

1. The licence has to be free, and the page of the picture has to say so: public domain, CC0, CC BY, CC BY-SA or the licence of a free program.
2. Add a line with `-` as its sum and run `pictures.py --sums`. The column `side` is filled in by the script.
3. The site may refuse. Then `pictures.py` stops asking it, and the picture has to come from somewhere else or later. Wikimedia wants programs to take thumbnails of the sizes it lists, which are also what Wikipedia shows.

The column `as` says what the web does to a source before it shows it: `-` for nothing, `scale=N` for a photograph scaled down until its longer side has N pixels, `draw=N` for a vector drawn at that size.

## Racing the rivals

`rivals.c` races libpng, image-png, fpnge, zenpng, libwebp, zenwebp, titellus and both libraries on one thread, from memory to memory, with the columns of titellus's benchmark. Its plug-ins are those of that benchmark; `own.c` makes the two of pagella and tabella. `rivals.py` runs it on one side, adds the size that oxipng reaches, and keeps the results where `score.py -w` finds them.

Pictures below 256 kB of pixels are written and read up to 32 times in a row, and the middle time counts: a single call would time the first touch of memory. So their times are those of a program that is warm.
