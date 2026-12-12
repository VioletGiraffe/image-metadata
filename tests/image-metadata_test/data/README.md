# Sample JPEGs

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
