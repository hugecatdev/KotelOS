#!/bin/sh
set -e
cd "$(dirname "$0")/.."

VER=6.6.32
CACHE=.cache
TC=$CACHE/i686-linux-musl-cross
SRC=$CACHE/linux-$VER
OUT=${1:-images/bzImage}

mkdir -p $CACHE
[ -x $TC/bin/i686-linux-musl-gcc ] || curl -fsSL https://musl.cc/i686-linux-musl-cross.tgz | tar -xz -C $CACHE
# дерево - архив ядра плюс все patches/linux/*.patch. Отпечаток набора патчей лежит в дереве; если
# набор другой (патч поправили, добавили, убрали), дерево распаковывается заново и патчи
# накладываются с нуля: на уже наложенный старый вариант патча новый не ляжет
SUM=$(cat patches/linux/*.patch | sha256sum | cut -d' ' -f1)
if [ -d $SRC ] && [ "$(cat $SRC/.kt-patches 2>/dev/null)" != "$SUM" ]; then
  echo "патчи ядра изменились - распаковываю $SRC заново"
  rm -rf $SRC
fi
if [ ! -d $SRC ]; then
  [ -f $CACHE/linux-$VER.tar.xz ] || curl -fsSL https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-$VER.tar.xz -o $CACHE/linux-$VER.tar.xz
  tar -xJf $CACHE/linux-$VER.tar.xz -C $CACHE
  for p in patches/linux/*.patch; do
    patch -d $SRC -p1 -s < $p
  done
  echo $SUM > $SRC/.kt-patches
fi

export PATH="$PWD/$TC/bin:$PATH"
K="make -C $SRC ARCH=x86 CROSS_COMPILE=i686-linux-musl- KBUILD_BUILD_USER=kotel KBUILD_BUILD_HOST=kotel"

cp config/linux.config $SRC/.config
$K olddefconfig > /dev/null
for v in $(sed -n 's/^CONFIG_\(NET_VENDOR_[A-Z0-9_]*\)=y/\1/p' $SRC/.config); do
  $SRC/scripts/config --file $SRC/.config --disable "$v"
done
# EXTRA_FRAGMENT=файл - ещё опции поверх config/kernel.fragment (проба цены, частное ядро)
for f in config/kernel.fragment $EXTRA_FRAGMENT; do
  sed -n 's/^\(# \)\{0,1\}CONFIG_\([A-Z0-9_]*\)[= ].*/\2/p' $f | while read -r k; do
    sed -i "/^\(# \)\{0,1\}CONFIG_$k[= ]/d" $SRC/.config
  done
  cat $f >> $SRC/.config
done
$K olddefconfig > /dev/null
# горячий код ядра страницами в начале текста (patches/linux/03-v86-hot-text.patch): раскладка -
# config/kernel-hot.txt (tests/kprof.py): «-» - новая страница, «объект:секция» - секция объекта
# из архивов ядра (вход в ядро, noinstr, asm), иначе - функция (секция .text.имя).
# KERNEL_HOT=файл - другая раскладка, KERNEL_HOT=/dev/null - без неё. Файл переписывается, только
# если изменился: иначе ядро каждый раз перелинковывается
HOT=$SRC/arch/x86/kernel/v86-hot.lds.h
sed -n -e '/^#/d' -e 's/^-$/\t\t. = ALIGN(0x1000);/p;t' -e 's/^\([^:]*\):\(.*\)$/\t\t*.a:*\1(\2)/p;t' \
  -e 's/.*/\t\t*(.text.&)/p' "${KERNEL_HOT:-config/kernel-hot.txt}" > $HOT.new
if cmp -s $HOT.new $HOT; then rm $HOT.new; else mv $HOT.new $HOT; fi
$K -j"$(nproc)" bzImage > $CACHE/kernel-build.log 2>&1 || { tail -30 $CACHE/kernel-build.log; exit 1; }

mkdir -p "$(dirname "$OUT")"
cp $SRC/arch/x86/boot/bzImage $OUT
cp $SRC/.config $CACHE/kernel.config
echo "bzImage -> $OUT ($(du -h $OUT | cut -f1))"
