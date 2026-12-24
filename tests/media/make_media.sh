#!/bin/bash
# Makes the streams that the pretend encoders in encoders.cpp give out: 3 white pictures, and a click of 3 samples at the same
# moment, over a quiet tone. The first time at picture 47, then every 97 pictures. 24 seconds.
# Usage: make_media.sh <folder>
#
#   pictures-<fps>.h264                  1280x720, no B pictures, each picture begins with a delimiter. Key frames every 60
#                                        pictures and at 437, 701 and 713, as if a new attempt had asked for them
#   sound-<fps>-<rate>-<delay>.aac       stereo at 192 kbit/s, as ADTS. <delay>: how many samples the encoder starts late.
#                                        2048 is Google's encoder on Android, 0 is the one of Windows
set -euo pipefail
FOLDER=${1:?Usage: make_media.sh <folder>}
SECONDS_LONG=24
OWN_DELAY=1024  # of ffmpeg's AAC encoder, in samples

run_ffmpeg() { ffmpeg -nostdin -v error -y "$@"; }

for fps in 60 30; do
    run_ffmpeg -f lavfi -i "testsrc2=size=1280x720:rate=$fps:duration=$SECONDS_LONG" \
        -vf "drawbox=color=white:t=fill:enable='gte(n,47)*lt(mod(n-47,97),3)',format=yuv420p" \
        -c:v libx264 -preset veryfast -b:v 6M -maxrate 6M -bufsize 6M -bf 0 -g 60 -sc_threshold 0 -x264-params aud=1 \
        -forced-idr 1 -force_key_frames "expr:eq(n,437)+eq(n,701)+eq(n,713)" "$FOLDER/pictures-$fps.h264"
    for rate in 48000 44100; do
        # Silence in front makes ffmpeg's encoder as late as the others. One second more than the pictures: the recorder too
        # goes on with the sound until all pictures have theirs.
        for delay in 2048 1600 1024; do
            first="(t-$((delay - OWN_DELAY))/$rate-47/$fps+0.5/$rate)"  # half a sample more, against rounding
            click="0.8*gte($first,0)*lt(mod($first,97/$fps),3/$rate)"
            sound="$click+0.02*sin(2*PI*440*t)"
            run_ffmpeg -f lavfi -i "aevalsrc=exprs='$sound|$sound':sample_rate=$rate:duration=$((SECONDS_LONG + 1))" \
                -c:a aac -b:a 192k "$FOLDER/sound-$fps-$rate-$delay.aac"
        done
        # Without its first packet, 1024 samples, the stream has no delay at all.
        run_ffmpeg -i "$FOLDER/sound-$fps-$rate-1024.aac" -c copy -bsf:a "noise=drop=eq(n\,0)" "$FOLDER/sound-$fps-$rate-0.aac"
        rm "$FOLDER/sound-$fps-$rate-1024.aac"
    done
done
