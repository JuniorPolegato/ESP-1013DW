#!/bin/bash
set -e
cd assets

play() {  # $1 = input, $2 = output
  magick "$1" -resize 1280x720^ -gravity center -extent 1280x720 \
    \( -size 180x126 xc:none -fill '#FF0000' -draw 'roundrectangle 0,0 179,125 30,30' \
       -fill white -draw 'polygon 65,33 65,93 125,63' \) \
    -gravity center -composite -quality 85 "$2"
}

for id in p6Ic0kGyKH4 Z-k6cikpUWA hur-9sIUNOY wd3hwjM1l9Y; do
  wget -q "https://img.youtube.com/vi/$id/maxresdefault.jpg" -O "/tmp/$id.jpg" ||
  wget -q "https://img.youtube.com/vi/$id/hqdefault.jpg"     -O "/tmp/$id.jpg"
  play "/tmp/$id.jpg" "yt_${id}_play.jpg"
  rm -f "/tmp/$id.jpg"
done

play esp32_c3_i2c_fpga_update.png esp32_c3_i2c_fpga_update_play.jpg
cd ..

sed -i -E \
  -e 's#https://img\.youtube\.com/vi/([A-Za-z0-9_-]+)/hqdefault\.jpg#assets/yt_\1_play.jpg#g' \
  -e 's#assets/esp32_c3_i2c_fpga_update\.png\)#assets/esp32_c3_i2c_fpga_update_play.jpg)#g' \
  README.md

grep -n 'youtube' README.md
