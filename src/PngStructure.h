#pragma once

// Internal: a PNG's chunks, shared by this library's parsers and writers

#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include <QByteArray>
#include <QByteArrayView>
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <cstdint>

namespace ImageMetadata {

inline constexpr QByteArrayView PngSignature{ "\x89PNG\r\n\x1A\n", 8 };

// After the signature, each chunk is its data's big-endian length, its type, the data, then a CRC. Ends before IEND.
template <typename Visitor>
void forEachPngChunk(QByteArrayView png, const Visitor& visit)
{
	for (qsizetype pos = PngSignature.size(); pos + 12 <= png.size();)
	{
		const qsizetype length = qFromBigEndian<uint32_t>(png.data() + pos);
		const QByteArrayView type = png.sliced(pos + 4, 4);
		if (length > png.size() - pos - 12 || type == "IEND")
			break;

		visit(type, png.sliced(pos + 8, length));
		pos += 12 + length;
	}
}

// png with a chunk of type, 4 characters, holding data inserted after IHDR. png is a whole file.
// png itself when data is empty or longer than a chunk can be, 2 GiB.
[[nodiscard]] QByteArray pngWithChunk(QByteArray png, QByteArrayView type, QByteArrayView data);

} // namespace ImageMetadata
