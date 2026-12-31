#!/system/bin/sh
# 此时 Magisk 尚未挂载覆盖层，只操作模块自己的文件。
MODDIR=${0%/*}
for dir in system/lib system/lib64 system/vendor/lib system/vendor/lib64; do
  file="$MODDIR/$dir/soundfx/libmonopan.so"
  [ -f "$file" ] || continue
  chcon u:object_r:system_lib_file:s0 "$file" || chcon u:object_r:vendor_file:s0 "$file"
done
for xml in audio_effects.xml audio/sku_taro/audio_effects.xml; do
  file="$MODDIR/system/vendor/etc/$xml"
  [ -f "$file" ] || continue
  chcon u:object_r:vendor_configs_file:s0 "$file"
done
