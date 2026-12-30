#!/bin/sh
# Decodes H.264 clips made by ffmpeg with libx264 in many coding modes, plain and in MP4, with
# the decoder of apps/lib (build/tools/test_h264) and compares every picture with ffmpeg's own.
# Without ffmpeg and libx264 on the build machine the check is skipped.
#
# check_video.sh TEST_H264 WORK_FOLDER
set -e
test_h264=$1
work=$2
if ! command -v ffmpeg >/dev/null || ! ffmpeg -hide_banner -encoders 2>/dev/null | grep -q libx264; then
    echo "SKIP video decoder: ffmpeg with libx264 is not installed"
    exit 0
fi
mkdir -p "$work"
clip() { # name source x264-options [seconds] [profile]
    if [ ! -s "$work/$1.yuv" ]; then
        ffmpeg -v error -y -f lavfi -i "$2" -t "${4:-1}" -c:v libx264 -profile:v "${5:-main}" \
            -x264-params "$3" -pix_fmt yuv420p "$work/$1.264"
        ffmpeg -v error -y -i "$work/$1.264" -f rawvideo -pix_fmt yuv420p "$work/$1.yuv"
    fi
    "$test_h264" "$work/$1.264" "$work/$1.yuv" > "$work/$1.log" || { cat "$work/$1.log"; echo "FAIL video $1"; exit 1; }
    echo "PASS video $1: $(tail -1 "$work/$1.log")"
}
clip intra "testsrc2=size=176x144:rate=25" "keyint=1"
clip main "testsrc2=size=320x240:rate=25" "bframes=3:b-pyramid=normal:ref=3:weightp=2:direct=auto" 2
clip big "mandelbrot=size=854x480:rate=30" "bframes=3:ref=4" 1
clip temporal "testsrc2=size=320x240:rate=25" "bframes=3:direct=temporal:ref=4:b-pyramid=none"
clip weights "testsrc2=size=320x240:rate=25,fade=in:0:20" "bframes=3:weightb=1:weightp=2:ref=3"
clip slices "mandelbrot=size=352x288:rate=25" "slices=5:bframes=2:ref=2:deblock=-2,3"
clip intra_constrained "testsrc2=size=320x240:rate=25" "constrained-intra=1:bframes=2"
clip refs "mandelbrot=size=320x240:rate=25" "ref=16:bframes=4:b-pyramid=strict" 2
clip quality "testsrc2=size=176x144:rate=25" "qp=1:bframes=2"
clip baseline "testsrc2=size=320x240:rate=25" "ref=3" 1 baseline
clip cavlc "mandelbrot=size=352x288:rate=25" "cabac=0:slices=3:bframes=3:ref=2:weightb=1:direct=temporal"
# Sharp colors and four references: x264's weighted P frames pick a luma log2 denominator of 7,
# whose default weight 128 (for the references without weights) once overflowed 8 bits
clip denom7 "life=size=320x240:rate=30:mold=10:ratio=0.3:death_color=#00ff00:life_color=#ff0000" "ref=4:bframes=3" 2
# QP 0 makes libx264 code losslessly (High 4:4:4 Predictive, transform bypass), which the
# decoder does not do: the stream must be refused, not shown as wrong pictures
if [ ! -s "$work/lossless.264" ]; then
    ffmpeg -v error -y -f lavfi -i "testsrc2=size=176x144:rate=25" -t 0.2 -c:v libx264 -x264-params "qp=0" \
        -pix_fmt yuv420p "$work/lossless.264"
fi
"$test_h264" "$work/lossless.264" /dev/null > "$work/lossless.log" || true
grep -q "(type 7): error -2" "$work/lossless.log" || # H264_UNSUPPORTED on the SPS
    { cat "$work/lossless.log"; echo "FAIL video lossless: not refused"; exit 1; }
echo "PASS video lossless: the transform bypass of QP 0 is refused"
# 40 seconds with the sets repeated before every keyframe (open GOP), as long videos and MP4
# fragments have them: frame_num wraps and a repeated SPS comes while a picture is unfinished
clip long "testsrc2=size=256x144:rate=30" "keyint=60:open-gop=1:bframes=3:ref=4:b-pyramid=normal" 40
# The same video in a whole MP4 file and in a fragmented one, as Media Source Extensions get it
for kind in whole fragmented; do
    flags=""
    [ $kind = fragmented ] && flags="-movflags frag_keyframe+empty_moov+default_base_moof"
    if [ ! -s "$work/$kind.mp4" ]; then
        ffmpeg -v error -y -i "$work/main.264" -f lavfi -i "sine=frequency=440:duration=2" -map 0:v -map 1:a -c:v copy \
            -c:a aac -t 2 $flags "$work/$kind.mp4"
    fi
    "$test_h264" "$work/$kind.mp4" "$work/main.yuv" > "$work/$kind.log" || { cat "$work/$kind.log"; echo "FAIL video $kind MP4"; exit 1; }
    grep -q "codec mp4a.40.2" "$work/$kind.log" || { cat "$work/$kind.log"; echo "FAIL video $kind MP4 audio track"; exit 1; }
    echo "PASS video $kind MP4: $(tail -1 "$work/$kind.log")"
done
