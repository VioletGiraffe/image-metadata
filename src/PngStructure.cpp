#include "PngStructure.h"
#include "assert/advanced_assert.h"

#include <limits>

namespace ImageMetadata {

namespace {

constexpr qsizetype PngIhdrEnd = 8 + 4 + 4 + 13 + 4; // the signature, then IHDR's length, type, data and CRC: always the first chunk

// CRC-32 as PNG defines it
uint32_t pngCrc(QByteArrayView data) noexcept
{
	uint32_t crc = 0xFFFFFFFF;
	for (const char byte : data)
	{
		crc ^= static_cast<uchar>(byte);
		for (int bit = 0; bit < 8; ++bit)
			crc = (crc & 1) != 0 ? (crc >> 1) ^ 0xEDB88320 : crc >> 1;
	}
	return ~crc;
}

QByteArray bigEndianBytes(uint32_t value)
{
	QByteArray bytes(sizeof(value), Qt::Uninitialized);
	qToBigEndian(value, bytes.data());
	return bytes;
}

} // namespace

QByteArray pngWithChunk(QByteArray png, QByteArrayView type, QByteArrayView data)
{
	assert_and_return_r(png.startsWith(PngSignature) && png.size() >= PngIhdrEnd && type.size() == 4, png);
	if (data.empty() || data.size() > std::numeric_limits<int32_t>::max())
		return png;

	// The data's length, the type, the data, then the CRC of the type and the data
	QByteArray chunk;
	chunk.reserve(4 + 4 + data.size() + 4);
	chunk += bigEndianBytes(static_cast<uint32_t>(data.size()));
	chunk += type;
	chunk += data;
	chunk += bigEndianBytes(pngCrc(QByteArrayView{ chunk }.sliced(4)));
	png.insert(PngIhdrEnd, chunk);
	return png;
}

} // namespace ImageMetadata
