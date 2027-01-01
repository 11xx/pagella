# Changelog

The version follows the [PVP](https://pvp.haskell.org/): in `0.1.0` the first two numbers together are the major version.

## Unreleased

- Writes pictures of 8 and 16 bits a channel, in colour or grey, with or without alpha and with red or blue first, as PNG with one default setting, on many threads. The file does not depend on how many.
- Weighs what every copy costs against the bytes that it replaces, in one pass. Screens take a tenth less than with libpng at its usual level.
- Tries rows with and without filters where it is not plain to see which are smaller, for grey pictures as well.
- Has one setting, for files that are read far more often than written, that takes many times longer and makes them smaller.
- Leaves out the list of colours where a small file is shorter without it, and the codes of a block where others are shorter.
- Leaves out what the pixels do not need: an alpha that is full everywhere or says no more than which colour is clear, colours where all is grey, and the lower 8 of 16 bits when they repeat the upper ones.
- Writes a picture whose rows come from a function to a sink, and gives the rows of a file to one, in the same memory however long the page is.
- Reads a rectangle of a picture without the rows below it, so that the top of a long page is there at once.
- Writes animations picture by picture and finds what changed in each. Plays those of all programs, as full pictures with their times.
- Reads all PNG files, within a memory limit, into the same layouts. Files that are broken, cut off or not supported give a status that says so, but small faults that leave the pixels alone are forgiven.
- Refuses files that end within their pixels, even if only a checksum is missing, and animations with more frames than they say.
- Reads its own files on many threads, and screenshots of Apple's systems on as many as the file has bands, which are two.
- Reads large photographs of other programs on several threads, too.
- Refuses to write a gamma or chromaticities that contradict sRGB, and Exif and profiles that are plainly cut short. When reading, it leaves them out.
- Writes and gives back what a file says beside its pixels: ICC profiles, the other ways to say what colours mean, Exif, XMP, the density of the pixels, and the screen on which bright pictures were graded.
- Reads with vector code on 64-bit ARM as well as on x86 processors with AVX2.
- `make tool` builds `pagella`, which makes PNG files smaller from the command line, also those of 16 bits, in grey and with animations. It keeps colours and notes, reads each file back, and replaces nothing unasked.
- `make shared` and `make install-shared` give a shared library with only the public names.
- Writes the same files on x86-64, 32-bit x86, ARM, machines with the highest byte first, and Windows.
