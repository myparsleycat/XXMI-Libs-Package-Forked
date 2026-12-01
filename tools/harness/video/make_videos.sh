#!/bin/bash
# make_videos.sh: the test videos of case/, with ffmpeg. Frame N of frames.mp4
# is the colour (8N + 4, 251 - 8N, 128); stacked.mp4 has (100, 150, 200) over
# an alpha of 8N + 4 in its bottom half. Both are 30 frames at 30 fps.
# long.mp4 repeats the colours of frames.mp4 for 900 frames at 30 fps.
# audio.mp4 is frames.mp4 with two seconds of silence, which makes the file
# twice as long as its video. offset.mkv is frames.mp4 in Matroska with its
# timestamps starting at half a second; Media Foundation gives its frame rate
# as 15 fps. gap.mp4 holds a blue sample across a timestamp gap from 0.233 s
# to 10.033 s, then shows red.
# tail.mp4 extends the last sample of frames.mp4 to 3 s. ordinal.mp4
# omits sample 3 without closing its timestamp gap.
# bframes.mp4 has four colours at 4 fps, with two B-frames and an MP4 edit
# list that skips the half-second composition delay.
cd "$(dirname "$0")/case" || exit 1
encode="-c:v libx264 -preset veryslow -crf 8 -g 10 -bf 0 -pix_fmt yuv420p -colorspace bt709 -color_primaries bt709 -color_trc bt709 -color_range tv"
ffmpeg -v error -y -f lavfi -i "color=c=black:s=128x128:r=30:d=1,format=gbrp,geq=r='8*N+4':g='251-8*N':b='128'" \
	-vf "scale=out_color_matrix=bt709:out_range=tv" $encode frames.mp4 || exit 1
ffmpeg -v error -y -f lavfi -i "color=c=black:s=128x128:r=30:d=30,format=gbrp,geq=r='8*mod(N,30)+4':g='251-8*mod(N,30)':b='128'" \
	-vf "scale=out_color_matrix=bt709:out_range=tv" $encode long.mp4 || exit 1
ffmpeg -v error -y -f lavfi -i "color=c=black:s=128x256:r=30:d=1,format=gbrp,geq=r='if(lt(Y,128),100,8*N+4)':g='if(lt(Y,128),150,8*N+4)':b='if(lt(Y,128),200,8*N+4)'" \
	-vf "scale=out_color_matrix=bt709:out_range=tv" $encode stacked.mp4 || exit 1
ffmpeg -v error -y -i frames.mp4 -f lavfi -i "anullsrc=r=48000:cl=mono:d=2" -map 0:v -map 1:a -c:v copy -c:a aac audio.mp4 || exit 1
ffmpeg -v error -y -i frames.mp4 -c copy -output_ts_offset 0.5 offset.mkv || exit 1
ffmpeg -v error -y -f lavfi -i "color=c=black:s=128x128:r=30:d=20,format=gbrp,geq=r='if(lt(N,8),0,255)':g=0:b='if(lt(N,8),255,0)'" \
	-vf "select='not(between(t,0.25,10))',scale=out_color_matrix=bt709:out_range=tv" -fps_mode vfr $encode gap.mp4 || exit 1
ffmpeg -v error -y -i frames.mp4 -c copy -bsf:v "setts=duration='if(eq(N,29),DURATION*61,DURATION)'" tail.mp4 || exit 1
ffmpeg -v error -y -i frames.mp4 -vf "select='not(eq(n,3))'" -fps_mode vfr $encode ordinal.mp4 || exit 1
ffmpeg -v error -y -f lavfi -i "color=c=black:s=128x128:r=4:d=1,format=gbrp,geq=r='64*N+4':g='251-64*N':b='128'" \
	-vf "scale=out_color_matrix=bt709:out_range=tv" $encode -bf 2 -b_strategy 0 -sc_threshold 0 -use_editlist 1 bframes.mp4 || exit 1
ffmpeg -v error -y -f lavfi -i 'color=c=red:s=3840x2160:r=30:d=0.35' \
	-c:v libx264 -preset ultrafast -g 10 -bf 0 -pix_fmt yuv420p concurrent.mp4 || exit 1
ls -l frames.mp4 long.mp4 stacked.mp4 audio.mp4 offset.mkv gap.mp4 tail.mp4 ordinal.mp4 bframes.mp4 concurrent.mp4
