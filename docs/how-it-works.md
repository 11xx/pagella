# How it works

## Writing

1. **Colours.** A picture of up to 256 colours is written by index, or as grey when it is grey. An alpha that is 255 everywhere is left out. Grey pictures with alpha take two samples a pixel. When only one colour is clear and no full pixel has it, a chunk in front of the pixels names it instead of an alpha. The list of colours can take a good part of a small file: from an eighth on, without counting profiles and notes, the picture is written without the list as well, and the shorter file counts. For pictures of 16 bits a first look finds out whether 8 are enough, since many programs only repeat the upper byte. (`rows_out.c`, `layout.c`, `write.c`)
2. **Filters.** Rows of text, windows and drawings stay as they are, because exact pixels repeat. In photographs and slopes hardly any do, and there each row gets the filter that leaves the smallest numbers in a sample of it. Which of the two is better is decided for a piece at a time. If nearly none or nearly all of the bytes that change do so by little, that is plain to see. Otherwise the piece is prepared both ways and judged by an estimate: what runs of a neighbour and pairs of pixels that stood somewhere before cost, and the entropy of all others. With 16 bits each row decides by itself, and the upper bytes count eight times as much, because the lower ones are mostly noise. (`rows_out.c`)
3. **Copies.** Where a pixel begins, five places are asked whether the same bytes follow there: the pixel before, the row above, the last two places of the same pair of pixels, and the last one of the same pixel. In filtered rows the first three are enough. A copy of 12 bytes or more is taken at once. (`steps.c`)
4. **Prices.** Between those long copies, the cheapest way through up to 1 KiB is found, step by step from the front: each byte is reached by a literal or by one of the short copies that end there, whichever makes the way shorter. What literals, lengths and distances cost is estimated from those that were written before, so that one pass is enough. Where copies save hardly anything, as in most photographs, only one stretch of sixteen is searched. (`steps.c`)
5. **Codes.** After 20,000 symbols a new block begins, with codes that fit it. Small blocks use the codes that every reader knows when describing better ones would take more, and go without codes when that is shortest. (`deflate.c`)

The filtered rows are cut into pieces of 256 KiB, or of a sixteenth of all rows up to a megabyte. Each is coded by itself, on any thread, and refers to nothing before it. That makes files about 1% larger. Every 512 KiB of rows are worth another thread. The pieces are the same for any number of them, and so is the file.

A piece that is done before the ones in front of it is copied and waits. No thread gets more than a few pieces ahead, so the memory does not grow with the picture. (`pieces_out.c`)

Rows from a function take the same way: one thread after another asks for the rows of the next piece and then codes them. These pieces have no more than 4 MiB of pixels, which only matters where few colours are named: with two, pixels can take 64 times as much as their rows in the file. The kind of the file has to be known before the first pixel is written, though. Pictures of up to 8 MiB are therefore looked at whole. For longer ones only the layout counts, and the colours that the caller names. (`write.c`)

### For files that are read often

With `is_read_often` the same steps take their time:

- Pieces have a megabyte. Each is coded twice, without filters and with the filter for each row that leaves the fewest different pairs of bytes, and the shorter one counts. (`pieces_out.c`)
- Copies are looked for at every byte. Places with the same four bytes stand in a tree that is sorted by what follows, so a look at up to 16 of them finds the longest copies. The cheapest way is found for 128 KiB at once, twice, the second time with prices from the first way. (`thorough.c`)
- Parts of 1,500 symbols become a block together as long as that saves something, so blocks end where the bytes change their nature. (`thorough.c`)

## The chunk `piEC`

It stands before the pixels and holds one number of 32 bits, the most significant byte first: how many rows each piece has, but for the last one, which may have fewer. It promises that

- each piece has an `IDAT` chunk of its own, which begins and ends with a byte of the deflate stream;
- no piece refers to bytes of another;
- the filter of a piece's first row is 0 or 1, which do not look at the row above;
- one more `IDAT` chunk with the four bytes of the stream's checksum comes last.

A chunk `piEC` with more or fewer than four bytes is ignored, so that it can hold more one day.

The name says that the chunk is private, that readers may skip it, and that programs which change the pixels have to drop it. The reader takes nothing for granted: if a file breaks one of the promises, it is read in order, like any other.

## Reading

- The chunks of pixels go through a buffer of 64 KiB, and their checksums are found on the way. (`feed.c`)
- Literals are looked up with 9 to 12 bits, which give up to three of them at once. Small files take small tables, and the last bits are added where they join many literals. The next lookup begins before more bits are fetched, since it needs none of them. (`inflate.c`)
- Copies move 32 bytes at a time. Near ones are a pattern that is laid out once and then written again and again. (`copy_back.h`)
- Most filters need the pixel to the left, so a row cannot be split up. Four rows are restored at once instead, each two pixels behind the one above, and by then what it needs from there is finished. Rows whose filter needs only one neighbour go by themselves. (`unfilter.c`)
- Pixels go straight from that into the caller's layout, also from grey. Indices of 1, 2 and 4 bits are looked up 16 at a time. All other steps stay within the cache of a processor core. (`unfilter.c`, `rows_in.c`)
- The rows of an interlaced picture are restored the same way, eight at a time, and their pixels are then spread out. (`read.c`)
- Checksums use the carry-less multiplication of x86 processors, or the instruction that ARM has for them. They are always checked. (`sums.c`)
- Vector code is written once. For ARM, `vectors.h` says what the operations of x86 processors mean there, and a register of 256 bits is two of 128. ARM with the highest byte first, and all other processors, run plain C. (`cpu.h`, `vectors.h`)
- Rows for a sink go through a buffer of about a megabyte, or through one for each piece, which wait for their turn. If a piece has more than 8 MiB of pixels, as a large one of 1 bit can have, the file is read in order, too. If a file breaks the promises of `piEC` after some rows have been given, it is read in order from the start and the rest is given: up to there both ways give the same.

### Parts

`pagella_read_part` gives a rectangle. What a file says about its pieces may be wrong, and that only shows when all pieces in front have been unpacked. So this is done with all rows down to the last one of the part, on several threads in own files. Pieces that stand above the part are not turned into pixels, though, and what stands below it is not looked at. The checksums of all chunks that gave something are compared. If anything seems wrong so far, the file is read to its end, and that decides. (`read.c`, `feed.c`)

### What is forgiven

Files that break a rule but leave no doubt about their pixels are read. libpng only warns of most of this, too:

- colours in a file of grey, or behind the last one that an index can name, and a damaged list of colours that is only a hint;
- damaged chunks that nobody needs to see the picture, and those at a wrong place or of a wrong length, which are as if they were not there;
- a stream with more bytes than the rows need. Its own checksum counts for all of them and neither it nor the rest is looked at, but the checksums of its chunks are;
- a stream whose copies come from farther away than its head says;
- whatever stands behind the pixels, and a missing end.

Everything that casts doubt on the pixels is an error: a chunk of pixels or a stream with a wrong checksum, a chunk of pixels that the file ends in, too few bytes, other chunks between those of the pixels, and a list of colours that is damaged where the pixels need it. (`chunks.c`, `read.c`)

### Several threads

Stretches of rows that can be read by themselves are shared out: the pieces of own files, and the bands of Apple's, whose screenshots say in a chunk `iDOT` where each band of rows begins. Its numbers have 32 bits each: how many bands there are, and for each one its first row, how many rows it has, and how far behind the start of `iDOT` its first `IDAT` begins. A band has any number of `IDAT` chunks. The reader

- finds the beginnings by going through all `IDAT` chunks, and takes an offset only if one begins there;
- wants the rows to follow each other and to fill the picture;
- reads each stretch without anything before it, so that a copy from there is an error, and wants its first filter to be 0 or 1;
- wants each one to end with a byte, with its last row, and with its last chunk.

If anything is wrong, the file is read in order, and that decides. For a sink, bands are read in order as well, since one of them may be half of the picture. (`read.c`)

Large files that say nothing about parts are cut into zones, each of which begins where a block of the deflate stream seems to begin. (`zones.c`)

- **Finding blocks.** The first bits of a block with codes of its own are tested at 48 places at a time, then the lengths of its codes, which have to fill them exactly. If a search ends in vain before any other finds one, as in files of a single block, the file is read in order.
- **Unknown bytes.** A copy may reach 32 KiB back, into the zone before, which is not known yet. A zone is therefore read as numbers of 16 bits: a byte, or the place of an unknown byte. Once the zone before is finished, the numbers are looked up in one table of what each of them stands for.
- **Rows.** They are restored from the first one on whose filter does not look up. The few before it wait for the zone in front.
- **Proof.** Each zone has to end at the very bit where the next one begins. The first zone begins where the stream does, so all of them together are what reading in order finds, and a place that only looked like a block cannot go unnoticed. The checksums of the zones are joined and compared as well.

This costs 1.4 to 1.9 times the work of reading in order. It is done with three threads or more, for streams of 1 MiB and more that begin with codes of their own and unpack to at most 8 times their size, as photographs and maps do. There four threads take about half as long as one. Most screenshots gain too little, or lose. Interlaced pictures are always read in order, and so are files without `piEC` whose rows go to a sink.

## Colours and notes

Profiles, numbers for colours, Exif and XMP pass through the library as they are. (`extras.c`)

- They stand in front of the colours and pixels, so the first part of a file tells them. When reading, Exif and XMP may also stand behind the pixels.
- An ICC profile for RGB may not stand in a file of grey, so grey pictures are written by index then.
- If a chunk is there twice, the first one counts. Damaged ones, and those that break the rules, are as if they were not there. They never cost any pixels.
- What says what colours mean has to stand in front of the list of colours, even if the pixels do not need that list. Behind it, it is as if it were not there.
- The standard says which gamma and chromaticities sRGB has. The writer refuses others beside `sRGB`, and the reader leaves them out.
- Of Exif, a profile and XMP only the head is looked at. Exif needs its first 8 bytes, and a profile room for as many parts as it counts.
- A profile begins with its size, and unpacking stops as soon as there is more. Text stops at the limit of memory.
- When a file has several ways to say what its colours mean, all are given. The standard has an order: `cICP`, `iCCP`, `sRGB`, then `gAMA` and `cHRM`. `pagella_read_info` follows it, but does not unpack a profile, so that a damaged one counts there.

## Animations

The writer keeps the picture before, and codes the smallest rectangle around the pixels that differ from it. (`animation_out.c`)

- Pixels in the rectangle that stay as they were can be left out, as holes through which the old ones show. A frame is coded whole and with holes, and the smaller one is kept. Holes only work where all new pixels are opaque.
- All frames of a file have to be of one kind. Up to 256 colours in all go by index, one of them for the holes. Its place is kept from the second frame on, and a real colour gets it if no frame has holes and all others are taken. More colours take red, green and blue, with one colour that stands for a hole, and a picture that has that colour or an alpha takes red, green, blue and alpha. When a new picture needs a larger kind, the frames so far are played and written again. That happens at most twice.
- A picture like the one before makes that one last longer. A time that has no place in 16 bits of milliseconds is given in larger parts of a second, or goes on in a frame of one pixel that changes nothing.
- The first frame is also the picture for programs that know no animations.

The player draws on a canvas of its own with 8 or 16 bits a channel and gives the part that may have changed. (`player.c`)

- Colours are mixed as they stand in the file, like browsers do, and each sample is rounded once from the exact fraction. The standard advises to mix light instead, which would look different from everywhere else.
- The numbers of the chunks have to be in order, all frames have to be inside the picture, and there have to be as many as the file says. Everything else is damage. Frames before it are still given.
- Times are exact fractions of a millisecond, as far as 32 bits can name their parts, and are rounded where a frame ends, halves upwards. So they do not drift.
- The memory of a frame that is mixed, or of a place that comes back later, counts when that frame comes. A still picture takes no more than its canvas and what reading takes.

## Checks

`make -j8 check` builds the library four ways: plainly, with the address and undefined behaviour sanitizers, without vector code, and with the thread sanitizer. Each build

- reads random files from libpng, of all kinds of colour, depth, filter and interlacing, and compares every pixel with libpng;
- writes random pictures of 8 and of 16 bits with one thread and with several, compares the files, and reads them with libpng and by itself;
- reads files that follow the standards in ways that few programs write, with codes of any shape and parts that keep their promises or not, and compares pixels and verdict with libpng and zlib;
- reads files that were broken in many ways, most of them with checksums that were made right again;
- sends profiles and notes through files to libpng and back, and the other way round;
- writes animations and plays them, and plays others that were put together from frames of libpng, beside a plain drawing of what the standard says;
- writes rows from a function and gives rows to one, compares both with the ways through memory, and lets each call fail;
- reads large files of libpng on several threads and in order, whole and broken, and compares the pixels;
- lets each request for memory fail in turn, and counts what reading takes against its limit;
- tries single rules of the format with a file that is made for each of them.

`make -j8 check-landing` takes less than half a minute and is for every change: all test programs, the longest ones with fewer cases, in the build with the address and undefined behaviour sanitizers. What only the whole check finds are faults of the other three builds, such as in the code without vectors, differences between builds, races between threads, and rare cases.

All builds have to write the same bytes. `make fuzz` lets libFuzzer look for more, without checksums in its way, and checks that files read on several threads are the same as in order.

The checks on GitHub run all this with gcc and clang on x86-64 and ARM, and the tests without sanitizers on 32-bit x86 and macOS. The sums that the random test prints have to be the same on all of them. Once a day the fuzzer goes on from what it found before.

`make CC=aarch64-linux-gnu-gcc RUNNER=qemu-aarch64 test` runs the tests for another processor under an emulator. They also pass on s390x, where the highest byte of a number comes first, on ARMv7, with musl, and on Windows with MinGW.

## The tool

`pagella picture.png` (`tools/`) is a program of its own that uses the library like any other. It takes the pixels out of a file, or plays it, lets the library write them, and puts the other chunks of the old file around the new pixels, byte by byte.

- Chunks about colours come first and are always kept. The library is given the profile, so that greys are not written as colours or the other way round. If a broken one would not fit the new pixels, the file is left alone.
- Notes are kept, and so are unknown chunks whose names say that they may be copied. `sBIT` and `bKGD` are kept if the samples are written as before. All others are dropped and named.
- Animations of 16 bits are left alone, and so are those with a still picture beside them. The same holds if frames of at most 10 milliseconds would be joined with others, because browsers show such frames for longer.
- With `-r` the library takes its time, as described above for files that are read often.
- The new file is played beside the old one and compared. It is written beside its place, read back from there, and renamed.

`make check-tool` gives it files of all kinds, damaged ones, odd names and folders that it may not write to.
