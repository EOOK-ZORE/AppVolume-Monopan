#!/system/bin/sh
SKIPUNZIP=0

ui_print "- MonoPan 1.1.0 · 合并声道与可选左右增益"
model=$(getprop ro.product.model)
platform=$(getprop ro.board.platform)
ui_print "- 机型 $model / 平台 $platform"
if { [ "$model" != "Lenovo TB-9707F" ] && [ "$model" != "TB-9707F" ]; } ||
   [ "$platform" != "kona" ]; then
  ui_print "************************************************"
  ui_print "! 兼容性警告：当前机型或平台未经验证！"
  ui_print "! 静态 audio_effects.xml 仅适配 Lenovo TB-9707F / kona。"
  ui_print "! 覆盖其他设备的音效配置可能导致音效丢失或无声。"
  ui_print "************************************************"
fi

for dir in system/lib system/lib64 system/vendor/lib system/vendor/lib64; do
  file="$MODPATH/$dir/soundfx/libmonopan.so"
  [ -s "$file" ] || abort "! 缺少音效库或文件为空：$file"
  chmod 0644 "$file" || abort "! 无法设置 0644 权限：$file"
  if ! chcon u:object_r:system_lib_file:s0 "$file"; then
    ui_print "! 无法设置 system_lib_file，尝试 vendor_file：$file"
    chcon u:object_r:vendor_file:s0 "$file" || ui_print "! SELinux 上下文设置失败：$file"
  fi
done

for xml in audio_effects.xml audio/sku_taro/audio_effects.xml; do
  file="$MODPATH/system/vendor/etc/$xml"
  [ -s "$file" ] || abort "! 缺少音效配置或文件为空：$file"
  chmod 0644 "$file" || abort "! 无法设置 0644 权限：$file"
  chcon u:object_r:vendor_configs_file:s0 "$file" || ui_print "! 无法设置 vendor_configs_file：$file"
done
