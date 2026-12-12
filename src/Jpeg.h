#pragma once

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArrayView>
#include <QSize>
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <optional>
#include <vector>

namespace ImageMetadata {

// Calls visit(marker, payload) for each segment before the image data, payload following the length field, until visit returns false.
// True when the walk reaches SOS, where the image data starts. jpeg starts with SOI.
template <typename Visitor>
bool forEachJpegSegment(QByteArrayView jpeg, const Visitor& visit)
{
	// After SOI, each marker is FF, its code and a big-endian length that counts itself
	qsizetype pos = 2;
	while (pos + 4 <= jpeg.size() && static_cast<uchar>(jpeg[pos]) == 0xFF)
	{
		const uchar marker = static_cast<uchar>(jpeg[pos + 1]);
		if (marker == 0xFF) // fill byte
		{
			++pos;
			continue;
		}
		if (marker == 0xDA) // SOS
			return true;
		if (marker == 0xD9) // EOI
			return false;

		const qsizetype length = qFromBigEndian<uint16_t>(jpeg.data() + pos + 2);
		if (length < 2 || pos + 2 + length > jpeg.size())
			return false;
		if (!visit(marker, jpeg.sliced(pos + 4, length - 2)))
			return false;

		pos += 2 + length;
	}
	return false;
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

// What a JPEG's frame header and the other segments before its first scan declare
struct JpegTraits
{
	QSize storedSize;  // before EXIF's orientation; the height is 0 when a DNL segment after the first scan sets it
	int precision = 8; // bits per sample
	std::vector<JpegComponent> components;
	bool progressive = false;
	bool lossless = false;
	bool arithmetic = false; // arithmetic entropy coding, not Huffman
	int restartInterval = 0; // MCUs between restart markers; 0 without them

	// Other for a component count other than 1, 3 or 4, chroma components sampled differently, a fourth component sampled unlike
	// the first, or ratios the enum does not name
	[[nodiscard]] JpegChromaSubsampling chromaSubsampling() const noexcept;
};

// Empty unless jpeg holds a valid frame header and its segments reach the first scan. jpeg starts with SOI.
[[nodiscard]] std::optional<JpegTraits> readJpegTraits(QByteArrayView jpeg);
// The frame's size with the orientation of the first EXIF before it applied; empty without a frame header. Reads up to the frame header.
// jpeg starts with SOI.
[[nodiscard]] QSize readJpegUprightSize(QByteArrayView jpeg) noexcept;

} // namespace ImageMetadata
