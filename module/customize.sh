#!/system/bin/sh
SKIPUNZIP=0
# 关键：用 system_lib_file（dlopen 需要 execute），并同时铺到 4 个 soundfx 目录
for f in system/lib/soundfx/libmonopan.so system/lib64/soundfx/libmonopan.so \
         system/vendor/lib/soundfx/libmonopan.so system/vendor/lib64/soundfx/libmonopan.so; do
  [ -f "$MODPATH/$f" ] || continue
  chmod 644 "$MODPATH/$f"
  chcon u:object_r:system_lib_file:s0 "$MODPATH/$f" 2>/dev/null || \
  chcon u:object_r:vendor_file:s0 "$MODPATH/$f" 2>/dev/null || true
done
find "$MODPATH/system" -type f \( -name "audio_effects.xml" -o -name "audio_effects.conf" \) | while read f; do
  chmod 644 "$f"
  case "$f" in
    *"/system/system/"*) chcon u:object_r:system_file:s0 "$f" 2>/dev/null || true ;;
    *) chcon u:object_r:vendor_configs_file:s0 "$f" 2>/dev/null || true ;;
  esac
done
ui_print "- MonoPan 2.6：合并声道生效（64 字节 SET_CONFIG 布局）"
