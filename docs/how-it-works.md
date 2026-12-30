# How it works

## Writing

1. **Colours.** A picture of up to 256 colours is written by index, or as grey when it is grey. An alpha that is 255 everywhere is left out. (`rows_out.c`)
2. **Filters.** Rows of text and windows stay as they are, because exact pixels repeat. Rows of photographs and slopes, in which most bytes differ a little from their neighbours, get the filter that leaves the smallest numbers in a sample of the row. (`rows_out.c`)
3. **Marks.** One bit for each byte says whether it equals the pixel before, another whether it equals the row above. Long repeats are then found by counting bits. (`deflate.c`)
4. **Copies.** Other repeats are looked for from byte to byte, among the last two places that begin with the same bytes. When nothing is found for a while, only the marks are asked until something repeats again. In filtered rows that happens early, since copies seldom pay there. (`deflate.c`)

The filtered rows are cut into pieces of 256 KiB. Each is coded by itself, on any thread, and refers to nothing before it. That makes files 0.6% larger. The pieces are the same for any number of threads, and so is the file.

## The chunk `piEC`

It stands before the pixels and holds one number of 32 bits, the most significant byte first: how many rows each piece has, but for the last one, which may have fewer. It promises that

- each piece has an `IDAT` chunk of its own, which begins and ends with a byte of the deflate stream;
- no piece refers to bytes of another;
- the filter of a piece's first row is 0 or 1, which do not look at the row above;
- one more `IDAT` chunk with the four bytes of the stream's checksum comes last.

The name says that the chunk is private, that readers may skip it, and that programs which change the pixels have to drop it. The reader takes nothing for granted: if a file breaks one of the promises, it is read in order, like any other.

## Reading

- Literals are looked up with 11 bits, which give up to three of them at once. Copies move 32 bytes at a time. (`inflate.c`)
- Most filters need the pixel to the left, so a row cannot be split up. Four rows are restored at once instead, each two pixels behind the one above, and by then what it needs from there is finished. (`unfilter.c`)
- Pixels go straight from that into the caller's layout. All other steps stay within the cache of a processor core.
- Checksums use the carry-less multiplication of the processor. They are always checked.

## Checks

`make -j8 check` builds the library four ways: plainly, with the address and undefined behaviour sanitizers, without vector code, and with the thread sanitizer. Each build

- reads random files from libpng, of all kinds of colour, depth, filter and interlacing, and compares every pixel with libpng;
- writes random pictures with one thread and with several, compares the files, and reads them with libpng and by itself;
- reads files that were broken in many ways, most of them with checksums that were made right again;
- lets each request for memory fail in turn.

All builds have to write the same bytes. `make fuzz` lets libFuzzer look for more, without checksums in its way, and checks that files read in pieces are the same as in order.
