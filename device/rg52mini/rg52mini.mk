# AISLPC RG52 Mini — то, что в порте Android 13 лежало в разделе system и
# теряется вместе с ним при замене на GSI.
#
# Подключается одной строкой в конце device/phh/treble/lineage_tv_arm64_bvN.mk:
#     $(call inherit-product-if-exists, device/rg52mini/rg52mini.mk)
# Одна строка, чтобы её было легко переносить при обновлении апстрима.

# Раскладки ввода. Геймпад система видит как виртуальный Xbox-контроллер от
# vendor-демона rgp2pad, а вот кнопки громкости (adc-keys) без своей раскладки
# не работают.
PRODUCT_COPY_FILES += \
    device/rg52mini/keylayout/adc-keys.kl:system/usr/keylayout/adc-keys.kl \
    device/rg52mini/keylayout/rk3562-joystick.kl:system/usr/keylayout/rk3562-joystick.kl \
    device/rg52mini/keylayout/idroid_con.kl:system/usr/keylayout/idroid_con.kl \
    device/rg52mini/keylayout/Vendor_2563_Product_0523.kl:system/usr/keylayout/Vendor_2563_Product_0523.kl \
    device/rg52mini/idc/rk3562-joystick.idc:system/usr/idc/rk3562-joystick.idc

# Расширение userdata на всю карту при первой загрузке. sgdisk есть в
# external/gptfdisk, но в GSI сам по себе не попадает.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-resize.sh:system/bin/rg52-resize.sh \
    device/rg52mini/rg52-resize.rc:system/etc/init/rg52-resize.rc

PRODUCT_PACKAGES += \
    sgdisk

# Снимок VNDK 33 здесь намеренно НЕ перечислен: апексы com.android.vndk.v28...v34
# и так попадают в /system_ext/apex через PRODUCT_EXTRA_VNDK_VERSIONS. Проверять
# его наличие обязательно (см. scripts/check-sysimg.sh): без v33 не слинкуется ни
# один vendor-HAL — раздел vendor от Android 13 не носит своих копий
# libhidlbase/libutils/libcutils/libc++/libbase/libhardware.

# logcat в последовательную консоль и в файл на /metadata — главный инструмент
# отладки, пока система не поднимется до adb.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52logcat.rc:system/etc/init/rg52logcat.rc

# Интерактивная оболочка на отладочном порту после загрузки плюс подстраховка от
# чёрного экрана в nano - подробности в самом rg52-console.rc.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-console.rc:system/etc/init/rg52-console.rc

# Восстановление домашнего экрана, если он остался не назначен: без него
# система показывает диалог выбора лаунчера, а он на этом устройстве
# недосягаем - висит под меню выключателя и не принимает ни кнопки, ни курсор.
# Так вышло после перезагрузки в безопасный режим. Подробности в самом скрипте.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-home.sh:system/bin/rg52-home.sh \
    device/rg52mini/rg52-home.rc:system/etc/init/rg52-home.rc

# microG: вход в Google-аккаунт и проверка покупок без сервисов Google.
#
# Почему это вообще работает. microG выдаёт себя за Google Play Services, и для
# этого системе надо соглашаться подменять подпись пакета. В этом дереве такая
# поддержка уже есть и сделана узко (ComputerEngine.generateFakeSignature):
# подменяется только пакетам com.google.android.gms и com.android.vending,
# только при точном совпадении подписи с зашитым ключом microG и только на одну
# конкретную подпись Google. Правка фреймворка нам не понадобилась - проверено,
# что скачанные apk подписаны ровно тем ключом.
#
# Ставим привилегированными: иначе microG теряет часть возможностей. Для этого
# обязателен список разрешений в /system/etc/permissions, он собран из самих
# apk, см. privapp-permissions-microg.xml.
#
# Самих apk в репозитории нет, они качаются microg/fetch.sh с фиксированными
# версиями и контрольными суммами. GmsCore весит около 103 МБ - на столько же
# вырастает образ.
PRODUCT_COPY_FILES += \
    device/rg52mini/microg/com.google.android.gms-252432032.apk:system/priv-app/GmsCore/GmsCore.apk \
    device/rg52mini/microg/com.android.vending-84022632.apk:system/priv-app/GmsCompanion/GmsCompanion.apk \
    device/rg52mini/microg/privapp-permissions-microg.xml:system/etc/permissions/privapp-permissions-microg.xml

PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.rg52.console=shell

# Гашение служб, которым на этом устройстве нечего делать (сейчас —
# cameraserver: камер ноль). Почему не убрать из образа насовсем, написано
# в самом rg52-trim.rc: PRODUCT_REMOVE_PACKAGES в этом дереве не объявлена и
# ни на что не влияет, а править готовый system нельзя из-за
# BOARD_EXT4_SHARE_DUP_BLOCKS.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-trim.rc:system/etc/init/rg52-trim.rc

# Пустышка вместо vendor-службы audio_standby: та опрашивала подсветку раз в
# секунду (5-6 % ядра) и останавливала audioserver при погашенном экране, а без
# audioserver system_server в 22:00 и 07:00 зависал и перезапускался. Разбор -
# в самом rg52-audio-standby.rc.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-audio-standby.rc:system/etc/init/rg52-audio-standby.rc

# Свойства, которые гасят то, чему на этом устройстве нечего делать. Пишем в
# product: он читается последним и перекрывает vendor (drm.service.enabled=true
# задан именно там).
#
#   bootreceiver.enable=0 - init.rc не создаёт экземпляр трассировки
#     /sys/kernel/tracing/instances/bootreceiver. Он нужен только для отчётов
#     KFENCE и KASAN, а их в нашем ядре нет. Каждый экземпляр tracefs сразу
#     заводит полную копию дерева событий - около 8300 закреплённых записей,
#     ~7 МБ памяти ядра, которые не отдаются даже под давлением. Второй такой
#     экземпляр, wifi, гасит rg52-trim.rc.
#   config.disable_cameraservice=true - камер нет, cameraserver гасится после
#     загрузки (rg52-trim.rc). Без свойства system_server и SystemUI раз в
#     секунду пытаются к нему переподключиться и пишут по две строки в журнал:
#     88 % всего logcat и около 0,5 % ядра впустую.
#   drm.service.enabled=false - drmserver, старый DRM-фреймворк. Плагинов к нему
#     в образе нет, а клиенты без службы сами переходят на заглушку.
PRODUCT_PRODUCT_PROPERTIES += \
    bootreceiver.enable=0 \
    config.disable_cameraservice=true \
    drm.service.enabled=false

# FUSE passthrough для /sdcard. Эмуляторы читают ROM по пути /storage/emulated,
# а он смонтирован через FUSE: без passthrough каждое чтение проходит через
# демон в процессе MediaProvider. С passthrough после открытия файла ядро
# читает и пишет прямо в ext4 (fs/fuse/passthrough.c, вариант V2 - тот, что
# ждёт libfuse). Замер на одном и том же файле на 703 МБ с холодным кешем: 77,8
# -> 85,0 МБ/с, то есть как при чтении напрямую, а процессор MediaProvider
# 2,2 -> 0,01 с. Проверены контрольные суммы при чтении, через mmap и после
# записи и дозаписи через /sdcard.
PRODUCT_PRODUCT_PROPERTIES += \
    persist.sys.fuse.passthrough.enable=true

# vold: у /data на карте нет ext4-свойства project (в fstab vendor нет флага
# quota, vold.has_quota=0), и назначение project ID (FS_IOC_FSSETXATTR) даёт
# EOPNOTSUPP. vold считал это ошибкой: папка Android/data/<pkg> появлялась, а
# files/ и cache/ в ней - нет, getExternalFilesDir() и getExternalCacheDir()
# возвращали null. Unity-игры при первом запуске сохранялись во внутреннюю
# память, со второго - во внешнюю папку, и прогресс «пропадал»; cache/ не
# создавалась никогда. Переключатель из апстрима GammaOS (system/vold/Utils.cpp)
# пропускает назначение project ID; квоты по ним при vold.has_quota=0 никто не
# считает. Свойство читается при каждом вызове.
PRODUCT_PRODUCT_PROPERTIES += \
    persist.gammaos.legacy_external_quota=true


# Штатный геймпад-демон GammaOS вместо vendor-овского rgp2pad. Умеет то же и
# больше: режим мыши (оба стика удержать 2 с), отображение в тачскрин,
# переназначение кнопок и калибровка с интерфейсом в настройках, вибрация.
# Виртуальную мышь создаёт только на время режима, поэтому курсор не залипает.
# Запускается по этому свойству, см. frameworks/native/services/gammapad.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.gammaos.gamepad.enable=1

# Режим мыши переключается нажатием на оба стика (BTN_THUMBL + BTN_THUMBR), как
# было в rgp2pad, — по умолчанию у gammapad это SELECT+R1. Коды проверены
# захватом с виртуального устройства: стики отдают именно 317 и 318, а L2 и R2
# на этом корпусе цифровых кодов не имеют вовсе, они аналоговые оси.
#
# Аккорд ловится по почти одновременному нажатию - механика перенесена из
# rgp2pad, см. MouseMode::handleChordButton. Удержание на секунды, как было у
# gammapad, убрано: оно пропускало нажатия в приложение всё время отсчёта.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.gammaos.gamepad.mouse_combo1=317 \
    persist.gammaos.gamepad.mouse_combo2=318

# Крестовина в режиме мыши остаётся крестовиной. По умолчанию gammapad водит ею
# курсор с фиксированной скоростью, но на этом корпусе курсором удобнее править
# левым стиком, а крестовина нужнее по прямому назначению — в эмуляторе или
# в меню поверх режима мыши.
#
# Нулевая скорость трактуется как «не эмулировать»: события крестовины не
# съедаются, а уходят на виртуальный геймпад как обычно (MouseMode::processEvent,
# ветки ABS_HAT0X/Y и BTN_DPAD_*). Заодно пропускается SYN этого кадра — иначе
# ядро не отдало бы событие потребителю, потому что в режиме мыши SYN тоже
# съедается.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.gammaos.gamepad.mouse_dpad_speed=0

# Раскладка режима мыши под этот корпус.
#
#   L3 - левая кнопка (нажатие эмулируется касанием тачскрина в точке курсора,
#        так это сделано в gammapad изначально и так работает в TV-приложениях)
#   R3 - правая кнопка
#   A, B, X, Y и всё остальное - обычные кнопки геймпада, как и вне режима мыши
#
# Кроме стиков режим мыши ни на что не завязан: замедление курсора убрано,
# скорость по кривой и так комфортна на всём ходу.
#
# Те же две кнопки остаются аккордом включения и выключения. Аккорд ловится по
# почти одновременному нажатию, как в rgp2pad, поэтому одиночное нажатие
# работает кнопкой мыши и ничего лишнего в приложение не уходит. Окно - 80 мс
# (persist.gammaos.gamepad.mouse_chord_ms), оно же задержка, с которой
# одиночное нажатие превращается в щелчок.
#
# mouse_btn_back=0 отключает привязку: код 0 не приходит никогда, поэтому B
# просто уходит в приложение. Кнопка "назад" на корпусе работает как обычно,
# она отдельная.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.gammaos.gamepad.mouse_btn_click=317 \
    persist.gammaos.gamepad.mouse_btn_rclick=318 \
    persist.gammaos.gamepad.mouse_btn_back=0

# Триггеры LT и RT и кнопки HOME и BACK корпуса с t21 исправлены в драйвере
# ядра (rk3562-joystick: L2 - ABS_BRAKE, R2 - ABS_GAS, HOME - KEY_HOMEPAGE,
# BACK - KEY_BACK). До этого здесь стояли remap_axis=9:10,10:9 и
# remap_btn=316:172,704:158, и они действовали на все геймпады: у внешнего
# курки менялись местами, а Guide становился HOME. Теперь значений по
# умолчанию нет, а сохранённые прежними версиями переназначения кнопок и
# осей и роли осей gammapad один раз сбрасывает
# (GamepadManager::migrateRg52KernelCodes).
#
# Свой .kl для HOME/BACK не годился: раскладку Android ищет по VID/PID, для
# 045e:0b13 в системе её нет, и обе стороны получают Generic.kl, где 316 -
# BUTTON_MODE, а 704 нет вовсе. KEY_HOMEPAGE и KEY_BACK Generic.kl знает, а
# gammapad объявляет коды физического устройства у виртуального геймпада.

# Сила вибрации по умолчанию - полная. Ползунок Vibration intensity с v1.11
# масштабирует и эффекты, которые gammapad пересылает встроенному геймпаду
# (силу драйвер превращает в ШИМ моторов), а у gammapad по умолчанию 200 из
# 255 - привычная вибрация стала бы слабее.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.gammaos.gamepad.pwm_intensity=255

# GammaToast из образа убран. Строка GammaToast удалена из PRODUCT_PACKAGES в
# device/phh/treble/base.mk и lineage_tv_arm64_bvN.mk: отсюда его не выключить,
# PRODUCT_REMOVE_PACKAGES в этом дереве не существует (не объявлена ни в
# product.mk, ни в product_config.mk, ни в main.mk), так что все такие строки в
# makefile-ах GammaOS - пустышки.
#
# На код ничего не завязано: во frameworks и в gammapad обращений к нему нет,
# всплывающие сообщения идут через обычный Toast API.

# Визуальное подтверждение переключения режима мыши: экран коротко моргает
# инверсией. Всплывающая надпись gammapad в полноэкранной игре может быть не
# видна, а в rgp2pad, откуда сюда переходят, моргание было.
#
# Делаем службой init, а не правкой gammapad: вызов system("settings ...") из
# демона не срабатывает - оболочка запускается, а настройка не меняется, и
# причину не видно, потому что вывод уходит в /dev/null. Служба работает от
# shell в домене u:r:shell:s0, где эта команда заведомо работает, и пишет в
# лог, если что-то пошло не так. Подробности в самом скрипте.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-mouseflash.sh:system/bin/rg52-mouseflash.sh \
    device/rg52mini/rg52-mouseflash.rc:system/etc/init/rg52-mouseflash.rc

# Возврат встроенного экрана, если HWC Rockchip после отключения HDMI его не
# привязал (чёрный экран, руками лечится двойным нажатием кнопки питания).
# Запускается только по событию отключения, см. rg52-hdmi-unplug.sh.
#
# И обратное: возврат HDMI, если HWC при пробуждении отдал видеоконтроллер
# встроенному экрану, а кабель так и вставлен (телевизор чёрный, звука нет
# нигде), см. rg52-hdmi-rebind.sh.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-hdmi-unplug.sh:system/bin/rg52-hdmi-unplug.sh \
    device/rg52mini/rg52-hdmi-rebind.sh:system/bin/rg52-hdmi-rebind.sh \
    device/rg52mini/rg52-hdmi-unplug.rc:system/etc/init/rg52-hdmi-unplug.rc

# Платы ревизии A: в конце загрузки экран гаснет на полторы секунды и
# включается снова - иначе он бывает чёрным после логотипа, пока не нажать
# кнопку питания дважды. См. rg52-panel-kick.sh.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-panel-kick.sh:system/bin/rg52-panel-kick.sh \
    device/rg52mini/rg52-panel-kick.rc:system/etc/init/rg52-panel-kick.rc

# Настройка EmuELEC во внутренней памяти из GammaOS Toolbox: при включении
# «Allow reboot to eMMC» Toolbox предлагает её и по согласию запускает
# restore-emmc.sh через службу init (скрипту нужен root), см. rg52-emmc-setup.sh.
PRODUCT_COPY_FILES += \
    device/rg52mini/tools/emmc-restore/restore-emmc.sh:system/bin/rg52-restore-emmc.sh \
    device/rg52mini/rg52-emmc-setup.sh:system/bin/rg52-emmc-setup.sh \
    device/rg52mini/rg52-emmc-setup.rc:system/etc/init/rg52-emmc-setup.rc

# Флаги меню u-boot общей карты dArkOS + GammaOS на нашем загрузочном FAT:
# bootmenu_ready - мастер настройки пройден, меню можно показывать;
# bootmenu_emmc - пункт внутренней памяти, за переключателем «Allow reboot to
# eMMC». См. rg52-bootmenu.sh.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-bootmenu.sh:system/bin/rg52-bootmenu.sh \
    device/rg52mini/rg52-bootmenu.rc:system/etc/init/rg52-bootmenu.rc

# Системная папка RetroArch - ROMs/bios, общая с dArkOS (там его BIOS, разложенные
# как в RetroArch). Один раз на установку, см. rg52-bios.sh.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-bios.sh:system/bin/rg52-bios.sh \
    device/rg52mini/rg52-bios.rc:system/etc/init/rg52-bios.rc

# RetroArch ставит setup.sh один раз, на первой загрузке; новый APK из образа (с v1.16 -
# 1.22.2) доходит до установленных раньше систем этим скриптом, см. rg52-retroarch.sh.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-retroarch.sh:system/bin/rg52-retroarch.sh \
    device/rg52mini/rg52-retroarch.rc:system/etc/init/rg52-retroarch.rc \
    device/rg52mini/retroarch-autoconfig/ShanWan_PS3_PC_Wired_GamePad.cfg:system/etc/rg52-retroarch-autoconfig/ShanWan_PS3_PC_Wired_GamePad.cfg \
    device/rg52mini/retroarch-autoconfig/SHANWAN_Android_gamepad.cfg:system/etc/rg52-retroarch-autoconfig/SHANWAN_Android_gamepad.cfg

# Папки и платформы dArkOS в базе Daijishō системы, обновлённой по воздуху (исходная
# база из daijisho.tar.zst распаковывается только при установке). SQL и список обоев
# собирает device/rg52mini/tools/daijisho/build.sh. См. rg52-daijisho.sh.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-daijisho.sh:system/bin/rg52-daijisho.sh \
    device/rg52mini/rg52-daijisho.rc:system/etc/init/rg52-daijisho.rc \
    device/rg52mini/daijisho/aliases.sql:system/etc/rg52-daijisho/aliases.sql \
    device/rg52mini/daijisho/platforms.sql:system/etc/rg52-daijisho/platforms.sql \
    device/rg52mini/daijisho/walls.txt:system/etc/rg52-daijisho/walls.txt

# Загрузочная анимация GammaOS с кадром 480x480 вместо 2880x2880: на экране он
# всё равно 480x480, а исходный занимал 32 МиБ памяти GPU и перечитывался с
# шестикратным уменьшением 60 раз в секунду - пока анимация держит экран до
# лаунчера, рядом с его запуском. Картинка та же, линии без лесенки. Собирается
# из vendor/lineage/bootanimation скриптом tools/bootanim-480.py; переменную
# читает vendor/lineage/bootanimation/Android.mk.
TARGET_BOOTANIMATION := device/rg52mini/bootanimation.zip

# Root здесь даёт KernelSU-Next, вшитый в ядро (ядро само ищет /data/adb/ksud,
# а драйвер «коронует» менеджера по подписи — проверено на устройстве:
# «Crowning manager: com.rifsxd.ksunext»). Magisk на этом устройстве не работает
# вовсе: загрузочный образ им не патчен, и установленный Magisk лишь пишет
# «Magisk is not installed». Свойство читает gammaos/customization.sh: оно
# пропускает установку Magisk и ставит вместо неё менеджер KernelSU.
PRODUCT_COPY_FILES += \
    device/rg52mini/KernelSUNext.apk:system/etc/KernelSUNext.apk

PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    ro.rg52.root=kernelsu

# Экранная клавиатура. Штатная leanback-клавиатура Android TV рассчитана на
# пульт и на этом устройстве неудобна; LeanKey ходится по D-pad заметно лучше.
# Кладётся системным приложением, а rg52-ime.sh удерживает её как метод ввода
# по умолчанию: система возвращает свою уже после загрузки, когда поднимется
# служба ввода, поэтому одной записи не хватает.
PRODUCT_COPY_FILES += \
    device/rg52mini/LeanKeyKeyboard.apk:system/app/LeanKeyKeyboard/LeanKeyKeyboard.apk \
    device/rg52mini/rg52-ime.sh:system/bin/rg52-ime.sh \
    device/rg52mini/rg52-ime.rc:system/etc/init/rg52-ime.rc

# Панель физически портретная (720x1280), используется в альбомной ориентации.
# В Android 13 это стояло в /system/build.prop; vendor этого свойства не задаёт
# вовсе, так что без строки ниже SurfaceFlinger возьмёт ORIENTATION_0.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    ro.surface_flinger.primary_display_orientation=ORIENTATION_90

# Приложения не поворачивают экран. Консоль держат только горизонтально, а
# idTech4A++, например, запрашивал портрет и разворачивал экран боком. Android
# в таком режиме («ориентация закреплена за пользователем») показывает
# портретное приложение вертикальной полосой по центру, как на планшете; для
# TV, автомобилей и ПК он включён у него сам. Свойство читает
# DisplayRotation.isFixedToUserRotation, переключается оно в GammaOS Toolbox,
# раздел Screen Rotation. Явный `wm fixed-to-user-rotation` главнее.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.rg52.fixed_rotation=1

# HDMI по умолчанию показывает копию всего экрана (Force mirror mode в GammaOS
# Toolbox). Видеоконтроллер у RK3562 здесь один: при подключении HDMI
# встроенный экран всё равно гаснет, так что заводской режим GammaOS -
# отдельный дисплей с одним приложением - на этом устройстве почти бесполезен.
# С ним же SystemUI не задаёт вопрос о зеркалировании, который рисовался бы на
# погасшем экране (ConnectingDisplayViewModel). Подробности - 05-hdmi.md.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.gammaos.ext.force_mirror=true

# Оболочка GammaOS Nano (пункт «Boot nano» в меню выключателя) рисует напрямую
# через DRM/KMS, мимо SurfaceFlinger. Поворот установки она берёт из свойства
# выше и учитывает его правильно, но зеркальность сканирования панели строкой
# ORIENTATION_* не выражается — под неё в nano есть отдельные поправки
# (NanoMenuDrm.cpp, drmEarlySplash). Без этой строки экран в nano выходит
# перевёрнутым и отражённым слева направо, то есть зеркальным по вертикали.
#
# Для RG Vita Pro в исходниках nano описан ровно такой же случай: «270 install
# + drm_flip_v=1». Проверено на устройстве: с этой поправкой картинка верная.
# Обычного Android не касается — там всё рисует SurfaceFlinger.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.gammaos.nano.drm_flip_v=1

# Аппаратные кодеки Rockchip. Без этого свойства Codec2 идёт за буферами в
# legacy ION, а он на этом ядре не отвечает:
#
#   E/ion         : ioctl c0184900 failed with code -1: No such device
#   E/C2RKMpiEnc  : failed to fetch block for output, ret 0xe
#   E/MediaCodec  : Codec reported err 0xe/14, while in state 6/STARTED
#
# Со свойством Codec2 берёт буферы из /dev/dma_heap, и кодирование работает
# (проверено записью экрана через scrcpy). В порте Android 13 это свойство
# тоже стояло — потерялось вместе с его разделом system.
#
# media_vol_steps: 25 шагов громкости вместо 15, на карманной консоли заметно
# удобнее. Тоже было в Android 13.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    debug.c2.use_dmabufheaps=1 \
    ro.config.media_vol_steps=25

# Свойства, которые обязаны перебить vendor. Порядок загрузки в
# system/core/init/property_service.cpp: чем специфичнее раздел, тем выше
# приоритет, и product идёт после vendor. Ровно так это и было сделано в
# Android 13: /product/etc/build.prop перекрывал /vendor/build.prop.
#
#   ro.sf.lcd_density   — в vendor лежит 186, рабочее значение 213
#   ro.config.low_ram   — ATV-база GammaOS ставит true через vendor-свойства;
#                         у устройства 2 ГБ ОЗУ, режим Android Go тут вреден
# Оверлей ресурсов платформы. Пока в нём одна правка - выключение zram
# writeback, которое нам включает RRO из vendor от DOOGEE. Подробности и способ
# проверки - в самом файле overlay/frameworks/base/core/res/res/values/config.xml.
#
# Оверлеи продукта перекрывают оверлеи vendor: порядок разделов в OverlayConfig
# - system, system_ext, vendor, odm, oem, product, и чем позже, тем выше
# приоритет. Из-за PRODUCT_ENFORCE_RRO_TARGETS := * оверлей станет отдельным
# RRO-пакетом (framework-res__lineage_tv_arm64_bvN__auto_generated_rro_product.apk
# в /system/product/overlay), а не вкомпилируется в framework-res.
PRODUCT_PACKAGE_OVERLAYS += device/rg52mini/overlay

# Настройки службы Wi-Fi (её ресурсы живут в апексе com.android.wifi, поэтому
# отдельный RRO, а не каталог overlay): после аварийного перезапуска Wi-Fi
# подключается сам, а не через 5 минут. Подробности - в
# wifi-overlay/res/values/config.xml.
PRODUCT_PACKAGES += \
    Rg52WifiOverlay

# azahar-nano - эмулятор 3DS из апстрима (сеанс в режиме nano):
#   ro.gammaos.azahar_nano.layout_option=2 - раскладка по умолчанию Large Screen:
#     экран у консоли один и без сенсора, нужны оба экрана 3DS сразу (у апстрима
#     по умолчанию 1 - только верхний, нижний уходит на вторую панель);
#   ro.gammaos.hdmi_shares_panel_port=true - HDMI (мост rk628) делит со встроенным
#     экраном единственный видеопорт: с подключённым HDMI сеанс идёт через
#     SurfaceFlinger на телевизор (gammaos/emulators/azahar-nano/frontend, SfWindows.cpp);
#     вставили или вынули HDMI посреди игры - эмулятор сохраняет игру в служебный слот 11 и
#     перезапускается на новом выводе (main.cpp, kHdmiSlot);
#   ro.gammaos.hdmi_unplug_rescue=rg52_hdmi_nano - служба, которой azahar-nano при таком
#     перезапуске после отключения HDMI возвращает встроенный экран, если HWC не отпустил
#     HDMI (rg52-hdmi-unplug.sh nano);
#   ro.gammaos.azahar_nano.top_turn=180 - панель стоит в корпусе другой стороной, чем
#     у Duo Lite, под который ядро рисует повёрнутую раскладку: без доворота на 180
#     градусов картинка шла вверх ногами (DrmWindows.cpp, panelMountDeg);
#   ro.gammaos.azahar_nano.gles=false - OpenGL ES убран из меню эмулятора: драйвер
#     Mali-G52 не собирает программы шейдеров ядра для GLES, игра не рисует ни кадра;
#   ro.gammaos.azahar_nano.resolution_factor=1 - внутреннее разрешение при первом
#     запуске Native (1x), у апстрима 2x (решение владельца 19.10.2026);
#   ro.gammaos.azahar_nano.default.nce=1 - NCE в 1.0.9 (код игры прямо на процессоре, а не
#     через рекомпилятор) по умолчанию включён (решение владельца 19.12.2026). С вызовом NCE
#     в ядре он идёт внутри процесса эмулятора: Castlevania 77-80 -> 99 %, SM3DL +7 %,
#     Sonic Generations +4 %, Luigi's Mansion 2 и ремейк Luigi's Mansion без изменений
#     (замер на t58 19.12.2026). Выключить можно в меню эмулятора (Native CPU), для всех
#     игр или для одной;
#   ro.gammaos.nano.sleep_panels_off=false - на сон в домашнем экране nano и в drastic-nano
#     панель не выключается (апстрим 38c57255de4/f0e49ef952a гасит CRTC и поднимает его на
#     пробуждении modeset-ом): на первой ревизии платы панель после быстрого выкл/вкл может
#     остаться чёрной, а мост HDMI делит с ней порт. Пока не проверено на обеих ревизиях -
#     по-старому: чёрный кадр и подсветка 0 (NanoMenuDrm.cpp, drmPanelsPowerOff).
PRODUCT_PRODUCT_PROPERTIES += \
    ro.gammaos.azahar_nano.layout_option=2 \
    ro.gammaos.azahar_nano.resolution_factor=1 \
    ro.gammaos.azahar_nano.top_turn=180 \
    ro.gammaos.azahar_nano.gles=false \
    ro.gammaos.azahar_nano.default.nce=1 \
    ro.gammaos.nano.sleep_panels_off=false \
    ro.gammaos.hdmi_shares_panel_port=true \
    ro.gammaos.hdmi_unplug_rescue=rg52_hdmi_nano

# Тот же azahar-nano из обычного Android: Daijishō запускает для 3DS прокладку AzaharSf
# (packages/apps/AzaharSf), она передаёт эмулятору путь к ROM и запускает сеанс через
# sys.gammaos.azahar_nano.start_app (azahar-nano.rc). Эмулятор рисует слой SurfaceFlinger
# поверх всех окон и оболочку nano не трогает; HOME в таком сеансе достаётся ему
# (PhoneWindowManager), по окончании прокладка закрывается и снова виден лаунчер.
PRODUCT_PACKAGES += \
    AzaharSf

# melonds-nano (melonDS) из исходников автора GammaOS 1.5.1 (gammaos/emulators/melonds-nano),
# переделан под один экран RG52: оба экрана DS на одной панели (BACK - другой экран, долгий
# BACK - один экран / два рядом), курсор касаний правым стиком и R3, HOME долгий - выход с
# автосохранением. Из обычного Android его запускает прокладка MelonDsSf
# (sys.gammaos.melonds_nano.start_app, melonds-nano.rc); эмулятор сам забирает панель через
# DRM, SurfaceFlinger на это время не выводит кадры (sys.gammaos.nano.drm_active).
PRODUCT_PACKAGES += \
    melonds-nano \
    MelonDsSf

# Картинки меню в игре новых эмуляторов автора (melonds-nano, retroarch-nano, azahar-nano 1.0.9
# и новее): в его исходники они не входят, это наши - gammaos/emulators/nano-menu-art
# (make_packs.py: Roboto и Material Symbols, обе под Apache 2.0). Ищутся в
# /system/etc/melonds-nano/menu (azahar-nano и retroarch-nano смотрят и туда).
PRODUCT_COPY_FILES += \
    $(foreach h,480 720 1080,gammaos/emulators/nano-menu-art/menu/ui_$(h).pack:$(TARGET_COPY_OUT_SYSTEM)/etc/melonds-nano/menu/ui_$(h).pack)

# Пределы низкопамятного убийцы подобраны под zram без файла подкачки -
# заводской режим этого устройства. Замерено на TMNT (нужно около 2 ГБ
# при 1,95 ГБ памяти), одинаковые отрезки, zram 100 % на zstd:
#
#   как было (swap_util_max=95, thrashing_limit=80)   игра живёт 154 с
#   swap_util_max=100                                 169 с
#   swap_util_max=100 + thrashing_limit=200           217-225 с
#
# Почему снимается проверка swap_util. Вопреки названию это не «сколько
# занято в подкачке», а доля вытесненного среди всей вытесняемой памяти:
#   swap_used / (active_anon + inactive_anon + shmem + swap_used)
# При zram без файла она упирается в потолок всегда - вытеснять больше
# некуда, - и убийца срабатывает на здоровом, по сути, состоянии.
#
# Порог «трэшинга» поднят с 80 до 200 по той же причине: 80 рассчитано на
# подкачку на диске, где возврат страницы стоит миллисекунды. Из zram она
# возвращается за микросекунды, и терпеть такой обмен можно дольше.
#
# Разбор и остальные замеры (в том числе почему рекомендации Arch для
# настольных машин здесь вредят) - в doc/rg52mini/02-план.md.
#
# pressure_after_kill_min_score=201: если после убийства фоновой программы
# свободные страницы всё ещё ниже low watermark («min watermark is breached
# even after kill»), lmkd по умолчанию (0) добивает и передний план. 25.10.2026
# так дважды убит azahar-nano (RSS 1,25 ГБ) при MemAvailable около 450 МБ:
# посреди игры вскоре после загрузки системы и посреди сохранения состояния
# (оно берёт ещё около 200 МБ разом). Сеансы nano регистрирует init с
# oom_score_adjust 0, как передний план. С 201 в этом случае гибнут только
# фоновые; при настоящем голоде (critical PSI, нет места в подкачке) lmkd
# по-прежнему может закрыть и игру.
PRODUCT_PRODUCT_PROPERTIES += \
    ro.sf.lcd_density=213 \
    ro.config.low_ram=false \
    ro.lmk.swap_util_max=100 \
    ro.lmk.thrashing_limit=200 \
    ro.lmk.pressure_after_kill_min_score=201 \
    persist.gammaos.lazy32=1

# Про persist.gammaos.lazy32=1 выше — 32-битный зигот по требованию.
#
# GammaOS экономит память «ленивым» 32-битным зиготом: atv_lowram_defaults.mk
# ставит ro.zygote.disable_secondary=1, init не поднимает zygote_secondary при
# загрузке, ZygoteProcess поднимает его при первом 32-битном форке, а AMS через
# 15 секунд после выхода последнего 32-битного приложения его убивает
# (ActivityManagerService.maybeScheduleSecondaryZygoteReap).
#
# WebView в этот расчёт не укладывается. PackageManager определяет apk WebView
# как armeabi-v7a (arm64 у него вторым), поэтому дочерний зигот WebView —
# 32-битный и форкается из zygote_secondary. Жнец его не видит: он считает
# только 32-битные процессы приложений (countLive32BitProcsLOSP), а дочерний
# зигот приложением не является. Через 15 секунд после загрузки родителя
# убивают, а осиротевший webview_zygote остаётся с дескрипторами, открытыми в
# уже отсоединённом пространстве монтирования: readlink отдаёт /null вместо
# /dev/null и /javalib/core-oj.jar вместо /apex/com.android.art/javalib/...
#
# При первом же форке рендерера зигот сверяет таблицу дескрипторов и падает:
#
#   Abort message: JNI FatalError called: (zygote) Not allowlisted (7): /null
#   FileDescriptorInfo::CreateFromFd -> FileDescriptorTable::RestatInternal
#
# Дальше хуже: system_server держит ссылку на мёртвый зигот и заново его не
# создаёт (WebViewZygote.getProcess возвращает ненулевой sZygote, не проверяя,
# жив ли тот), поэтому до перезагрузки каждая попытка кончается
# «Error connecting to zygote». Снаружи это чёрная страница без единой ошибки:
# в браузере GammaOS, в окне авторизации Aurora Store — везде, где рисует
# WebView. Firefox работает, потому что у него свой движок Gecko.
#
# Сначала жнец был просто выключен (lazy32=0). Но тогда zygote_secondary
# поднимался на каждой загрузке - его будили сразу три вещи: предзагрузка в
# SystemServer (SecondaryZygotePreload), 32-битный RELRO WebView и ранний старт
# дочернего зигота WebView, - и жил всегда: 65-90 МБ в простое и 3-4,5 с
# процессора на загрузке, хотя 32-битных приложений на устройстве нет ни одного.
#
# Теперь все три ничего 32-битного заранее не запускают
# (WebViewZygote.isLazy32BitZygote), дочерний зигот WebView стартует по первому
# требованию, а жнец не трогает zygote_secondary, пока жив дочерний зигот
# WebView (WebViewZygote.isRunning32Bit). После загрузки 32-битного зигота нет
# вовсе; первое окно с WebView (вход в Google в Aurora Store, браузер)
# открывается на пару секунд дольше и поднимает оба зигота, а дальше они живут
# до перезагрузки, как раньше. Битность WebView не меняется: рендереры в играх
# остаются 32-битными и лёгкими.
#
# Свойство пишем в product: у GammaOS оно задано в PRODUCT_SYSTEM_PROPERTIES,
# то есть в /system/build.prop, а /product/etc/build.prop читается позже и
# перекрывает его (порядок в PropertyLoadBootDefaults: system -> system_ext ->
# vendor -> odm -> product).

# Имя устройства для штатного механизма обновлений GammaOS. По нему
# /system/bin/gammaos-ota сверяет поле device в manifest.json пакета и
# отказывается ставить чужую прошивку. В GammaOS свойство задаётся в
# конфигурации каждого устройства; у нас его не было, и проверка отвергала
# любой пакет («Device '' not compatible»).
#
# Механизм даёт перепрошивку без извлечения карты: пакет распаковывается в
# /data и пишется прямо в /dev/block/by-name/system, с которого в этот момент
# смонтирован корень. Разделов super на этом устройстве нет, поэтому в
# manifest.json они описываются как physical - подробности и сборка пакета в
# device/rg52mini/tools/make-ota.sh.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    ro.gammaos.device=rg52mini

# Режимы производительности. В GammaOS это одно свойство
# persist.gammaos.performance_mode, а применяют его скрипты
# /vendor/bin/setclock_<режим>.sh вместе с init.gammaos_power.rc — и то и
# другое приходит с vendor каждого устройства. В нашем vendor (он от SyachOS)
# их нет, поэтому все три режима в меню не делали ничего: свойство менялось,
# регуляторы оставались на месте. Проверено на устройстве — переключение
# stock/max/powersave не меняло ни scaling_governor, ни границы частот, ни
# регулятор графики.
#
# rg52-perf.rc заводит службы с теми же именами (setclock_<режим>), что
# ожидает код GammaOS, и добавляет триггеры по свойству: меню выключателя,
# плитка быстрых настроек и оболочка nano только пишут свойство и ничего не
# запускают. Значения частот взяты из perf_apply.sh самой SyachOS, разбор —
# в rg52-perf.sh.
#
# rg52-gpucap.sh - регулятор потолка процессора при перегреве графики (служба
# rg52_gpucap из rg52-perf.rc).
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-perf.sh:system/bin/rg52-perf.sh \
    device/rg52mini/rg52-gpucap.sh:system/bin/rg52-gpucap.sh \
    device/rg52mini/rg52-perf.rc:system/etc/init/rg52-perf.rc

# Почти пустая батарея: при напряжении около 3,66 В пик тока всех ядер вместе с
# включением усилителя динамика перезапускает консоль (так и выглядела
# перезагрузка при отключении USB на ревизии A). Служба выключает звук зарядки и
# при низком напряжении ограничивает громкость динамика; потолок процессора через
# rg52-perf.sh есть, но по умолчанию выключен. Разбор - в rg52-lowbat.sh.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-lowbat.sh:system/bin/rg52-lowbat.sh \
    device/rg52mini/rg52-lowbat.rc:system/etc/init/rg52-lowbat.rc

# Размер zram. Vendor заводит его на 100 % памяти (fstab.rk30board,
# zramsize=100%), и при таком объёме ядро набивает только его, а до файла
# подкачки очередь не доходит никогда: сжатые страницы продолжают занимать ту же
# физическую память. Мерили на игре, которой нужно около 1,8 ГБ (память 2 ГБ,
# файл подкачки 2 ГБ): при zram 1,9 ГБ её убивали через минуту, при 512 МБ — через
# три, при выключенном zram она играет. Разбор — в самом скрипте.
#
# 512 МБ и файл подкачки идут парой: по отдельности 512 МБ означали бы, что
# подкачки стало меньше, чем было (0,5 ГБ вместо 1,9), а вместе получается
# 2,5 ГБ, из которых память занимают только 512 МБ.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-zram.sh:system/bin/rg52-zram.sh \
    device/rg52mini/rg52-zram-wb.sh:system/bin/rg52-zram-wb.sh \
    device/rg52mini/rg52-zram.rc:system/etc/init/rg52-zram.rc

# Сброс кэша оверлеев ресурсов (/data/resource-cache) при первой загрузке после
# обновления системы: в оболочке nano устаревший файл соответствия пересоздать
# некому, и оверлей framework-res молча отбрасывался. Разбор - в rg52-idmap.sh.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-idmap.sh:system/bin/rg52-idmap.sh \
    device/rg52mini/rg52-idmap.rc:system/etc/init/rg52-idmap.rc

# Подкачка: zram на всю память, файла подкачки нет.
#
# Это заводское поведение Android, и выбрано оно осознанно, с известной ценой.
# Замеры на игре, которой нужно около 1,8 ГБ при 2 ГБ памяти, отрезками по
# девять минут:
#
#   zram во всю память, без файла   - игра умирает за ~2 минуты, и убийца по
#                                     дороге сносит лаунчер, microG и магазин;
#                                     969 МБ данных в zram занимают 420 МБ ОЗУ,
#                                     свободными остаются 48 МБ, thrashing 253%
#   zram 256 МБ zstd + файл 2 ГБ    - играет; на карту 1,38 ГБ, свободно 177 МБ
#   только файл 2 ГБ                - играет плавнее всего; на карту 1,41 ГБ
#
# Почему всё же zram. Тяжёлая игра здесь - исключение: обычная нагрузка это
# эмуляторы и небольшие приложения, которым сжатия в памяти хватает с запасом, а
# карта при этом не изнашивается вовсе. Для исключений есть переключатель прямо
# в меню выключателя ("Swap Mode"), который меняет режим без перезагрузки.
#
# Чего этот режим НЕ делает: файл подкачки ему не страховка. Страницы попадают в
# файл только когда zram упёрся в свой потолок, а при потолке во всю память
# этого не случается - убийца срабатывает раньше. Поэтому пара "большой zram +
# файл" ведёт себя как zram без файла (проверено: 512 МБ с файлом игру тоже не
# спасают), и в меню режим "вместе" намеренно берёт небольшой zram.
#
# Алгоритм zstd, а не заводской lz4: на тех же данных он держит 268 МБ в 74 МБ
# памяти против 105 МБ у lz4.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.rg52.zswap.enabled=0 \
    persist.rg52.zswap.max_pool_percent=20 \
    persist.rg52.zswap.algo=zstd \
    persist.rg52.zram.size_pct=100 \
    persist.rg52.zram.algo=zstd \
    persist.rg52.zram.backing_mb=0 \
    persist.rg52.zram.wb_threshold_mb=300 \
    persist.gammaos.swap.size_mb=0 \
    persist.rg52.perf.remember_mode=1

# Сборщик мусора ART с уплотнением (userfaultfd CMC) здесь не включается —
# у GammaOS для этого свой рычаг, и он снаружи.
#
# В device/phh/treble/lineage_tv_arm64_bvN.mk стоит развилка по GAMMAOS_BOOT_GC:
# пусто -> PRODUCT_ENABLE_UFFD_GC := true (уплотняющий), cc -> false
# (копирующий). Два варианта существуют потому, что GSI не несёт ядра, а
# сборщик выбирает ядро: с userfaultfd работает CMC, без него ART откатывается
# на копирующий с барьерами чтения. Загрузочный образ бывает только под один
# из них, и если он не совпал со средой выполнения, проверка ValidateOatFile
# падает и zygote пересобирает весь boot classpath при каждой загрузке.
#
# Выбирается это скриптом сборки: buildtv.sh — уплотняющий, buildtv_cc.sh —
# копирующий. Присваивать PRODUCT_ENABLE_UFFD_GC здесь бесполезно: значение из
# base.mk приходит раньше, а art_config.mk берёт firstword.

# Видимость телефонных приложений в магазинах. Разбор - в самом файле,
# device/rg52mini/rg52-features.xml. Свойство задаётся явно, чтобы состояние
# было видно в getprop, а не выводилось из отсутствия строки.
PRODUCT_COPY_FILES += \
    device/rg52mini/rg52-features.xml:system/etc/permissions/rg52-features.xml

PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.rg52.tv_only=false

# Подсветка стиков. GammaOS рассчитывает на vendor-службу gammargb, которой в
# нашем vendor нет, - её место занимает rg52-ledd (device/rg52mini/ledd): она
# читает те же свойства и шлёт команды микроконтроллеру подсветки по UART1.
# UART1 включается в дереве устройства (tools/mk-sdimg.sh).
PRODUCT_PACKAGES += \
    rg52-ledd

# Режим «геймпад для компьютера»: консоль по USB видна как проводной геймпад Xbox 360
# (device/rg52mini/xpad). Включается в выборе режима USB - экран USB в Настройках и USB
# Settings в nano, выключается долгим нажатием выключателя (PhoneWindowManager). Нужна
# правка FunctionFS в ядре (класс-дескриптор 0x21 у интерфейса класса производителя).
PRODUCT_PACKAGES += \
    rg52-xpad

# adb remount: overlay из /cache/overlay поднимается на каждой загрузке
# (device/rg52mini/remount). Init первого этапа из initrd вендора (user-сборка) этого
# не делает. Без /cache/overlay служба сразу выходит.
PRODUCT_PACKAGES += \
    rg52-overlay-mount

# Свойства GammaOS для такой подсветки. Контроллер знает 7 цветов и несколько
# уровней яркости, отдельно левым и правым стиком не управляет:
#   split=0, color_split=0  - раздельных цветов нет;
#   effect1..3.supported    - эффект 1 «бегущий огонь» (заводской режим
#                             стоковой прошивки), 2 - дыхание, 3 - дыхание
#                             своим цветом; 4 и 5 не предлагаются;
#   effect=1                - по умолчанию как в стоковой прошивке;
#   enable=1                - поток сэмплера SurfaceFlinger создаётся только
#                             если свойство включено к его старту;
#   use_hwc=0, use_re_readback=1 - источник сэмплера, как у всех vendor GammaOS;
#   fade.enable=false, fps=4 - в режиме «цвет по экрану» сэмплер пишет
#                             persist-свойство на каждый шаг, а это запись на
#                             карту; плавности контроллер всё равно не умеет.
# Цвет - без решётки: при разборе продукта значение не раз проходит через
# eval, и решётка там начинает комментарий, даже экранированная. Все, кто
# читает это свойство, понимают цвет и без неё.
PRODUCT_SYSTEM_DEFAULT_PROPERTIES += \
    persist.gammaos.rgb.enable=1 \
    persist.gammaos.rgb.use_hwc=0 \
    persist.gammaos.rgb.use_re_readback=1 \
    persist.gammaos.rgb.fade.enable=false \
    persist.gammaos.rgb.fps=4 \
    persist.gammaos.rgb.split=0 \
    persist.gammaos.rgb.color_split=0 \
    persist.gammaos.rgb.scale_with_brightness=1 \
    persist.gammaos.rgb.effect1.supported=1 \
    persist.gammaos.rgb.effect2.supported=1 \
    persist.gammaos.rgb.effect3.supported=1 \
    persist.gammaos.rgb.effect=1 \
    persist.gammaos.primary.rgb_hex_custom=FF0000
