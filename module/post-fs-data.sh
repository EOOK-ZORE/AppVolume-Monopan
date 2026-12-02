#!/system/bin/sh
for f in /system/lib/soundfx/libmonopan.so /system/lib64/soundfx/libmonopan.so \
         /vendor/lib/soundfx/libmonopan.so /vendor/lib64/soundfx/libmonopan.so; do
  [ -f "$f" ] && chcon u:object_r:system_lib_file:s0 "$f" 2>/dev/null
done
for f in /vendor/etc/audio_effects.xml /vendor/etc/audio/sku_taro/audio_effects.xml /vendor/etc/audio_effects.conf; do
  [ -f "$f" ] && chcon u:object_r:vendor_configs_file:s0 "$f" 2>/dev/null
done
[ -f /system/etc/audio_effects.conf ] && chcon u:object_r:system_file:s0 /system/etc/audio_effects.conf 2>/dev/null
echo "MonoPan: boot 1.9" >> /dev/kmsg 2>/dev/null
