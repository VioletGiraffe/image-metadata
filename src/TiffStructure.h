#pragma once

// Internal: the TIFF structure's primitives, shared by this library's parsers

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArrayView>
#include <QImageIOHandler>
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <array>
#include <cstdint>
#include <optional>

namespace ImageMetadata {

// EXIF orientation values 1-8, mapped as Qt's own JPEG plugin maps them
[[nodiscard]] inline QImageIOHandler::Transformations transformationsForExifOrientation(uint16_t orientation) noexcept
{
	switch (orientation)
	{
	case 2: return QImageIOHandler::TransformationMirror;
	case 3: return QImageIOHandler::TransformationRotate180;
	case 4: return QImageIOHandler::TransformationFlip;
	case 5: return QImageIOHandler::TransformationFlipAndRotate90;
	case 6: return QImageIOHandler::TransformationRotate90;
	case 7: return QImageIOHandler::TransformationMirrorAndRotate90;
	case 8: return QImageIOHandler::TransformationRotate270;
	default: return QImageIOHandler::TransformationNone;
	}
}

// The size of one value of a TIFF field type; 0 for an unknown type
[[nodiscard]] inline int typeSize(uint16_t type) noexcept
{
	// BYTE, ASCII, SHORT, LONG, RATIONAL, SBYTE, UNDEFINED, SSHORT, SLONG, SRATIONAL, FLOAT, DOUBLE, IFD
	constexpr std::array<int, 14> sizes{ 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4 };
	return type < sizes.size() ? sizes[type] : 0;
}

// A TIFF structure, a TIFF file's or EXIF's: a byte order mark, 42, then IFD0's offset.
// An IFD is an entry count, 12-byte entries, then the next IFD's offset. In EXIF, IFD0's next IFD is IFD1, the thumbnail's.
// An entry is a tag, a type, a count, then a 4-byte field holding the value when it fits, else the value's offset.
struct TiffView
{
	QByteArrayView bytes;
	bool littleEndian = true;

	[[nodiscard]] uint16_t read16(qsizetype offset) const noexcept
	{
		return littleEndian ? qFromLittleEndian<uint16_t>(bytes.data() + offset) : qFromBigEndian<uint16_t>(bytes.data() + offset);
	}

	[[nodiscard]] uint32_t read32(qsizetype offset) const noexcept
	{
		return littleEndian ? qFromLittleEndian<uint32_t>(bytes.data() + offset) : qFromBigEndian<uint32_t>(bytes.data() + offset);
	}

	// The offset of the next-IFD field of the IFD at ifd; empty unless the whole IFD lies within bytes
	[[nodiscard]] std::optional<qsizetype> nextIfdField(qsizetype ifd) const noexcept
	{
		if (ifd < 8 || ifd + 2 > bytes.size())
			return std::nullopt;

		const qsizetype field = ifd + 2 + qsizetype{ read16(ifd) } * 12;
		return field + 4 <= bytes.size() ? std::optional{ field } : std::nullopt;
	}
};

// Empty unless tiff starts with a TIFF header
[[nodiscard]] inline std::optional<TiffView> tiffView(QByteArrayView tiff) noexcept
{
	if (tiff.size() < 8)
		return std::nullopt;

	const bool littleEndian = tiff.startsWith("II");
	if (!littleEndian && !tiff.startsWith("MM"))
		return std::nullopt;

	const TiffView view{ tiff, littleEndian };
	return view.read16(2) == 42 ? std::optional{ view } : std::nullopt;
}

} // namespace ImageMetadata
