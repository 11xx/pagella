#!/bin/sh
# check_install.sh folder make compiler: installs library and shared library there as a package would, and uses both.
set -eu
folder=$1
make=$2
cc=$3
mkdir -p "$folder"
folder=$(cd "$folder" && pwd)
$make --no-print-directory OUT="$folder/build" CC="$cc" PREFIX=/usr DESTDIR="$folder/root" install install-shared >/dev/null
root=$folder/root/usr
cat >"$folder/use.c" <<'END'
#include <stdio.h>
#include <pagella.h>

int main(void) {
    const uint8_t pixels[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    const pagella_picture picture = {.pixels = pixels, .stride = 6, .width = 2, .height = 2, .layout = PAGELLA_RGB};
    uint8_t *file;
    size_t size;
    const pagella_status status = pagella_write(&picture, NULL, &file, &size);
    puts(pagella_status_text(status));
    pagella_free(status == PAGELLA_OK ? file : NULL);
    return status == PAGELLA_OK ? 0 : 1;
}
END
export PKG_CONFIG_SYSROOT_DIR="$folder/root" PKG_CONFIG_LIBDIR="$root/lib/pkgconfig"
export PKG_CONFIG_ALLOW_SYSTEM_CFLAGS=1 PKG_CONFIG_ALLOW_SYSTEM_LIBS=1
$cc "$folder/use.c" $(pkg-config --cflags --libs pagella) -o "$folder/shared"
readelf -d "$folder/shared" | grep -q 'NEEDED.*libpagella\.so\.[0-9]*\.[0-9]*\]'
LD_LIBRARY_PATH=$root/lib "$folder/shared" >/dev/null
$cc "$folder/use.c" $(pkg-config --cflags pagella) "$root/lib/libpagella.a" -pthread -lm -o "$folder/static"
"$folder/static" >/dev/null

given=$(nm -D --defined-only "$root/lib/libpagella.so" | awk '{print $3}' | sort)
wanted=$(sed -n 's/^[a-z].*[ *]\(pagella_[a-z_]*\)(.*/\1/p' include/pagella.h | sort)
if [ "$given" != "$wanted" ]; then
    printf 'the shared library gives away\n%s\nand the header names\n%s\n' "$given" "$wanted"
    exit 1
fi
echo "both libraries can be installed and used"
