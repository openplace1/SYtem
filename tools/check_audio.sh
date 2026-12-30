#!/bin/sh
# Encodes sound with ffmpeg's AAC encoder in many ways (short windows, TNS, M/S and intensity
# stereo, noise substitution, several rates, mono, loud, fragmented MP4), decodes it with the
# decoder of apps/lib (build/tools/test_aac) and compares it with ffmpeg's own decoding by its
# signal-to-noise ratio. Without ffmpeg on the build machine the check is skipped.
#
# check_audio.sh TEST_AAC WORK_FOLDER
set -e
test_aac=$1
work=$2
if ! command -v ffmpeg >/dev/null; then
    echo "SKIP audio decoder: ffmpeg is not installed"
    exit 0
fi
mkdir -p "$work"
source="$work/source.wav"
if [ ! -s "$source" ]; then
    # Chirps that start and stop at once (short windows), tones and noise
    ffmpeg -v error -y -f lavfi -i "aevalsrc=exprs='0.5*sin(2*PI*(200+2000*t)*t)*lt(mod(t,0.5),0.05)+0.3*sin(2*PI*330*t)|0.4*(random(0)-0.5)+0.3*sin(2*PI*660*t)*lt(mod(t,0.3),0.02)':s=44100:d=3" "$source"
fi
clip() { # name minimum-dB source ffmpeg-options
    name=$1 limit=$2 input=$3
    shift 3
    if [ ! -s "$work/$name.pcm" ]; then
        ffmpeg -v error -y -i "$input" -c:a aac "$@" "$work/$name.mp4"
        ffmpeg -v error -y -i "$work/$name.mp4" -f s16le "$work/$name.pcm"
    fi
    "$test_aac" "$work/$name.mp4" "$work/$name.pcm" "$limit" > "$work/$name.log" || { cat "$work/$name.log"; echo "FAIL audio $name"; exit 1; }
    echo "PASS audio $name: $(tail -1 "$work/$name.log")"
}
clip stereo 70 "$source" -aac_pns 0 -b:a 128k
clip low_rate 70 "$source" -aac_pns 0 -b:a 48k
clip no_tns_is 70 "$source" -aac_pns 0 -aac_tns 0 -aac_is 0
# Noise substitution makes its own noise, so only most of the sound is the same
clip noise 40 "$source" -b:a 32k
clip mono 70 "$source" -aac_pns 0 -ac 1
clip rate_8000 70 "$source" -aac_pns 0 -ar 8000
clip rate_48000 70 "$source" -aac_pns 0 -ar 48000
clip fragmented 70 "$source" -aac_pns 0 -movflags frag_keyframe+empty_moov+default_base_moof -frag_duration 500000
if [ ! -s "$work/loud.wav" ]; then
    ffmpeg -v error -y -f lavfi -i "aevalsrc=exprs='1.2*sin(2*PI*100*t)|-1.5*sin(2*PI*3000*t)':s=44100:d=2" "$work/loud.wav"
fi
clip loud 70 "$work/loud.wav" -aac_pns 0 -b:a 256k
