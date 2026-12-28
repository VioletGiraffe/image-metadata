#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QByteArrayView>
#include <QImageIOHandler>
#include <QSize>
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <optional>
#include <vector>

namespace ImageMetadata {

enum class JpegWalkEnd : uint8_t
{
	Scan,      // reached SOS, where the image data starts
	Stopped,   // the visitor returned false
	Truncated, // the data ends inside a marker or a segment
	Invalid,   // a byte that starts no marker, a segment length below 2, or EOI before the scan
};

// A marker's two bytes and the most its length field counts
inline constexpr qsizetype MaxJpegSegmentSize = 2 + 0xFFFF;

struct JpegWalk
{
	JpegWalkEnd end;
	// Truncated: the offset of the marker the data ends in, and the data size from there that lets the walk go on: more than the data
	// holds, at most MaxJpegSegmentSize
	qsizetype position = 0;
	qsizetype requiredSize = 0;
};

// Calls visit(marker, payload) for each segment before the image data, payload following the length field, until visit returns false.
// start: a marker's offset in jpeg; the default follows SOI.
template <typename Visitor>
JpegWalk forEachJpegSegment(QByteArrayView jpeg, const Visitor& visit, qsizetype start = 2)
{
	// Each marker is FF, its code and a big-endian length that counts itself, except the parameterless TEM and RSTn
	qsizetype pos = start;
	while (pos + 4 <= jpeg.size())
	{
		if (static_cast<uchar>(jpeg[pos]) != 0xFF)
			return { JpegWalkEnd::Invalid };

		const uchar marker = static_cast<uchar>(jpeg[pos + 1]);
		if (marker == 0xFF) // fill byte
		{
			++pos;
			continue;
		}
		if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) // TEM, RST0-RST7: no length; skipped, as libjpeg skips them
		{
			pos += 2;
			continue;
		}
		if (marker == 0xDA) // SOS
			return { JpegWalkEnd::Scan };
		if (marker == 0xD9) // EOI
			return { JpegWalkEnd::Invalid };

		const qsizetype length = qFromBigEndian<uint16_t>(jpeg.data() + pos + 2);
		if (length < 2)
			return { JpegWalkEnd::Invalid };
		if (pos + 2 + length > jpeg.size())
			return { JpegWalkEnd::Truncated, pos, 2 + length };
		if (!visit(marker, jpeg.sliced(pos + 4, length - 2)))
			return { JpegWalkEnd::Stopped };

		pos += 2 + length;
	}
	return { JpegWalkEnd::Truncated, pos, 4 };
}

struct JpegComponent
{
	uint8_t id;
	uint8_t horizontalSampling; // 1 to 4
	uint8_t verticalSampling;   // 1 to 4

	bool operator==(const JpegComponent&) const = default;
};

// The luma's sampling relative to the chroma's, as horizontal and vertical ratios: 4:2:0 is 2x2
enum class JpegChromaSubsampling : uint8_t { Gray, Chroma444, Chroma422, Chroma420, Chroma440, Chroma411, Chroma441, Other };

// The color space of a JPEG's components, decided as libjpeg-turbo decides it:
//   1 component - Gray
//   3 components - YCbCr after a JFIF APP0 segment; else RGB after an Adobe APP14 segment with transform 0; else, without either
//     segment, RGB for a lossless frame or components named R, G and B; YCbCr otherwise
//   4 components - YCCK after an Adobe segment with a transform other than 0; otherwise CMYK
//   any other count - Other
enum class JpegColorSpace : uint8_t { Gray, YCbCr, Rgb, Cmyk, Ycck, Other };

// How the Huffman tables a JPEG defines before its first scan were made
enum class JpegHuffmanTables : uint8_t
{
	NotProbed, // a frame other than an 8-bit SOF0 or SOF1, a hierarchical image, or a DHT segment that does not parse
	None,      // no DHT segment: decoders assume the standard tables
	Standard,  // every table is one of the JPEG standard's example tables (Annex K.3): not optimized
	Optimized, // a table lists fewer symbols than its standard counterpart: most likely built from this image's statistics
	Custom,    // tables other than the standard ones with every symbol listed: an encoder's own fixed tables
};

// What a JPEG's frame header and the other segments before its first scan declare
struct JpegTraits
{
	QSize storedSize;  // before EXIF's orientation; the height is 0 when a DNL segment after the first scan sets it
	int precision = 8; // bits per sample
	std::vector<JpegComponent> components;
	JpegColorSpace colorSpace = JpegColorSpace::Other;
	// A DHP segment precedes the frame header: the frame is the first of several, and storedSize is the DHP's.
	// The coding process flags and the components describe that first frame.
	bool hierarchical = false;
	bool baseline = false; // SOF0: the one coding process every decoder must support
	bool progressive = false;
	bool lossless = false;
	bool arithmetic = false; // arithmetic entropy coding, not Huffman
	int restartInterval = 0; // MCUs between restart markers; 0 without them
	JpegHuffmanTables huffmanTables = JpegHuffmanTables::NotProbed;

	// Other for a component count other than 1, 3 or 4, chroma components sampled differently, a fourth component sampled unlike
	// the first, or ratios the enum does not name
	[[nodiscard]] JpegChromaSubsampling chromaSubsampling() const noexcept;
};

// Empty unless jpeg holds a valid frame header and its segments reach the first scan. jpeg starts with SOI.
[[nodiscard]] std::optional<JpegTraits> readJpegTraits(QByteArrayView jpeg);

struct JpegUprightSizeRead
{
	QSize size;                 // the frame's, or a hierarchical JPEG's DHP's; with the orientation of the first EXIF before it applied
	qsizetype requiredSize = 0; // 0 unless the data ends before the frame header's end: as JpegWalk's, counted from position()
};

// Reads a JPEG up to its frame header from data that arrives in pieces, each piece parsed once
class JpegUprightSizeReader
{
public:
	// data: the JPEG from position() on; the JPEG starts with SOI. Empty size without a frame header.
	[[nodiscard]] JpegUprightSizeRead read(QByteArrayView data) noexcept;
	// The JPEG's offset the next read's data starts at
	[[nodiscard]] qsizetype position() const noexcept { return _position; }

private:
	qsizetype _position = 0;
	std::optional<QImageIOHandler::Transformations> _orientation;
};

// As JpegUprightSizeReader, from the whole data. jpeg starts with SOI.
[[nodiscard]] QSize readJpegUprightSize(QByteArrayView jpeg) noexcept;

// The most a segment holds after its length field
inline constexpr qsizetype MaxJpegSegmentPayloadSize = 0xFFFF - 2;
// jpeg with an APP1 segment holding payload, at most MaxJpegSegmentPayloadSize bytes, inserted after SOI, and after APP0 when present.
// jpeg starts with SOI.
[[nodiscard]] QByteArray jpegWithApp1(QByteArrayView jpeg, QByteArrayView payload);

} // namespace ImageMetadata
