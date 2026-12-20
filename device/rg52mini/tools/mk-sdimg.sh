#!/bin/bash
# Собирает полный образ SD-карты с GammaOS Core.
#
#   mk-sdimg.sh [system.img] [выход.img]
#
# По умолчанию берёт свежий system.img из out/home/build-output и кладёт
# результат в /home/mamaich/rg52/gamma/out/.
#
# Образ собирается с нуля, только из репозитория и своих сборок. Раньше голова
# (секторы 0..237567) и vendor брались побайтно из рабочего образа SyachOS
# (SyachOS-RG52Mini-V1.0.317m6.3.img); всё, что оттуда было нужно, теперь
# лежит в device/rg52mini/boot и ddr, а скрипт раскладывает это так же:
#
#   GPT                 — sgdisk; у p1..p3 те же границы, имена, GUID и флаг
#                         загрузочности p3 (по нему u-boot ищет extlinux), что
#                         в эталоне; имя dArkOS_Fat оставлено намеренно
#   сектор 64..2111     — idbloader: SPL и блоб DDR, ddr/emmc-idblock-stock.bin
#                         (побайтно тот же, что был в эталоне)
#   сектор 7168..7679   — хранилище vendor Rockchip, boot/vendor-storage.bin:
#                         серийный номер и прочее из образа SyachOS, как было
#   uboot   (p1)        — своя сборка u-boot
#   resource (p2)       — нули, в эталоне он тоже был пуст
#   dArkOS_Fat (p3)     — FAT32: своё ядро и логотип, своя extlinux.conf,
#                         дерево, initrd и картинки заряда из boot/
#   system  (p4)        — собранный GSI
#   vendor  (p5)        — boot/vendor.img.xz (vendor Android 13 из эталона),
#                         с правками ниже
#   cache, metadata     — пустые ext4
#   misc                — нули
#   userdata            — оставлен пустым: init сам отформатирует его с теми
#                         параметрами, которых хочет Android 14, а служба
#                         rg52-resize растянет раздел на всю карту
#
# Разделы обязаны называться ровно так же, как в оригинале: fstab обращается
# к ним через /dev/block/by-name, а обновление по воздуху пишет разделы по
# имени - на уже установленных картах они называются так.

set -euo pipefail

# Ядро и модули aic8800 берём из своей сборки, а не из эталонного образа.
# Эталон даёт загрузочный FAT и vendor побайтно, и там лежит ядро прошлого
# поколения. Если его не подменить, получится образ, где система собрана под
# уплотняющий сборщик мусора (ro.dalvik.vm.enable_uffd_gc=true), а ядро без
# CONFIG_USERFAULTFD — ART откатится на копирующий, это разойдётся с
# загрузочным образом, и boot classpath будет пересобираться при каждой
# холодной загрузке.
#
# Модули — та же история, только хуже: CONFIG_USERFAULTFD меняет разметку
# struct vm_area_struct, ядро собрано с modversions, и старые aic8800_*.ko с
# новым ядром просто не загрузятся. На свежей установке это означает отсутствие
# Wi-Fi и Bluetooth.
#
# Ядра нет - образ не собирается (подменить нечем). Модулей нет - в vendor
# остаются модули из эталона, и скрипт громко об этом говорит.
KERNELDIR=${KERNELDIR:-/home/mamaich/rg52/out-kernel-uffd}

# Пользовательская часть драйвера Mali. В vendor от Android 13 лежит
# g7p1-01bet0 — версия, в которой две функции резервируют по 192 КБ стека
# одним кадром. Игры, дающие потоку отрисовки 128 КБ (Shantae and the Seven
# Sirens, например), падают на ней с переполнением стека.
#
# Подменяем на g25p0-00eac0 из прошивки KickPi K3B под Android 14: функций с
# таким кадром там нет вовсе, а главное — это ровно та версия, что у ядерной
# половины драйвера в нашем ядре (MALI_RELEASE_NAME = g25p0-00eac0).
#
# Новый блоб тянет две библиотеки AIDL, которых в vendor от Android 13 нет, и
# нужны обе разрядности: с одними 64-битными система встаёт на
# zygote_secondary. Берутся они из apex VNDK самой системы — версии совпадают,
# потому что GSI у нас Android 14.
#
# Каталог: lib64/ и lib/ с libGLES_mali.so и обеими библиотеками.
# Нет каталога — остаётся драйвер из эталона, о чём скрипт скажет вслух.
#
# Одного драйвера мало. Начиная с этой версии он строит список конфигураций EGL
# не сам, а по свойствам ro.vendor.arm.egl.configs.*, которые должен задавать
# vendor. В нашем от Android 13 их нет, и драйвер остаётся без описания
# форматов: HWUI в каждом приложении жалуется «Device claims wide gamut support,
# cannot find matching config», а Minecraft падает на старте - поток отрисовки
# бросает необработанное исключение через 200 мс после инициализации графики.
# Поэтому ниже в /vendor/build.prop дописывается device/rg52mini/mali-g25p0.prop.
MALIDIR=${MALIDIR:-/home/mamaich/rg52/out-mali-g25p0}

# u-boot из своей сборки. Раздел p1 — это ровно uboot.img, FIT с u-boot и
# trust, 4 МиБ в обрез. Без него образ не собирается: эталонного загрузчика,
# на который можно было бы откатиться, больше нет.
#
# idbloader (RKNS с сектора 64) — SPL и блоб инициализации DDR из эталона,
# частота памяти стоковая. Разгон до 928 МГц на карту не ставится, см.
# doc/rg52mini/04-частота-памяти.md.
UBOOTDIR=${UBOOTDIR:-/home/mamaich/rg52/u-boot-rg52}
TREE=/home/mamaich/rg52/GammaOSNext-RG52mini
BOOTDIR=$TREE/device/rg52mini/boot
IDBLOCK=$TREE/device/rg52mini/ddr/emmc-idblock-stock.bin
WORK=/home/mamaich/rg52/gamma
OUTDIR=$WORK/out

# publish() — копия готового образа в T:\Dump\RG52Mini\GammaOSNext\img со сверкой
. "$WORK/scripts/publish-img.sh"

SYSIMG=${1:-}
if [ -z "$SYSIMG" ]; then
    SYSIMG=$(ls -t "$TREE"/out/home/build-output/*.img 2>/dev/null | head -1 || true)
fi
[ -n "$SYSIMG" ] && [ -f "$SYSIMG" ] || { echo "не найден system.img (укажи первым аргументом)" >&2; exit 1; }
# initrd: урезанный initrd.zst (шаг K2), если он есть, иначе прежний initrd.gz.
# В initrd.gz из эталона 347 модулей чужого ядра 5.10.107 - 82 МБ из 122 МБ
# распакованного. С нашим ядром 5.10.226 ни один из них не грузится (загружены
# только aic8800 из vendor), а u-boot читает их с карты и ядро распаковывает на
# каждой загрузке: около 4,2 с. В initrd.zst те же 569 файлов побайтно, без
# модулей, сжато zstd (CONFIG_RD_ZSTD=y): 10,9 МБ вместо 44 МБ на карте.
INITRD=initrd.zst
[ -f "$BOOTDIR/$INITRD" ] || INITRD=initrd.gz

# Всё, без чего карта не загрузится: замены из эталона больше нет.
for f in "$IDBLOCK" "$BOOTDIR/vendor-storage.bin" "$BOOTDIR/vendor.img.xz" \
         "$BOOTDIR/rk3562-rg52mini.dtb" "$BOOTDIR/$INITRD" \
         "$UBOOTDIR/uboot.img" "$KERNELDIR/Image"; do
    [ -f "$f" ] || { echo "не найден $f" >&2; exit 1; }
done
# initrd.gz и vendor.img.xz лежат в git LFS: без git lfs pull на их месте
# текстовые заглушки по сотне байт, и карта не загрузится.
if [ "$(stat -c %s "$BOOTDIR/$INITRD")" -lt 1048576 ] ||
   [ "$(stat -c %s "$BOOTDIR/vendor.img.xz")" -lt 1048576 ]; then
    echo "в $BOOTDIR заглушки git LFS вместо файлов - сделай git lfs pull" >&2
    exit 1
fi

# /cache - на первом этапе загрузки, как /metadata: тогда init сам поднимает поверх
# /system и /vendor overlay `adb remount` из /cache/overlay. Правится копия initrd
# (строка /cache в обоих fstab.rk30board), сам boot/initrd.zst не трогается; остальные
# файлы initrd побайтно те же (tools/initrd-fstab.py).
INITRD_SRC="$BOOTDIR/$INITRD"
if [ "$INITRD" = initrd.zst ]; then
    INITRD_TMP=$(mktemp -d)
    trap 'rm -rf "${INITRD_TMP:-}"' EXIT
    python3 -I "$TREE/device/rg52mini/tools/initrd-fstab.py" "$BOOTDIR/$INITRD" "$INITRD_TMP/$INITRD" ||
        { echo "initrd не поправлен" >&2; exit 1; }
    INITRD_SRC="$INITRD_TMP/$INITRD"
fi

mkdir -p "$OUTDIR"
OUT=${2:-$OUTDIR/GammaOSCore-RG52Mini-$(date +%Y%m%d-%H%M).img}

# --- геометрия, всё в секторах по 512 байт ---
HEAD=237568                      # конец p3 + выравнивание, начало system
VENDOR_SECTORS=521576            # как в оригинале, чтобы образ vendor лёг байт в байт
CACHE_SECTORS=786432             # 384 МиБ
META_SECTORS=32768               # 16 МиБ
MISC_SECTORS=8192                # 4 МиБ
DATA_SECTORS=2097152             # 1 ГиБ, дальше растёт на первой загрузке
ALIGN=2048                       # 1 МиБ

align_up() { echo $(( ( ($1) + ALIGN - 1 ) / ALIGN * ALIGN )); }

SYSBYTES=$(stat -c %s "$SYSIMG")

# Размер раздела system намеренно постоянный, а не по содержимому. Обновление по
# воздуху пишет в раздел целую файловую систему: если раздел на карте окажется
# хоть на блок меньше записываемой ФС, ext4 отказывается её монтировать —
#
#     EXT4-fs (mmcblk1p4): bad geometry: block count 768484 exceeds size of
#                          device (763136 blocks)
#
# init не может смонтировать /system, вызывает InitFatalReboot, устройство уходит
# в режим loader, u-boot отказывается прошивать SD и валится в bootrom — петля,
# из которой выводит только перезапись карты. Ровно это и случилось 24.09.2026:
# раздел считался по содержимому, урезанный roms.tar.zst сжал его на 21 МБ, и
# следующее обновление перестало влезать. Постоянный размер означает, что разметка
# у всех сборок одна, и любое обновление в неё войдёт.
SYS_SECTORS=6963200              # 3400 МиБ, менять только вместе с отказом от OTA
SYSNEED=$(( (SYSBYTES + 511) / 512 ))
if [ "$SYSNEED" -gt "$SYS_SECTORS" ]; then
    echo "system.img ($(( SYSBYTES / 1048576 )) МиБ) не влезает в раздел ($(( SYS_SECTORS / 2048 )) МиБ)." >&2
    echo "Увеличивать SYS_SECTORS можно, но обновление по воздуху на карты прежних" >&2
    echo "сборок после этого не встанет — им понадобится перезапись карты." >&2
    exit 1
fi

P4=$HEAD
P4E=$(( P4 + SYS_SECTORS - 1 ))
P5=$(align_up $(( P4E + 1 )));  P5E=$(( P5 + VENDOR_SECTORS - 1 ))
P6=$(align_up $(( P5E + 1 )));  P6E=$(( P6 + CACHE_SECTORS - 1 ))
P7=$(align_up $(( P6E + 1 )));  P7E=$(( P7 + META_SECTORS - 1 ))
P8=$(align_up $(( P7E + 1 )));  P8E=$(( P8 + MISC_SECTORS - 1 ))
P9=$(align_up $(( P8E + 1 )));  P9E=$(( P9 + DATA_SECTORS - 1 ))
TOTAL=$(( P9E + 1 + 34 ))        # место под резервную копию GPT

echo "system.img: $SYSIMG ($(( SYSBYTES / 1024 / 1024 )) МиБ)"
echo "раздел system: $(( SYS_SECTORS / 2048 )) МиБ постоянно, запас $(( (SYS_SECTORS - SYSNEED) / 2048 )) МиБ"
echo "выход:      $OUT ($(( TOTAL * 512 / 1024 / 1024 )) МиБ)"
echo

# --- пустой образ и таблица разделов ---
# p1..p3 с границами, именами и GUID эталона. Флаг 2 у p3 (legacy BIOS
# bootable, в GPT атрибут 0x4) обязателен: u-boot ищет extlinux.conf только на
# разделе с этим флагом. GUID оставлены прежними на всякий случай: так разметка
# головы совпадает с картами, которые уже на руках.
echo "== пустой образ, GPT"
rm -f "$OUT"
truncate -s $(( TOTAL * 512 )) "$OUT"
sgdisk --zap-all "$OUT" > /dev/null 2>&1 || true
sgdisk --clear --disk-guid=B2CFCE89-98F6-485F-81A6-3AE5E64FEC4B \
  --new=1:16384:24575  --change-name=1:uboot      --typecode=1:8300 \
      --partition-guid=1:01EB8129-A0CB-4ECA-8981-772A60D8BCA2 \
  --new=2:24576:32767  --change-name=2:resource   --typecode=2:8300 \
      --partition-guid=2:8716794A-36EA-429B-8B42-D23F9A8A35E3 \
  --new=3:32768:235519 --change-name=3:dArkOS_Fat --typecode=3:8300 \
      --partition-guid=3:DA99877B-92AC-4741-9702-68B6A44F2A05 \
      --attributes=3:set:2 \
  --new=4:$P4:$P4E --change-name=4:system   --typecode=4:8300 \
  --new=5:$P5:$P5E --change-name=5:vendor   --typecode=5:8300 \
  --new=6:$P6:$P6E --change-name=6:cache    --typecode=6:8300 \
  --new=7:$P7:$P7E --change-name=7:metadata --typecode=7:8300 \
  --new=8:$P8:$P8E --change-name=8:misc     --typecode=8:8300 \
  --new=9:$P9:$P9E --change-name=9:userdata --typecode=9:8300 \
  "$OUT" > /dev/null
sgdisk --print "$OUT" | tail -12

# --- заливка разделов ---
LOOP=$(sudo losetup -P -f --show "$OUT")
trap 'sudo losetup -d "$LOOP" 2>/dev/null || true; rm -rf "${INITRD_TMP:-}"' EXIT
echo "== loop $LOOP"

# --- до первого раздела: idbloader и хранилище vendor ---
# Пишем в сам файл образа, мимо loop: это не разделы.
echo "== idbloader (сектор 64) и хранилище vendor (сектор 7168)"
dd if="$IDBLOCK" of="$OUT" bs=512 seek=64 conv=notrunc status=none
dd if="$BOOTDIR/vendor-storage.bin" of="$OUT" bs=512 seek=7168 conv=notrunc status=none

echo "== system"
sudo dd if="$SYSIMG" of="${LOOP}p4" bs=4M status=none conv=fsync
echo "== vendor"
xz -dc "$BOOTDIR/vendor.img.xz" | sudo dd of="${LOOP}p5" bs=4M iflag=fullblock status=none conv=fsync

# --- u-boot из своей сборки ---
echo "== загрузчик"
UB="$UBOOTDIR/uboot.img"
UBBYTES=$(stat -c %s "$UB")
P1BYTES=$(( $(sudo blockdev --getsz "${LOOP}p1") * 512 ))
if [ "$UBBYTES" -gt "$P1BYTES" ]; then
    echo "uboot.img $UBBYTES байт не влезает в p1 ($P1BYTES)" >&2
    exit 1
fi
sudo dd if="$UB" of="${LOOP}p1" bs=1M status=none conv=fsync
echo "   u-boot из своей сборки: $UBBYTES байт"

# --- загрузочный FAT ---
# Параметры как у эталонного: FAT32, кластер 512 байт, 32 резервных сектора,
# серийный номер A96B-415C (UUID раздела, который видит Android). Ядро,
# логотип и extlinux.conf кладутся ниже; здесь - то, что от эталона.
echo "== загрузочный FAT"
sudo mkfs.vfat -F 32 -s 1 -S 512 -R 32 -f 2 -i A96B415C -h 32768 "${LOOP}p3" > /dev/null
sudo mkdir -p /mnt/imgboot && sudo mount "${LOOP}p3" /mnt/imgboot
sudo mkdir -p /mnt/imgboot/extlinux
echo "   initrd: $INITRD ($(stat -c %s "$INITRD_SRC") байт)"
sudo cp "$INITRD_SRC" /mnt/imgboot/$INITRD
for f in rk3562-rg52mini.dtb battery_0.bmp battery_1.bmp battery_2.bmp \
         battery_3.bmp battery_4.bmp battery_5.bmp battery_fail.bmp; do
    sudo cp "$BOOTDIR/$f" /mnt/imgboot/$f
done
sudo umount /mnt/imgboot

# --- убираем из vendor лаунчер Android 13 ---
# /vendor/app/syach1Home регистрируется как HOME и перехватывает экран: система
# грузится полностью, но показывает «starting SyachOS / Please wait» вместо
# оболочки GammaOS.
#
# Вместе с ним обязательно убрать syach1_validator: этот скрипт сверяет SHA-256
# апк и при несовпадении (в том числе если апк просто нет) **перезагружает
# устройство**, до трёх раз подряд. Удалить лаунчер и оставить сторожа — значит
# получить цикл перезагрузок.
echo "== правлю vendor"
sudo mkdir -p /mnt/imgven && sudo mount "${LOOP}p5" /mnt/imgven

# fstab в vendor: полные пути к разделам, как в fstab из initrd. В vendor от Android 13
# system, vendor и odm записаны короткими именами; загрузке это не мешает (первый этап
# init берёт fstab из initrd), но `adb remount` открывает устройство по имени из этого
# fstab, получал каталог /system вместо раздела, не видел у system признака
# shared_blocks и не ставил overlay - remount падал на «Read-only file system».
sudo sed -i -E 's#^(system|vendor|odm)([[:space:]])#/dev/block/by-name/\1\2#' /mnt/imgven/etc/fstab.rk30board
echo "   fstab: полные пути у $(grep -c '^/dev/block/by-name/\(system\|vendor\|odm\) ' /mnt/imgven/etc/fstab.rk30board) строк system/vendor/odm"

# flydigi-mouse и flydigi-triggers — поддержка внешних геймпадов Flydigi. Обе
# службы безусловно создают постоянные виртуальные устройства, и мышиное из них
# имеет класс CURSOR. Android показывает курсор всё время, пока в системе есть
# хоть одно такое устройство, так что без этого курсор висит поверх интерфейса
# всегда, сколько ни правь rgp2pad. Flydigi здесь не нужен.
# Камеры в устройстве нет вовсе (dumpsys media.camera: Number of camera devices: 0),
# а vendor поднимает под неё HAL и объявляет возможности camera/autofocus/front —
# приложения считают, что камера есть. Вместе с cameraserver из GSI это около
# 21 МБ впустую.
#
# DRM для платного видео (widevine, clearkey, cas) на устройстве, где интернет
# нужен только для загрузки ROM-ов, не нужен.
#
# rgp2pad отключается: его место занимает штатный gammapad из GammaOS. Сам
# двоичный файл остаётся — если понадобится откатиться, его можно запустить
# руками: /vendor/bin/rgp2pad &
for p in app/syach1Home etc/init/syach1_validator.rc bin/syach1_validator.sh \
         etc/init/flydigi-mouse.rc etc/init/flydigi-reorder.rc \
         bin/flydigi-mouse bin/flydigi-triggers bin/flydigi-reorder \
         etc/init/android.hardware.camera.provider@2.4-service.rc \
         etc/permissions/android.hardware.camera.xml \
         etc/permissions/android.hardware.camera.autofocus.xml \
         etc/permissions/android.hardware.camera.front.xml \
         etc/init/android.hardware.drm-service.widevine.rc \
         etc/init/android.hardware.drm-service.clearkey.rc \
         etc/init/android.hardware.cas@1.2-service.rc \
         etc/init/rgp2pad.rc; do
    if [ -e "/mnt/imgven/$p" ]; then
        sudo rm -rf "/mnt/imgven/$p"
        echo "   удалено: /vendor/$p"
    fi
done

# rgp2pad своей сборки: создаёт виртуальную мышь только на время включённого
# режима (аккорд L3+R3) и уничтожает её при выключении — иначе курсор с экрана
# не уходит. Исходники в T:\Dump\RG52Mini\android\rgp2pad2.
RGP=/mnt/t/Dump/RG52Mini/android/rgp2pad2/out/rgp2pad2
if [ -f "$RGP" ] && [ -f /mnt/imgven/bin/rgp2pad ]; then
    sudo cp -f "$RGP" /mnt/imgven/bin/rgp2pad
    sudo chmod 755 /mnt/imgven/bin/rgp2pad
    echo "   заменён: /vendor/bin/rgp2pad ($(stat -c %s "$RGP") байт)"
fi

# Эквалайзер HAL Rockchip (rk_effect, libRK_AudioProcess.so) отключается: файл
# параметров переименовывается, и без него HAL эффект не создаёт ("param ... do
# not exist, effect created fail"). Причина - падение HAL при каждом закрытии
# выходного потока, то есть при подключении и отключении HDMI:
# adev_close_output_stream -> rk_effect_destory выгружает библиотеку эффекта,
# пока поток writer ещё в ней, SIGSEGV. Audioserver перезапускается, и Android
# после этого может потерять состояние "HDMI подключён" - звук остаётся в
# динамике. Падает и HAL Doogee 2024 года, и с файлом параметров Doogee, а без
# эффекта ни одного падения. Эквалайзер действовал на все выходы HAL, в том
# числе на динамик; GammaEQ работает выше, в Android, и это его не касается.
for f in /mnt/imgven/etc/Para_*Hz_*ch.bin; do
    [ -f "$f" ] || continue
    sudo mv "$f" "$f.off"
    echo "   эквалайзер HAL отключён: /vendor/etc/$(basename "$f") -> .off"
done

sync
# --- драйвер Mali посвежее ---
for abi in lib64 lib; do
    for f in libGLES_mali.so \
             android.hardware.graphics.allocator-V2-ndk.so \
             android.hardware.graphics.common-V4-ndk.so; do
        src="$MALIDIR/$abi/$f"
        [ -f "$src" ] || { echo "   !! нет $src"; continue; }
        case "$f" in
            libGLES_mali.so) dst=/mnt/imgven/$abi/egl/$f ;;
            *)               dst=/mnt/imgven/$abi/$f ;;
        esac
        sudo cp "$src" "$dst"
        sudo chmod 644 "$dst"
        sudo chcon u:object_r:same_process_hal_file:s0 "$dst" 2>/dev/null || true
        echo "   Mali: /vendor/$abi/${dst#/mnt/imgven/$abi/} ($(stat -c %s "$src") байт)"
    done
done

# --- свойства ARM для драйвера Mali ---
# ro.vendor.* может задавать только раздел vendor, поэтому дописываем в его
# build.prop. Без них новый драйвер остаётся без конфигураций EGL, см. выше.
PROPS=${PROPS:-$TREE/device/rg52mini/mali-g25p0.prop}
if [ -f "$PROPS" ] && [ -f "$MALIDIR/lib64/libGLES_mali.so" ]; then
    if sudo grep -q "^ro.vendor.arm.egl.configs" /mnt/imgven/build.prop 2>/dev/null; then
        echo "   свойства ARM уже есть в vendor, не дублирую"
    else
        sudo tee -a /mnt/imgven/build.prop > /dev/null <<'EOPROP'

# --- свойства ARM для драйвера Mali g25p0, см. device/rg52mini/mali-g25p0.prop ---
EOPROP
        sudo sh -c "grep '^ro.vendor.arm' '$PROPS' >> /mnt/imgven/build.prop"
        echo "   свойства ARM: $(grep -c '^ro.vendor.arm' "$PROPS") строк в /vendor/build.prop"
    fi
else
    [ -f "$PROPS" ] || echo "   !! нет $PROPS — новый драйвер останется без конфигураций EGL"
fi

# --- версия Vulkan, которую объявляет система ---
# В vendor от Android 13 старший признак android.hardware.vulkan.version - 1.1
# (4198400), под прежний драйвер. g25p0 отдаёт Vulkan 1.3.283 (conformance
# 1.3.2.8), но приложения, которые сверяют версию по PackageManager, а не по
# самому драйверу, видят 1.1 и от драйвера отказываются. Так делает Takedawn:
# «The game needs Vulkan 1.3» при драйвере 1.3. Признак 1.3 (4206592) кладём
# рядом: из нескольких объявлений одного признака система берёт старшую версию.
# Только вместе с новым драйвером - со старым это была бы неправда.
VK13=$TREE/frameworks/native/data/etc/android.hardware.vulkan.version-1_3.xml
if [ -f "$MALIDIR/lib64/libGLES_mali.so" ] && [ -f "$VK13" ]; then
    sudo cp -f "$VK13" /mnt/imgven/etc/permissions/android.hardware.vulkan.version-1_3.xml
    sudo chmod 644 /mnt/imgven/etc/permissions/android.hardware.vulkan.version-1_3.xml
    sudo chcon u:object_r:vendor_configs_file:s0         /mnt/imgven/etc/permissions/android.hardware.vulkan.version-1_3.xml 2>/dev/null || true
    echo "   Vulkan: признак android.hardware.vulkan.version 1.3 в /vendor/etc/permissions"
fi

# --- кривая громкости динамика ---
# ЦАП кодека в Android стоит около -1 дБ (в dArkOS -20 дБ), и первый шаг громкости
# по кривой vendor (-45 дБ) был примерно на 20 дБ громче самого тихого шага dArkOS
# (замечание владельца 20.12.2026). Своя кривая MUSIC для динамика: шаг 1 из 25 =
# -65 дБ, ровно по 3,5 дБ до шага 16, выше - как у vendor. Файл целиком из vendor
# Android 13 с одной правкой, см. комментарий в нём. audio_policy_configuration.xml
# подключает его через xi:include, audioserver читает его при старте.
VOLXML=$TREE/device/rg52mini/audio_policy_volumes_drc.xml
if [ -f "$VOLXML" ] && [ -f /mnt/imgven/etc/audio_policy_volumes_drc.xml ]; then
    sudo cp -f "$VOLXML" /mnt/imgven/etc/audio_policy_volumes_drc.xml
    sudo chmod 644 /mnt/imgven/etc/audio_policy_volumes_drc.xml
    sudo chcon u:object_r:vendor_configs_file:s0 /mnt/imgven/etc/audio_policy_volumes_drc.xml 2>/dev/null || true
    echo "   громкость: своя кривая динамика в /vendor/etc/audio_policy_volumes_drc.xml"
else
    echo "   !! кривая громкости динамика не подложена (нет $VOLXML или файла в vendor)"
fi

# --- выбор драйвера Wi-Fi из своей сборки ---
# Скрипт приехал в vendor от Android 13 и ждал появления интерфейса вслепую -
# до четырёх секунд. На ревизии B, то есть у большинства, эти секунды чистая
# потеря, и не безобидная: прошивка AIC8800 поднимается ещё около девяти секунд
# после insmod, а Android начинает подключаться, как только видит wlan0.
# Задержка сдвигала готовность прошивки ровно в тот момент, когда каркас уже
# пробует связаться, и попытка отбивалась изнутри драйвера с кодом 30, после
# которого Android ждёт пять минут. Столько устройство и оставалось без сети
# после каждой загрузки.
#
# Наш вариант ждёт только если rk915 значится в /proc/modules, то есть если есть
# чего ждать. Разбор - в doc/rg52mini/02-план.md.
WPICK=${WPICK:-$TREE/device/rg52mini/wifi_pick.sh}
if [ -f "$WPICK" ] && [ -f /mnt/imgven/bin/wifi_pick.sh ]; then
    sudo cp -f "$WPICK" /mnt/imgven/bin/wifi_pick.sh
    sudo chmod 755 /mnt/imgven/bin/wifi_pick.sh
    echo "   выбор Wi-Fi: /vendor/bin/wifi_pick.sh из своей сборки ($(stat -c %s "$WPICK") байт)"
else
    [ -f "$WPICK" ] || echo "   !! нет $WPICK — останется скрипт из эталона, с ожиданием вслепую"
fi

# --- модули Wi-Fi из своей сборки ---
# rk915.ko здесь не для галочки. Плата ревизии A несёт RK915 вместо AIC8800D80,
# оба чипа сидят на одном слоте SDIO и делят вывод питания, поэтому vendor
# грузит их по факту железа: сперва rk915 из init.insmod.cfg, и только если
# интерфейс не появился - aic8800 из /vendor/bin/wifi_pick.sh. Модуль из эталона
# с нашим ядром не грузится (modversions), интерфейс не появляется, дальше
# грузится aic8800, не находит своего чипа и гасит питание шины: на ревизии A
# Wi-Fi нет вовсе, и молча - в logcat ровно та же строка, что при исправной
# работе на ревизии B.
for m in aic8800_bsp.ko aic8800_fdrv.ko rk915.ko; do
    if [ -f "$KERNELDIR/$m" ]; then
        sudo cp "$KERNELDIR/$m" /mnt/imgven/lib/modules/"$m"
        sudo chmod 644 /mnt/imgven/lib/modules/"$m"
        echo "   модуль из своей сборки: /vendor/lib/modules/$m ($(stat -c %s "$KERNELDIR/$m") байт)"
    else
        echo "   !! нет $KERNELDIR/$m — в образе останется модуль из эталона"
    fi
done

# --- прошивки USB-донглов Bluetooth Realtek ---
# На ревизии A своего Bluetooth нет, остаётся донгл по USB. btusb поднимает
# Realtek только с прошивкой, а ищет её ядро лишь в firmware_class.path
# (/vendor/lib/firmware, см. APPEND ниже): такой папки в vendor от Android 13
# нет, а запасного пути через ueventd у ядра нет. Что и почему лежит в
# device/rg52mini/firmware - в README.md там же.
BTFW=$TREE/device/rg52mini/firmware/rtl_bt
if [ -d "$BTFW" ]; then
    sudo mkdir -p /mnt/imgven/lib/firmware/rtl_bt
    sudo cp "$BTFW"/*.bin /mnt/imgven/lib/firmware/rtl_bt/
    sudo chmod 755 /mnt/imgven/lib/firmware /mnt/imgven/lib/firmware/rtl_bt
    sudo chmod 644 /mnt/imgven/lib/firmware/rtl_bt/*.bin
    sudo chcon -R u:object_r:vendor_file:s0 /mnt/imgven/lib/firmware 2>/dev/null || true
    echo "   прошивки Bluetooth Realtek: /vendor/lib/firmware/rtl_bt ($(ls "$BTFW"/*.bin | wc -l) файлов)"
else
    echo "   !! нет $BTFW — донглы Bluetooth Realtek останутся без прошивки"
fi

# --- HAL питания: тепловая защита остаётся включённой во время ввода ---
# android.hardware.power-service.rockchip (v12.0) на каждое событие ввода
# (Boost::INTERACTION, не чаще раза в 100 мс) заводит сессию на секунду и в её
# начале пишет «disabled» в /sys/class/thermal/thermal_zone0/mode, а «enabled» -
# только после секунды без ввода. Пока игрок жмёт кнопки, ядро за температурой
# не следит вовсе: не работают ни power_allocator на 75/85 °C, ни критическая
# точка 115 °C, остаётся один аппаратный сброс при 120 °C. Хватает и дрожания
# стика: в простое защита была выключена 4-9 % времени. Сам Rockchip в
# следующей версии HAL (v13, исходники KickPi) эту запись убрал.
#
# Оба вызова записи - по 0x8a40 («disabled») и по 0x8d14 («enabled») -
# заменяются на NOP, их результат там не используется. Прижим частоты CPU к
# потолку на время ввода (scaling_min_freq) остаётся как был. Правится только
# та сборка HAL, которую разбирали: сверка sha256 до и после.
PWR=/mnt/imgven/bin/hw/android.hardware.power-service.rockchip
PWR_SHA_ORIG=024f89dbf27b33509459aee2269aec401c01e8aaccfbee5a65febaa29298949f
PWR_SHA_NEW=67af061e3d9b3bcacd106e923637622c9d8362571c26935066899d5930e5fc03
if [ -f "$PWR" ]; then
    case "$(sha256sum "$PWR" | cut -d' ' -f1)" in
        "$PWR_SHA_ORIG")
            for off in 0x8a40 0x8d14; do
                printf '\x1f\x20\x03\xd5' | sudo dd of="$PWR" bs=1 seek=$((off)) count=4 conv=notrunc status=none
            done
            if [ "$(sha256sum "$PWR" | cut -d' ' -f1)" != "$PWR_SHA_NEW" ]; then
                echo "!! HAL питания после правки не совпал с ожидаемым" >&2
                exit 1
            fi
            echo "   HAL питания: запись в thermal_zone0/mode убрана" ;;
        "$PWR_SHA_NEW")
            echo "   HAL питания уже исправлен" ;;
        *)
            echo "   !! HAL питания незнакомой сборки - не правлю" ;;
    esac
fi

# --- готовая политика SELinux ---
# В vendor от Android 13 нет precompiled_sepolicy, и init на каждой загрузке
# компилирует политику из CIL сам - однопоточным secilc, 3,3 с на критическом
# пути до запуска zygote. Здесь она компилируется тем же secilc и с теми же
# аргументами, что у init (system/core/init/selinux.cpp, OpenSplitPolicy), из
# файлов того самого system, который ложится на карту. Результат побайтно тот
# же, что получает init: сверено на устройстве, sha256 совпал.
#
# Рядом кладутся копии трёх хэшей из system. init берёт готовую политику, только
# если все три совпадают, иначе компилирует сам, как раньше - так что пакет с
# одним system без vendor ничего не сломает. Чего init не сверяет - это CIL
# самого vendor, но готовый файл и так пересобирается при каждой сборке образа.
SECILC=$TREE/out/host/linux-x86/bin/secilc
SEPOL_VER=30    # SEPOLICY_VERSION из system/core/init/Android.bp
if [ -x "$SECILC" ]; then
    sudo mkdir -p /mnt/imgsys && sudo mount -o ro "${LOOP}p4" /mnt/imgsys
    SR=/mnt/imgsys/system    # GSI устроен как system-as-root
    VSEL=/mnt/imgven/etc/selinux
    V=$(cat "$VSEL/plat_sepolicy_vers.txt")
    SEPOL_ARGS=("$SR/etc/selinux/plat_sepolicy.cil" -m -M true -G -N -c "$SEPOL_VER"
                "$SR/etc/selinux/mapping/$V.cil" -o "$WORK/precompiled_sepolicy" -f /dev/null)
    for f in "$SR/etc/selinux/mapping/$V.compat.cil" \
             "$SR/system_ext/etc/selinux/system_ext_sepolicy.cil" \
             "$SR/system_ext/etc/selinux/mapping/$V.cil" \
             "$SR/system_ext/etc/selinux/mapping/$V.compat.cil" \
             "$SR/product/etc/selinux/product_sepolicy.cil" \
             "$SR/product/etc/selinux/mapping/$V.cil" \
             "$VSEL/plat_pub_versioned.cil" "$VSEL/vendor_sepolicy.cil"; do
        [ -e "$f" ] && SEPOL_ARGS+=("$f")
    done
    "$SECILC" "${SEPOL_ARGS[@]}"
    sudo cp "$WORK/precompiled_sepolicy" "$VSEL/precompiled_sepolicy"
    for p in plat:etc system_ext:system_ext/etc product:product/etc; do
        src="$SR/${p#*:}/selinux/${p%%:*}_sepolicy_and_mapping.sha256"
        [ -f "$src" ] && sudo cp "$src" "$VSEL/precompiled_sepolicy.${p%%:*}_sepolicy_and_mapping.sha256"
    done
    sudo chmod 644 "$VSEL"/precompiled_sepolicy*
    sudo chcon u:object_r:vendor_configs_file:s0 "$VSEL"/precompiled_sepolicy* 2>/dev/null || true
    sudo umount /mnt/imgsys
    echo "   готовая политика SELinux: /vendor/etc/selinux/precompiled_sepolicy ($(stat -c %s "$WORK/precompiled_sepolicy") байт, отображение $V)"
    rm -f "$WORK/precompiled_sepolicy"
else
    echo "   !! нет $SECILC - политику init будет компилировать при каждой загрузке"
fi

sudo umount /mnt/imgven

# Раздел system править здесь нельзя: он собран с BOARD_EXT4_SHARE_DUP_BLOCKS
# (device/phh/treble/board-base.mk), такая ext4 монтируется только для чтения,
# а блоки в ней разделяются между файлами — удаление испортило бы соседние.
# Лишние системные службы гасятся через device/rg52mini/rg52-trim.rc.
echo "== cache, metadata"
sudo mke2fs -q -t ext4 -L cache    "${LOOP}p6" > /dev/null
sudo mke2fs -q -t ext4 -L metadata "${LOOP}p7" > /dev/null
echo "== misc (нули)"
sudo dd if=/dev/zero of="${LOOP}p8" bs=1M status=none conv=fsync 2>/dev/null || true
echo "== userdata оставлен пустым, отформатирует init"
sudo dd if=/dev/zero of="${LOOP}p9" bs=1M count=16 status=none conv=fsync

sync

# --- загрузочный раздел: своя строка загрузки ---
# Строка взята с работающего устройства (/proc/cmdline минус то, что дописывает
# сам u-boot: rw, earlycon, root=PARTUUID, androidboot.fwver). Единственное
# отличие — loglevel=7 вместо 5: консоль на 1.5 Мбод, лог того стоит.
#
# console=ttyFIQ0 и никакого console=tty1: тогда /dev/console — это uart0
# (узел fiq-debugger, rockchip,serial-id = 0, 1500000), и init сам поднимает на
# нём root-shell, а служба rg52logcat_con льёт туда же logcat.
#
# rodata=on вместо умолчательного full: линейное отображение памяти строится
# блоками по 2 МиБ, а не страницами по 4 КиБ, и не нужны ~4 МиБ таблиц страниц.
# Код и данные самого ядра защищены так же; без защиты остаются только копии
# модулей и BPF в линейном отображении. Хэш-таблицы dentry и inode вдвое меньше
# расчётных по объёму памяти: элементов в них 50-60 тысяч, на ячейку всё равно
# меньше одного, а память это ещё 1,5 МиБ. Всё вместе - MemTotal +5,4 МиБ,
# замерено на устройстве.
#
# Строки MENU TITLE нет намеренно. В нашем u-boot любое MENU верхнего уровня
# включает интерактивное меню (cmd/pxe.c: case T_MENU -> cfg->prompt = 1), и
# на каждой загрузке он ждал TIMEOUT 10, то есть секунду, на единственном
# пункте. PROMPT 0 это не отменяет - здесь он разбирается и отбрасывается. Без
# меню u-boot сразу берёт DEFAULT. Прервать загрузку с UART по-прежнему можно
# на отсчёте autoboot.
echo "== правлю extlinux.conf"
sudo mkdir -p /mnt/imgboot && sudo mount "${LOOP}p3" /mnt/imgboot
sudo tee /mnt/imgboot/extlinux/extlinux.conf > /dev/null <<EOF
DEFAULT GammaOS
TIMEOUT 10

LABEL GammaOS
    MENU LABEL GammaOS Core
    LINUX /Image
    FDT /rk3562-rg52mini.dtb
    INITRD /$INITRD
    APPEND console=ttyFIQ0 firmware_class.path=/vendor/lib/firmware init=/init rootwait ro loop.max_part=7 8250.nr_uarts=10 storagemedia=sd androidboot.hardware=rk30board androidboot.boot_devices=ff880000.mmc androidboot.storagemedia=sd androidboot.mode=normal androidboot.force_normal_boot=1 androidboot.veritymode=disabled printk.devkmsg=on loglevel=7 fbcon=rotate:1 androidboot.selinux=permissive rodata=on dhash_entries=131072 ihash_entries=65536
EOF
sync
echo "== содержимое загрузочного раздела"
ls -la /mnt/imgboot | head -8
# --- режим перезагрузки "с eMMC" ---
# reboot emmc: загрузчик берёт ядро, дерево и корень с внутренней памяти, как
# если бы карты не было. Он узнаёт об этом по флагу 0x5242c315 в регистре
# PMU GRF (offset 0x220) - через тот же регистр работает reboot recovery.
# Флаг ставит ядро, а имя режима оно берёт из дерева: узел reboot-mode, запись
# mode-emmc. Без неё команда молча уходит в обычную перезагрузку.
#
# Правим готовое дерево, а не собираем своё. Дерево здесь - из эталонного
# образа (device/rg52mini/boot/rk3562-rg52mini.dtb, побайтно как там), и
# именно пара "новое ядро + эталонное дерево" проверена на
# устройстве; собранное из наших исходников отличалось бы куда шире, чем на
# одну запись. fdtput добавляет ровно её - проверено сравнением dtc -I dtb -O
# dts до и после: разница в одну строку.
DTB=/mnt/imgboot/rk3562-rg52mini.dtb
if command -v fdtput >/dev/null 2>&1 && [ -f "$DTB" ]; then
    if sudo fdtput -t x "$DTB" /syscon@ff010000/reboot-mode mode-emmc 0x5242c315; then
        echo "   режим reboot emmc: mode-emmc = $(fdtget -t x "$DTB" /syscon@ff010000/reboot-mode mode-emmc)"
    else
        echo "   !! не удалось добавить mode-emmc в дерево"
    fi
else
    echo "   !! нет fdtput (пакет device-tree-compiler) — reboot emmc работать не будет"
fi

# --- UART1 для подсветки стиков ---
# Подсветкой управляет отдельный микроконтроллер: процессор шлёт ему команды
# по UART1 (serial@ff670000, /dev/ttyS1), только передача, вывод GPIO1_D2 -
# см. device/rg52mini/ledd. В эталонном дереве UART1 выключен, а его группа
# выводов uart1m0-xfer держит ещё и RX (GPIO1_D1), который на этой плате -
# ШИМ вентилятора (pwm4m1): включи UART как есть - и выводы бы столкнулись.
# Поэтому, как в стоковом дереве ревизии 1.4, в группе оставляем только TX с
# подтяжкой вверх. Номера phandle берём из самого дерева: в другом эталоне
# они могут отличаться.
if command -v fdtput >/dev/null 2>&1 && [ -f "$DTB" ]; then
    U1=$(fdtget -t x "$DTB" /pinctrl/uart1/uart1m0-xfer phandle 2>/dev/null || true)
    PU=$(fdtget -t x "$DTB" /pinctrl/pcfg-pull-up phandle 2>/dev/null || true)
    if [ -n "$U1" ] && [ -n "$PU" ] &&
       sudo fdtput -t x "$DTB" /pinctrl/uart1/uart1m0-xfer rockchip,pins 1 1a 1 "$PU" &&
       sudo fdtput -t s "$DTB" /serial@ff670000 pinctrl-names default &&
       sudo fdtput -t x "$DTB" /serial@ff670000 pinctrl-0 "$U1" &&
       sudo fdtput -t s "$DTB" /serial@ff670000 status okay; then
        echo "   UART1 для подсветки: $(fdtget "$DTB" /serial@ff670000 status)," \
             "выводы $(fdtget -t x "$DTB" /pinctrl/uart1/uart1m0-xfer rockchip,pins)"
    else
        echo "   !! не удалось включить UART1 в дереве - подсветки стиков не будет"
    fi
fi

# --- звук по HDMI ---
# Звуковая карта моста rk628 (rk628-sound, "rockchip,hdmi-rk628") берёт звук из
# sai@ff810000. В эталонном дереве этот SAI выключен, и карта навсегда остаётся
# в отложенной инициализации: звук при HDMI идёт в динамики. Мало того, его
# pinctrl указывает на i2s1m0 (GPIO3_C5..D0) - а эти выводы заняты шиной
# rgb666, по которой картинка идёт в тот же rk628. Как в стоковом дереве
# ревизии 1.4: выводы i2s1m1 (GPIO3_B2..B5: mclk, sclk, lrck, sdo0) и
# status = okay. Проверено на устройстве: карта появилась, шина RGB цела.
if command -v fdtput >/dev/null 2>&1 && [ -f "$DTB" ]; then
    SAIP=""
    for g in i2s1m1-mclk i2s1m1-sclk i2s1m1-lrck i2s1m1-sdo0; do
        p=$(fdtget -t x "$DTB" /pinctrl/i2s1/$g phandle 2>/dev/null || true)
        [ -n "$p" ] && SAIP="$SAIP $p"
    done
    # shellcheck disable=SC2086 - четыре phandle должны уйти отдельными словами
    if [ "$(echo $SAIP | wc -w)" = 4 ] &&
       sudo fdtput -t x "$DTB" /sai@ff810000 pinctrl-0 $SAIP &&
       sudo fdtput -t s "$DTB" /sai@ff810000 status okay; then
        echo "   звук HDMI: sai@ff810000 $(fdtget "$DTB" /sai@ff810000 status)," \
             "выводы i2s1m1"
    else
        echo "   !! не удалось включить SAI для HDMI - звук по HDMI не пойдёт"
    fi
fi

# --- выключение панели: паузы, как в стоковом дереве ---
# В стоковых деревьях обеих ревизий (V10 и V14) panel-exit-sequence такая:
# display off, 128 мс, sleep in, 30 мс - и только после этого panel-simple
# ставит сброс и снимает питание. В эталонном дереве SyachOS обе команды идут
# без пауз. Быстрое выключение-включение (около 40 мс) оставляло панель чёрной
# при горящей подсветке - так выглядит и ревизия A сразу после логотипа u-boot.
# Вторая половина исправления - минимальная пауза включения в ядре
# (dw_mipi_dsi.rg52_min_off_ms). Разбор - doc/rg52mini/02-план.md, «Чёрный
# экран после логотипа на ревизии A».
if command -v fdtput >/dev/null 2>&1 && [ -f "$DTB" ]; then
    if sudo fdtput -t bx "$DTB" /dsi@ffb10000/panel@0 panel-exit-sequence 05 80 01 28 05 1e 01 10; then
        echo "   выключение панели: $(fdtget -t bx "$DTB" /dsi@ffb10000/panel@0 panel-exit-sequence)"
    else
        echo "   !! не удалось задать паузы выключения панели"
    fi
fi
sync

# --- ступень 2016 МГц у бина L3: 1,125 В вместо 1,100 ---
# Та же правка, что в rk3562-rg52mini.dts ядра. При метке 2016 МГц кольцо
# PVTPLL у бина L3 на штатных 1,100 В даёт реально около 1950 МГц (на жаре
# около 1910), на 1,125 В - около 2007 (замер по счётчику на устройстве, бин
# L3, pvtm 1437). Меняется только L3: L0/L1 у Rockchip и так на 1,15 В, для
# L2/L4 замеров нет. Потолок 1,15 В, рекомендуемый максимум VDD_CPU, не
# превышен; выше 95 °C rockchip,high-temp и так отключает эту ступень (она
# выше 1,1 В). Цена - около +7 % мощности процессора на этой ступени.
if command -v fdtput >/dev/null 2>&1 && [ -f "$DTB" ] &&
   sudo fdtput -t x "$DTB" /cpu0-opp-table/opp-2016000000 opp-microvolt-L3 0x112a88 0x112a88 0x118c30; then
    echo "   2016 МГц у L3: $(fdtget -t x "$DTB" /cpu0-opp-table/opp-2016000000 opp-microvolt-L3)"
else
    echo "   !! не удалось поднять напряжение 2016 МГц у L3"
fi

# --- ступени разгона: ЦП 2208 МГц, ГПУ 1000 МГц ---
# Те же узлы, что в rk3562-rg52mini.dts ядра (коммиты 23bda260a, ad98c2f27):
# дерево образа - эталонное, а не собранное из исходников, поэтому ступени
# дописываются сюда. Работают только вместе с BL31 из u-boot с таблицей
# разгона (tools/rg52mini/make-oc.sh): штатный BL31 этих меток не знает, и
# ядро их не выберет. 2208 помечена turbo-mode - её видно, только пока включён
# cpufreq/boost, а его включает лишь режим overclock (rg52-perf.sh). У ГПУ флага
# turbo нет, и вне overclock rg52-perf.sh ставит потолок 900 МГц. Напряжения
# подобраны под бин L3: 1,15 В - рекомендуемый максимум VDD_CPU по даташиту,
# выше не поднимать. rockchip,high-temp (выше 95 °C - не выше 1,1 В) не трогаем.
if command -v fdtput >/dev/null 2>&1 && [ -f "$DTB" ]; then
    C=/cpu0-opp-table/opp-2208000000
    G=/gpu-opp-table/opp-1000000000
    ok=1
    sudo fdtput -c "$DTB" $C $G || ok=
    sudo fdtput -t x "$DTB" $C opp-supported-hw 0xf9 0xffff || ok=
    sudo fdtput -t x "$DTB" $C opp-hz 0 0x839b6800 || ok=
    for v in opp-microvolt opp-microvolt-L0 opp-microvolt-L1 opp-microvolt-L2              opp-microvolt-L3 opp-microvolt-L4; do
        sudo fdtput -t x "$DTB" $C $v 0x118c30 0x118c30 0x118c30 || ok=
        sudo fdtput -t x "$DTB" $G $v 0xee098 0xee098 0xf4240 || ok=
    done
    sudo fdtput -t x "$DTB" $C clock-latency-ns 0x9c40 || ok=
    sudo fdtput -t s "$DTB" $C turbo-mode "" || ok=
    sudo fdtput -t x "$DTB" $G opp-supported-hw 0xf9 0xffff || ok=
    sudo fdtput -t x "$DTB" $G opp-hz 0 0x3b9aca00 || ok=
    if [ -n "$ok" ]; then
        echo "   разгон: ЦП $(fdtget -t x "$DTB" $C opp-hz), ГПУ $(fdtget -t x "$DTB" $G opp-hz)"
    else
        echo "   !! не удалось добавить ступени разгона - режим overclock будет равен max"
    fi
fi

# --- логотип u-boot: 22 КБ вместо 2,7 МБ ---
# Эталонный logo.bmp - 24 бита, 2,7 МБ, и u-boot читает его с FAT 1,4-1,5 с.
# Наш - тот же рисунок в 8 битах с RLE8 и палитрой из 16 ступеней
# (device/rg52mini/tools/logo-rle8.py): 15 мс, загрузка на 1,4 с короче.
LOGO="$(dirname "$0")/../logo.bmp"
if [ -f "$LOGO" ]; then
    sudo cp "$LOGO" /mnt/imgboot/logo.bmp
    echo "   логотип u-boot: $(stat -c %s "$LOGO") байт"
else
    echo "   !! нет $LOGO - загрузочного логотипа не будет"
fi

# --- ядро из своей сборки (наличие проверено в начале) ---
sudo cp "$KERNELDIR/Image" /mnt/imgboot/Image
echo "   ядро из своей сборки: $(stat -c %s "$KERNELDIR/Image") байт"
sync

sudo umount /mnt/imgboot

# --- проверки ---
echo
echo "== проверки"
sudo fsck.vfat -n "${LOOP}p3" 2>&1 | tail -2
for p in 4 5 6 7; do
    printf "p%s: " "$p"
    sudo e2fsck -fn "${LOOP}p$p" 2>&1 | tail -1
done

sudo losetup -d "$LOOP"; trap - EXIT
rm -rf "${INITRD_TMP:-}"
echo
echo "готово: $OUT"
ls -la "$OUT"

# --- копия в папку проекта на T: ---
publish "$OUT"
