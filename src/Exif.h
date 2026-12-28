#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QByteArrayView>
#include <QImageIOHandler>
#include <QSize>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <map>
#include <optional>
#include <vector>

namespace ImageMetadata {

// What decoding takes from a JPEG's EXIF
struct ExifMetadata
{
	QImageIOHandler::Transformations orientation = QImageIOHandler::TransformationNone;
	// ColorSpace 2, or uncalibrated with the DCF interoperability index R03: cameras mark Adobe RGB so without embedding a profile
	bool adobeRgb = false;
	QSize dotsPerMeter; // IFD0's XResolution and YResolution; empty unless both are stated, per inch or centimeter
};

// jpeg starts with SOI. What the file's EXIF does not state keeps its default.
[[nodiscard]] ExifMetadata readJpegExif(QByteArrayView jpeg) noexcept;
// payload is an APP1 segment's, after its length field. Empty unless it holds EXIF.
[[nodiscard]] std::optional<ExifMetadata> readExifApp1(QByteArrayView payload) noexcept;
// The payload of jpeg's first APP1 segment that holds EXIF, as readExifApp1() takes it; empty when it has none. jpeg starts with SOI.
[[nodiscard]] std::optional<QByteArrayView> findExifApp1(QByteArrayView jpeg) noexcept;

enum class ExifDirectory : uint8_t { Ifd0, Exif, Gps, Interoperability, Ifd1 };

struct ExifEntry
{
	ExifDirectory directory;
	uint16_t tag;
	uint16_t type;    // TIFF's field type, 1 (BYTE) to 13 (IFD)
	uint32_t count;   // the number of values of type
	QByteArray value; // count values of type, in the byte order of the ExifTags holding the entry

	bool operator==(const ExifEntry&) const = default;
};

// The pointers to sub-IFDs are not entries: exifTiffFromTags() writes its own
struct ExifTags
{
	bool littleEndian = true;
	std::vector<ExifEntry> entries;

	bool operator==(const ExifTags&) const = default;
};

// payload as readExifApp1() takes it; no entries unless it holds EXIF. Leaves out entries with a value outside the payload.
// Reads each directory once, from the first pointer to it. Leaves out entries whose value would bring all values to more than twice the payload's size.
[[nodiscard]] ExifTags exifTagsFromApp1(QByteArrayView payload);
// As exifTagsFromApp1(), for a TIFF structure without the APP1 header: a TIFF file, or a PNG's eXIf chunk
[[nodiscard]] ExifTags exifTagsFromTiff(QByteArrayView tiff);
// As above, for a TIFF file whose IFD0 holds only a smaller copy of the image at imageIfd: see findTiffImageBehindPreview().
// The Ifd0 entries are imageIfd's. Tags that imageIfd and its sub-IFDs do not state are taken from IFD0 and its sub-IFDs:
// from IFD0 itself only those that describe the picture, not how it is stored.
[[nodiscard]] ExifTags exifTagsFromTiff(QByteArrayView tiff, uint32_t imageIfd);
// As ExifMetadata::adobeRgb, for EXIF from any format
[[nodiscard]] bool declaresAdobeRgb(const ExifTags& tags) noexcept;
// A TIFF file's pages: the IFDs chained from IFD0 by their next-IFD offsets, less those NewSubfileType or the older SubfileType marks
// as reduced-resolution images. 0 without a TIFF header.
[[nodiscard]] int tiffPageCount(QByteArrayView tiff);

// Builds ExifTags from the entries another format's parser reports, such as a camera raw's, in the order it finds them.
// Leaves out the sub-IFD pointers, entries of an unknown type and the MakerNote; a tag found twice keeps its first value.
class ExifTagsAssembler
{
public:
	// The size of the value add() takes for such an entry; empty for an entry it leaves out
	[[nodiscard]] std::optional<qsizetype> takenValueSize(ExifDirectory directory, uint16_t tag, uint16_t type, uint32_t count, int ifd0Index = 0) const;
	// Leaves out what takenValueSize() leaves out; otherwise requires entry's value to have takenValueSize() bytes, in littleEndian's byte order.
	// ifd0Index: for an Ifd0 entry, the index of the TIFF IFD holding it, in the order found; takeTags() picks one of them as IFD0.
	void add(ExifEntry entry, bool littleEndian, int ifd0Index = 0);
	// IFD0 is the first of those IFDs holding a Make, else the first. Leaves the assembler empty.
	[[nodiscard]] ExifTags takeTags();

private:
	[[nodiscard]] bool holds(ExifDirectory directory, uint16_t tag, int ifd0Index) const;

	ExifTags _tags; // without IFD0
	std::map<int, std::vector<ExifEntry>> _ifd0Candidates; // by ifd0Index
	bool _byteOrderKnown = false;
};

// Fits tags to an image written upright at uprightOutputSize:
// - leaves out IFD1, the MakerNote, and IFD0's tags other than the descriptive ones: those refer to the source file's layout;
// - sets Orientation to 1, and PixelXDimension and PixelYDimension to the output size, adding them when the Exif IFD has other entries.
void prepareExifTagsForOutput(ExifTags& tags, QSize uprightOutputSize);
// A TIFF structure holding the entries of tags, except IFD1's, for jpegWithExif() or pngWithExif().
// Empty without entries outside IFD1, or when they exceed what TIFF can address: 65535 entries per IFD, 4 GiB in all.
[[nodiscard]] QByteArray exifTiffFromTags(const ExifTags& tags);

// The EXIF, as a TIFF structure, for jpeg's image written upright at uprightOutputSize; empty when jpeg has no EXIF. jpeg starts with SOI.
// jpeg's own EXIF is copied, its orientation and pixel dimensions set in place, and its thumbnail unlinked when the source was not
// upright: in place, the MakerNote's offsets stay valid.
[[nodiscard]] QByteArray jpegExifTiffForOutput(QByteArrayView jpeg, QSize uprightOutputSize);
// The longest TIFF structure jpegWithExif() can write: an APP1 segment holds 65533 bytes, 6 of them EXIF's header
inline constexpr qsizetype MaxJpegExifTiffSize = 65527;
// jpeg with an APP1 segment holding exifTiff inserted after SOI, and after APP0 when present. jpeg starts with SOI and holds no EXIF.
// jpeg itself when exifTiff is empty or longer than MaxJpegExifTiffSize.
[[nodiscard]] QByteArray jpegWithExif(QByteArrayView jpeg, QByteArrayView exifTiff);
// png with an eXIf chunk holding exifTiff inserted after IHDR. png is a whole file that holds no EXIF.
// png itself when exifTiff is empty or longer than a chunk can be, 2 GiB.
[[nodiscard]] QByteArray pngWithExif(QByteArray png, QByteArrayView exifTiff);

} // namespace ImageMetadata
