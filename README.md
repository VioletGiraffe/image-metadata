# image-metadata

Image file parsing with no image library: Qt Core and Gui, and the `cpputils` and `cpp-template-utils` submodules beside it.

| Header | Provides |
|---|---|
| `Jpeg.h` | a JPEG's segments walked, resumable where the data runs out; its traits: size, precision, components, color space and chroma subsampling, baseline, hierarchical, progressive, lossless or arithmetic coding, restart interval, standard or optimized Huffman tables; its upright size, also from data that arrives in pieces |
| `Exif.h` | EXIF read from a JPEG's APP1 or a TIFF structure, and written into a JPEG or a PNG; orientation, resolution and the Adobe RGB declaration, the last also from any format's EXIF tags; `ExifTagsAssembler` for entries another format's parser reports |
| `EmbeddedMetadata.h` | the EXIF, the ICC profile, the XMP, the bit depth and the channels a JPEG, TIFF, PNG, WebP, GIF or BMP states; a TIFF's page count; a JPEG's traits; an animated PNG's frame count; the orientation a PNG or a WebP states |
| `Xmp.h` | an XMP packet reduced to the fields that stay true for a converted copy, such as keywords, rating and caption, and written into a JPEG or a PNG |
| `TiffPreviews.h` | the previews a TIFF file embeds of its first page, found by reading its IFDs through a caller's file reader: a reduced-resolution IFD, JPEG-compressed or uncompressed, the thumbnail of the Photoshop image resources; the full-size image of a file that starts with its thumbnail |
| `ExifValues.h` | an entry's values decoded by type, text included |
| `ExifTagNames.h` | the specification name of a tag |
| `CaptureMetadata.h` | the common capture fields decoded, and English names for EXIF codes |
| `MetadataRows.h` | the capture fields, the EXIF tags and the JPEG traits as display text, in titled groups of rows; the value formats, bit depth and channels included |

Build: `image-metadata.pro`, a static library.

Tests: `scripts/run_tests.bat` (Windows) or `scripts/run_tests.sh` builds `tests/tests.pro`, the test app with the libraries it links, and runs it.
The Qt kit comes from `QT_ROOT_DIR` or a git-ignored `scripts/local-env.ps1` / `local-env.sh`. A host project may compile the test
sources in `tests/image-metadata_test` into its own test binary instead.
