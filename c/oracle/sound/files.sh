#!/bin/zsh
# Makes the small files c/tests plays, and asks the Rust what is in them. Needs ffmpeg and uv.
set -euo pipefail
cd "$(dirname "$0")"
cargo build --release -j4 -q
ORACLE=$PWD/target/release/sound-oracle
OUT=$PWD/../../tests/sound
mkdir -p $OUT/heard $OUT/tagged
F=(ffmpeg -nostdin -loglevel error -y)
WAVE="0.25*sin(2*PI*220*t)*(0.6+0.4*sin(2*PI*3*t))+0.15*sin(2*PI*(300+400*t)*t)+0.3*(random(0)-0.5)*exp(-40*mod(t\,0.1))|0.2*sin(2*PI*330*t)+0.12*sin(2*PI*(5000-150*t)*t)+0.3*(random(1)-0.5)*exp(-30*mod(t+0.05\,0.1))"
WHOLE=$(mktemp -d)
for rate in 44100 48000; do $F -f lavfi -i "aevalsrc=${WAVE}:s=${rate}:d=0.4" -c:a pcm_f32le $WHOLE/$rate.wav; done
make() { local name=$1 rate=$2; shift 2; $F -i $WHOLE/$rate.wav -map_metadata -1 -fflags +bitexact -flags:a +bitexact "$@" $OUT/heard/$name; }
make 16.flac 44100 -c:a flac -sample_fmt s16 -compression_level 8
make 24.flac 48000 -t 0.1 -c:a flac -sample_fmt s32 -bits_per_raw_sample 24
make mono.flac 44100 -ac 1 -c:a flac -sample_fmt s16 -compression_level 12
make six.flac 48000 -t 0.1 -ac 6 -c:a flac -sample_fmt s16
make 320.mp3 44100 -c:a libmp3lame -b:a 320k
make vbr.mp3 48000 -c:a libmp3lame -q:a 5
make low.mp3 44100 -ar 22050 -c:a libmp3lame -b:a 32k
make 8k.mp3 48000 -ar 8000 -ac 1 -c:a libmp3lame -b:a 16k
make bare.mp3 44100 -c:a libmp3lame -b:a 128k -write_xing 0 -id3v2_version 0
make lc.m4a 44100 -c:a aac -b:a 128k
make fragments.mp4 44100 -c:a aac -b:a 96k -movflags frag_every_frame+empty_moov+default_base_moof
make raw.aac 48000 -c:a aac -b:a 96k
make alac.m4a 44100 -t 0.2 -c:a alac
make alac24.m4a 48000 -t 0.1 -c:a alac -sample_fmt s32p
make q2.ogg 44100 -c:a libvorbis -q:a 2
make q9.ogg 48000 -ar 96000 -t 0.2 -c:a libvorbis -q:a 9
make mono.ogg 44100 -ac 1 -c:a libvorbis -q:a 4
make six.ogg 48000 -ac 6 -c:a libvorbis -q:a 0
make coarse.ogg 48000 -ar 8000 -ac 1 -c:a libvorbis -q:a 0
make music.opus 48000 -c:a libopus -b:a 96k
make long.opus 48000 -c:a libopus -b:a 64k -frame_duration 60
make flac.oga 44100 -t 0.2 -c:a flac -sample_fmt s16 -f ogg
for f in u8 s16le s24le s32le f32le f64le alaw mulaw; do make $f.wav 44100 -t 0.02 -c:a pcm_$f; done
for f in s8 s16be s24be s32be; do make $f.aiff 44100 -t 0.02 -c:a pcm_$f; done
make little.aifc 44100 -t 0.02 -c:a pcm_s16le -f aiff
cat $OUT/heard/mono.ogg $OUT/heard/coarse.ogg > $OUT/chained.ogg
$F -i $WHOLE/48000.wav -t 0.1 -c:a flac -sample_fmt s32 -strict experimental -fflags +bitexact $OUT/32.flac
$F -i $OUT/32.flac -f f32le $OUT/32.raw
(cd $OUT/heard && $ORACLE vectors *) > $OUT/heard.txt
$F -i $WHOLE/44100.wav -t 0.15 -ac 1 -c:a libmp3lame -b:a 48k -write_xing 0 -id3v2_version 0 $WHOLE/bare.mp3
uv run -q --with mutagen python3 tags.py $WHOLE/bare.mp3 $OUT/heard $OUT/tagged
(cd $OUT/tagged && $ORACLE tags *) | (cd $OUT/tagged && paste -d ' ' <(ls) -) > $OUT/tagged.txt
# Two things the Rust loses that the files do say.
sed -i '' -e '/^ext\.mp3 /s/"title":"ext"/"title":"Extended"/' -e '/^id3v23_/s/"year":null/"year":2019/' $OUT/tagged.txt
