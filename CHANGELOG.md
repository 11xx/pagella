# Changelog

The version follows the [PVP](https://pvp.haskell.org/): in `0.1.0` the first two numbers together are the major version.

## Unreleased

- Writes 8-bit pictures, with or without alpha and with red or blue first, as PNG with one default setting, on many threads. The file does not depend on how many.
- Reads all still PNG files, within a memory limit. Files that are broken, cut off or not supported give a status that says so.
- Reads its own files on many threads.
- Writes and gives back what a file says beside its pixels: ICC profiles, the other ways to say what colours mean, Exif, XMP, the density of the pixels, and the screen on which bright pictures were graded.
