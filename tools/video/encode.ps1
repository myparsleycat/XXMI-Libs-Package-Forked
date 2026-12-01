<#
.SYNOPSIS
Encodes a frame sequence or a video into a file for a type = Video resource.

.DESCRIPTION
Needs ffmpeg on the PATH. The output is 4:2:0 BT.709 limited range. The first
output frame at least half a second after each forced keyframe is also a
keyframe. H.264 and HEVC use at most three reference frames.

.PARAMETER InputPath
A folder of numbered frames (DDS, PNG, ...) or a video file.

.PARAMETER Pattern
The frame file names in the folder, in ffmpeg's printf form. Default %03d.dds.

.PARAMETER Fps
The input frame rate for an image sequence. Default 60.

.PARAMETER OutputPath
The file to write. Defaults to video.mp4 in the input folder or beside the input file.

.PARAMETER Crf
Quality, lower is better and larger. Default 18 for H.264, 30 for AV1.

.PARAMETER Codec
h264: decoded by the GPU on every system. hevc: smaller, needs the HEVC Video
Extensions. av1: smallest, needs the AV1 Video Extension and a GPU with AV1
decoding.

.PARAMETER Alpha
Puts the alpha of the frames under their colour (alpha = stacked).

.EXAMPLE
.\encode.ps1 "C:\Mods\Rina" -Fps 60 -OutputPath "C:\Mods\Rina video\rina.mp4"
#>
param(
	[Parameter(Mandatory = $true)][string]$InputPath,
	[string]$Pattern = '%03d.dds',
	[double]$Fps = 60,
	[string]$OutputPath,
	[int]$Crf = -1,
	[ValidateSet('h264', 'hevc', 'av1')][string]$Codec = 'h264',
	[switch]$Alpha
)

$ErrorActionPreference = 'Stop'
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) {
	throw 'ffmpeg was not found on the PATH'
}

$folder = Test-Path -LiteralPath $InputPath -PathType Container
if (-not $OutputPath) {
	$inputDirectory = if ($folder) {
		$InputPath
	} else {
		[IO.Path]::GetDirectoryName((Get-Item -LiteralPath $InputPath).FullName)
	}
	$OutputPath = Join-Path $inputDirectory 'video.mp4'
}

$inputArgs = if ($folder) {
	@('-framerate', "$Fps", '-i', (Join-Path $InputPath $Pattern))
} else {
	@('-i', $InputPath)
}

# Even sizes for 4:2:0, then BT.709 limited range
$toVideo = 'pad=ceil(iw/2)*2:ceil(ih/2)*2,scale=out_color_matrix=bt709:out_range=tv,format=yuv420p'
$filterArgs = if ($Alpha) {
	@('-filter_complex', "[0:v]format=rgba,split[c][a];[c]format=rgb24[c2];[a]alphaextract,format=rgb24[a2];[c2][a2]vstack,$toVideo")
} else {
	@('-vf', $toVideo)
}

$codecArgs = switch ($Codec) {
	'h264' { @('-c:v', 'libx264', '-preset', 'veryslow', '-crf', "$(if ($Crf -ge 0) { $Crf } else { 18 })", '-x264-params', 'ref=3', '-forced-idr', '1') }
	'hevc' { @('-c:v', 'libx265', '-preset', 'slow', '-crf', "$(if ($Crf -ge 0) { $Crf } else { 20 })", '-x265-params', 'ref=3', '-forced-idr', '1', '-tag:v', 'hvc1') }
	'av1' { @('-c:v', 'libsvtav1', '-preset', '4', '-crf', "$(if ($Crf -ge 0) { $Crf } else { 30 })", '-flags', '+cgop') }
}

$keyframeArgs = @('-force_key_frames', 'expr:if(isnan(prev_forced_t),1,gte(t,prev_forced_t+0.5))')
$colourArgs = @('-colorspace', 'bt709', '-color_primaries', 'bt709', '-color_trc', 'bt709', '-color_range', 'tv')

& ffmpeg -hide_banner -v error -y @inputArgs @filterArgs -an @codecArgs @keyframeArgs @colourArgs -movflags +faststart $OutputPath
if ($LASTEXITCODE -ne 0) {
	throw "ffmpeg failed with exit code $LASTEXITCODE"
}
Get-Item -LiteralPath $OutputPath | Select-Object FullName, Length
