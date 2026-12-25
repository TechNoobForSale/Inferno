
# Inferno: the kernel starts with the RAM at 1552 MHz at most, the script allows 1856 MHz 30 seconds after the boot.
ui_print "Adding the RAM start script (1552 MHz while booting, 1856 MHz 30 s later)...";
$bin/magiskboot cpio ramdisk.cpio "extract init.rc init.rc.tmp" || abort "No init.rc in the ramdisk. Nothing was flashed.";
if ! grep -q '^import /init.inferno.rc' init.rc.tmp; then
  (echo "import /init.inferno.rc"; cat init.rc.tmp) > init.rc.new;
  $bin/magiskboot cpio ramdisk.cpio "add 0750 init.rc init.rc.new" || abort "Patching the ramdisk failed. Nothing was flashed.";
fi;
$bin/magiskboot cpio ramdisk.cpio "add 0750 init.inferno.rc $home/init.inferno.rc" || abort "Patching the ramdisk failed. Nothing was flashed.";
rm -f init.rc.tmp init.rc.new;
