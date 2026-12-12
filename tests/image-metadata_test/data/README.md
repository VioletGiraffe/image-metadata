# Sample files

## JPEGs

A red-to-blue gradient, 16x16 or 32x16, at quality 80:

| File | Written by |
|---|---|
| `baseline-444.jpg`, `-422`, `-420`, `-440`, `-411` | ImageMagick 7.1: `-strip -sampling-factor 1x1` (`2x1`, `2x2`, `1x2`, `4x1`) |
| `gray.jpg` | ImageMagick: `-colorspace Gray` |
| `cmyk.jpg` | ImageMagick: `-colorspace CMYK`, which libjpeg codes as YCCK (Adobe transform 2) |
| `progressive-420.jpg` | ImageMagick: `-sampling-factor 2x2 -interlace JPEG` |
| `arithmetic-420.jpg` | Darkroom's `jpeg_transcode --arithmetic` from `baseline-420.jpg` |
| `restart-420.jpg` | Pillow 12: `subsampling=2, restart_marker_blocks=1`, 32x16: two MCUs, one RST marker |
| `exif-orientation-6.jpg` | Pillow: `subsampling=2`, EXIF Orientation 6, 32x16 |

## TIFFs

ImageMagick 7.1 from `-size 16x16 gradient:red-blue -strip`:

| File | Options |
|---|---|
| `tiff-rgb8.tif` | `-depth 8 -compress LZW` |
| `tiff-rgba16-be.tif` | `-alpha set -channel A -evaluate set 50% +channel -depth 16 -define tiff:endian=msb -compress Zip`: big-endian, unassociated alpha |
| `tiff-gray8.tif` | `-colorspace Gray -depth 8 -compress Zip` |
| `tiff-bilevel.tif` | `-monochrome -compress Group4` |
| `tiff-palette.tif` | `-colors 16 -type Palette -compress LZW`: 4-bit indexes |
| `tiff-cmyk8.tif` | `-colorspace CMYK -depth 8 -compress Zip` |
| `tiff-float32.tif` | `-depth 32 -define quantum:format=floating-point -compress Zip` |
| `tiff-ycbcr-jpeg.tif` | `-colorspace YCbCr -depth 8 -compress JPEG -quality 80`: photometric YCbCr |
| `tiff-two-pages.tif` | two pages: `-colorspace Gray -depth 8`, then `-depth 16` RGB; `-compress Zip` |
