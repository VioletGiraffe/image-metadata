# image-metadata

Image file parsing with no image library: Qt Core and Gui, and the `cpputils` and `cpp-template-utils` submodules beside it.

| Header | Provides |
|---|---|
| `Jpeg.h` | a JPEG's segments walked, resumable where the data runs out; its traits: size, precision, components and chroma subsampling, baseline, progressive, lossless or arithmetic coding, restart interval; its upright size, also from data that arrives in pieces |
| `Exif.h` | EXIF read from a JPEG's APP1 or a TIFF structure, and written back as APP1; orientation and the Adobe RGB declaration; `ExifTagsAssembler` for entries another format's parser reports |
| `EmbeddedMetadata.h` | the EXIF and the ICC profile a JPEG, TIFF, PNG or WebP embeds |
| `ExifValues.h` | an entry's values decoded by type, text included |
| `ExifTagNames.h` | the specification name of a tag |
| `CaptureMetadata.h` | the common capture fields decoded, and English names for EXIF codes |

Build: `image-metadata.pro`, a static library. The tests in `tests/` have no runner here: the project that uses this
library compiles them in, with `tests/data/samples.qrc`.
