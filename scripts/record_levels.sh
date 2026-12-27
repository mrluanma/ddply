#!/bin/bash
# 批量录制关卡视频：一关一个文件。临时文件按关卡编号隔离，可并行。
cd /Users/fghzpqm/projects/matchx/ddply
mkdir -p recordings/levels
START=${1:-1}
END=${2:-100}
for n in $(seq $START $END); do
  out="recordings/levels/level-$(printf %03d $n).mp4"
  if [ -f "$out" ]; then echo "level $n skip (exists)"; continue; fi
  tv="/tmp/ddply-lv$N-v.mp4"; ta="/tmp/ddply-lv$N-a.raw"
  tv="/tmp/ddply-lv${n}-v.mp4"; ta="/tmp/ddply-lv${n}-a.raw"
  rm -f "$tv" "$ta"
  DDPLY_LEVEL=$n DDPLY_AUTO=1 DDPLY_VIDEO="$tv" \
    DDPLY_AUDIO_OFFLINE=1 DDPLY_AUDIO_WAV="$ta" \
    build/ddply.app/Contents/MacOS/ddply >/dev/null 2>&1
  if [ -f "$tv" ] && [ -f "$ta" ]; then
    ffmpeg -y -v error -i "$tv" -f f32le -ar 44100 -ac 2 -i "$ta" \
      -c:v copy -c:a aac -b:a 128k -shortest "$out" 2>/dev/null
    dur=$(ffprobe -v error -show_entries format=duration -of csv=p=0 "$out" 2>/dev/null)
    echo "level $n done (${dur%.*}s)"
    rm -f "$tv" "$ta"
  else
    echo "level $n FAILED"
  fi
done
echo "=== batch complete ==="
