#!/system/bin/sh
for f in /system/lib/soundfx/libmonopan.so /system/lib64/soundfx/libmonopan.so \
         /vendor/lib/soundfx/libmonopan.so /vendor/lib64/soundfx/libmonopan.so; do
  [ -f "$f" ] && chcon u:object_r:system_lib_file:s0 "$f" 2>/dev/null
done
for f in /vendor/etc/audio_effects.xml /vendor/etc/audio/sku_taro/audio_effects.xml; do
  [ -f "$f" ] && chcon u:object_r:vendor_configs_file:s0 "$f" 2>/dev/null
done
echo "MonoPan: boot 1.0.0" >> /dev/kmsg 2>/dev/null
