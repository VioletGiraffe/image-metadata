#pragma once

// Builders for JPEG segments, TIFF structures and PNG chunks, lookups in what the parsers return, and the sample files

#include "Exif.h"
#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"

#include <QByteArray>
#include <QFile>
#include <QLatin1String>
#include <QSize>
#include <QString>
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

enum class ByteOrder { Little, Big };

inline constexpr uint16_t ByteType = 1, AsciiType = 2, ShortType = 3, LongType = 4, RationalType = 5, UndefinedType = 7, SRationalType = 10,
	FloatType = 11, DoubleType = 12;

inline constexpr uint16_t OrientationTag = 0x0112;
inline constexpr uint16_t MakeTag = 0x010F;
inline constexpr uint16_t MakerNoteTag = 0x927C, PixelXDimensionTag = 0xA002, PixelYDimensionTag = 0xA003;

struct IfdEntry
{
	uint16_t tag;
	uint16_t value;
};

template <typename T>
[[nodiscard]] QByteArray bytesOf(T value, ByteOrder order)
{
	QByteArray bytes(sizeof(T), Qt::Uninitialized);
	if (order == ByteOrder::Little)
		qToLittleEndian(value, bytes.data());
	else
		qToBigEndian(value, bytes.data());
	return bytes;
}

// A TIFF header, then IFD0 at offset 8 holding one SHORT per entry
[[nodiscard]] inline QByteArray exifTiff(ByteOrder order, const std::vector<IfdEntry>& entries)
{
	QByteArray tiff = order == ByteOrder::Little ? "II" : "MM";
	tiff += bytesOf<uint16_t>(42, order) + bytesOf<uint32_t>(8, order) + bytesOf(static_cast<uint16_t>(entries.size()), order);
	for (const IfdEntry& entry : entries)
		tiff += bytesOf(entry.tag, order) + bytesOf<uint16_t>(3, order) + bytesOf<uint32_t>(1, order) + bytesOf(entry.value, order) + QByteArray(2, '\0');
	return tiff + bytesOf<uint32_t>(0, order); // no next IFD
}

// FF, the marker code, then a big-endian length that counts itself
[[nodiscard]] inline QByteArray segment(uint8_t marker, const QByteArray& payload)
{
	return QByteArray{ "\xFF" } + static_cast<char>(marker) + bytesOf(static_cast<uint16_t>(payload.size() + 2), ByteOrder::Big) + payload;
}

// IFD0 points to an Exif IFD holding ColorSpace, which points to an interoperability IFD holding interoperabilityIndex if given
[[nodiscard]] inline QByteArray exifTiffWithColorSpace(ByteOrder order, uint16_t colorSpace, const QByteArray& interoperabilityIndex = {})
{
	constexpr uint16_t Ascii = 2, Short = 3, Long = 4;
	const auto entry = [&](uint16_t tag, uint16_t type, const QByteArray& value) {
		return bytesOf(tag, order) + bytesOf(type, order) + bytesOf<uint32_t>(type == Ascii ? 4 : 1, order) + value.leftJustified(4, '\0', true);
	};
	const auto ifd = [&](const std::vector<QByteArray>& entries) {
		QByteArray bytes = bytesOf(static_cast<uint16_t>(entries.size()), order);
		for (const QByteArray& e : entries)
			bytes += e;
		return bytes + bytesOf<uint32_t>(0, order);
	};

	const bool withInteroperability = !interoperabilityIndex.isEmpty();
	const uint32_t exifIfd = 8 + 2 + 12 + 4;
	const uint32_t interoperabilityIfd = exifIfd + 2 + 12 * (withInteroperability ? 2 : 1) + 4;
	std::vector<QByteArray> exifEntries{ entry(0xA001, Short, bytesOf(colorSpace, order)) };
	if (withInteroperability)
		exifEntries.push_back(entry(0xA005, Long, bytesOf(interoperabilityIfd, order)));

	QByteArray tiff = (order == ByteOrder::Little ? "II" : "MM") + bytesOf<uint16_t>(42, order) + bytesOf<uint32_t>(8, order)
		+ ifd({ entry(0x8769, Long, bytesOf(exifIfd, order)) }) + ifd(exifEntries);
	if (withInteroperability)
		tiff += ifd({ entry(0x0001, Ascii, interoperabilityIndex) });
	return tiff;
}

[[nodiscard]] inline QByteArray exifSegment(const QByteArray& tiff)
{
	return segment(0xE1, QByteArray{ "Exif\0\0", 6 } + tiff);
}

inline const QByteArray Soi{ "\xFF\xD8" };
inline const QByteArray Scan = segment(0xDA, QByteArray(10, '\0')) + QByteArray{ "\x12\x34\xFF\xD9" }; // SOS, entropy-coded data, EOI

[[nodiscard]] inline QByteArray jpegFile(const QByteArray& segments)
{
	return Soi + segments + Scan;
}

struct TestEntry
{
	uint16_t tag;
	uint16_t type;
	uint32_t count;
	QByteArray value; // in the TIFF's byte order
};

// IFD0 at offset 8, then the Exif, GPS and interoperability IFDs and IFD1, each written when given entries, with the pointers to them.
// Every value that does not fit its entry follows all the IFDs, unaligned: a layout unlike exifApp1FromTags()'s.
[[nodiscard]] inline QByteArray tiffWithIfds(ByteOrder order, std::vector<TestEntry> ifd0, std::vector<TestEntry> exif = {}, std::vector<TestEntry> gps = {},
	std::vector<TestEntry> interoperability = {}, std::vector<TestEntry> ifd1 = {})
{
	if (!interoperability.empty())
		exif.push_back({ 0xA005, LongType, 1, {} });
	if (!exif.empty())
		ifd0.push_back({ 0x8769, LongType, 1, {} });
	if (!gps.empty())
		ifd0.push_back({ 0x8825, LongType, 1, {} });

	const std::vector<std::vector<TestEntry>*> ifds{ &ifd0, &exif, &gps, &interoperability, &ifd1 };
	std::vector<uint32_t> offsets;
	uint32_t valuesOffset = 8;
	for (const std::vector<TestEntry>* ifd : ifds)
	{
		offsets.push_back(ifd->empty() ? 0 : valuesOffset);
		if (!ifd->empty())
			valuesOffset += static_cast<uint32_t>(2 + 12 * ifd->size() + 4);
	}

	const auto setPointer = [&](std::vector<TestEntry>& ifd, uint16_t tag, uint32_t target) {
		for (TestEntry& entry : ifd)
		{
			if (entry.tag == tag)
				entry.value = bytesOf(target, order);
		}
	};
	setPointer(exif, 0xA005, offsets[3]);
	setPointer(ifd0, 0x8769, offsets[1]);
	setPointer(ifd0, 0x8825, offsets[2]);

	QByteArray tiff = (order == ByteOrder::Little ? "II" : "MM") + bytesOf<uint16_t>(42, order) + bytesOf<uint32_t>(8, order);
	QByteArray values;
	for (size_t i = 0; i < ifds.size(); ++i)
	{
		const std::vector<TestEntry>& ifd = *ifds[i];
		if (ifd.empty())
			continue;

		tiff += bytesOf(static_cast<uint16_t>(ifd.size()), order);
		for (const TestEntry& entry : ifd)
		{
			tiff += bytesOf(entry.tag, order) + bytesOf(entry.type, order) + bytesOf(entry.count, order);
			if (entry.value.size() <= 4)
			{
				tiff += entry.value.leftJustified(4, '\0');
			}
			else
			{
				tiff += bytesOf(static_cast<uint32_t>(valuesOffset + values.size()), order);
				values += entry.value;
			}
		}
		tiff += bytesOf(i == 0 ? offsets[4] : uint32_t{ 0 }, order); // IFD0's next IFD is IFD1
	}
	return tiff + values;
}

[[nodiscard]] inline QByteArray exifPayload(const QByteArray& tiff)
{
	return QByteArray{ "Exif\0\0", 6 } + tiff;
}

// IFD0 at offset 8
[[nodiscard]] inline QByteArray tiffHeader(ByteOrder order)
{
	return (order == ByteOrder::Little ? "II" : "MM") + bytesOf<uint16_t>(42, order) + bytesOf<uint32_t>(8, order);
}

[[nodiscard]] inline uint32_t ifdSize(size_t entryCount)
{
	return static_cast<uint32_t>(2 + 12 * entryCount + 4);
}

// An IFD to place at ifdOffset: the entries, the next IFD's offset, then the values that do not fit their entry
[[nodiscard]] inline QByteArray ifdAt(ByteOrder order, uint32_t ifdOffset, const std::vector<TestEntry>& entries, uint32_t next = 0)
{
	QByteArray ifd = bytesOf(static_cast<uint16_t>(entries.size()), order), values;
	for (const TestEntry& entry : entries)
	{
		ifd += bytesOf(entry.tag, order) + bytesOf(entry.type, order) + bytesOf(entry.count, order);
		if (entry.value.size() <= 4)
		{
			ifd += entry.value.leftJustified(4, '\0');
		}
		else
		{
			ifd += bytesOf(static_cast<uint32_t>(ifdOffset + ifdSize(entries.size()) + values.size()), order);
			values += entry.value;
		}
	}
	return ifd + bytesOf(next, order) + values;
}

[[nodiscard]] inline TestEntry shortEntry(uint16_t tag, uint16_t value, ByteOrder order)
{
	return { tag, ShortType, 1, bytesOf(value, order) };
}

[[nodiscard]] inline TestEntry longEntry(uint16_t tag, uint32_t value, ByteOrder order)
{
	return { tag, LongType, 1, bytesOf(value, order) };
}

// The entries of a reduced-resolution IFD that stores an 8-bit YCbCr JPEG of size as one strip of length bytes at offset
[[nodiscard]] inline std::vector<TestEntry> jpegPreviewEntries(ByteOrder order, QSize size, uint32_t offset, uint32_t length)
{
	const QByteArray eight = bytesOf<uint16_t>(8, order);
	return {
		longEntry(0x00FE, 1, order), // NewSubfileType: reduced resolution
		longEntry(0x0100, static_cast<uint32_t>(size.width()), order),
		longEntry(0x0101, static_cast<uint32_t>(size.height()), order),
		{ 0x0102, ShortType, 3, eight + eight + eight }, // BitsPerSample
		shortEntry(0x0103, 7, order),                    // Compression: JPEG
		shortEntry(0x0106, 6, order),                    // PhotometricInterpretation: YCbCr
		longEntry(0x0111, offset, order),                // StripOffsets
		shortEntry(0x0115, 3, order),                    // SamplesPerPixel
		longEntry(0x0117, length, order),                // StripByteCounts
	};
}

// IFD0 states orientation and points to a SubIFD that holds jpeg as a preview of size; the file has no image of its own
[[nodiscard]] inline QByteArray tiffWithJpegPreview(ByteOrder order, uint16_t orientation, const QByteArray& jpeg, QSize size)
{
	const uint32_t subIfd = 8 + ifdSize(2);
	const uint32_t jpegOffset = subIfd + static_cast<uint32_t>(ifdAt(order, subIfd, jpegPreviewEntries(order, size, 0, 0)).size());
	return tiffHeader(order) + ifdAt(order, 8, { shortEntry(OrientationTag, orientation, order), longEntry(0x014A, subIfd, order) })
		+ ifdAt(order, subIfd, jpegPreviewEntries(order, size, jpegOffset, static_cast<uint32_t>(jpeg.size()))) + jpeg;
}

// The entries of an IFD that stores an uncompressed 8-bit gray image of size as one strip at offset
[[nodiscard]] inline std::vector<TestEntry> grayImageEntries(ByteOrder order, QSize size, uint32_t offset, uint32_t newSubfileType)
{
	return {
		longEntry(0x00FE, newSubfileType, order),
		longEntry(0x0100, static_cast<uint32_t>(size.width()), order),
		longEntry(0x0101, static_cast<uint32_t>(size.height()), order),
		shortEntry(0x0102, 8, order), // BitsPerSample
		shortEntry(0x0103, 1, order), // Compression: none
		shortEntry(0x0106, 1, order), // PhotometricInterpretation: BlackIsZero
		longEntry(0x0111, offset, order), // StripOffsets
		shortEntry(0x0115, 1, order), // SamplesPerPixel
		longEntry(0x0117, static_cast<uint32_t>(size.width() * size.height()), order), // StripByteCounts
	};
}

enum class FullSizeIfd { SubIfd, Chained };

// A TIFF that starts with a black thumbnail, 8x4, marked as reduced-resolution. Its full-size image, 64x32 and light gray, is IFD0's
// SubIFD or the IFD chained after it. The extra entries, in tag order after the image's own, belong to IFD0 and to the full-size image's IFD.
[[nodiscard]] inline QByteArray tiffWithThumbnailFirst(ByteOrder order, FullSizeIfd placement, const std::vector<TestEntry>& ifd0Extra = {},
	const std::vector<TestEntry>& fullSizeExtra = {})
{
	const QSize thumbnail{ 8, 4 }, fullSize{ 64, 32 };
	const auto withExtra = [](std::vector<TestEntry> entries, const std::vector<TestEntry>& extra) {
		entries.insert(entries.end(), extra.begin(), extra.end());
		std::ranges::stable_sort(entries, {}, &TestEntry::tag); // as TIFF requires
		return entries;
	};
	const auto ifd0 = [&](uint32_t fullSizeIfd, uint32_t data) {
		std::vector<TestEntry> entries = withExtra(grayImageEntries(order, thumbnail, data, 1), ifd0Extra);
		if (placement == FullSizeIfd::SubIfd)
			entries = withExtra(std::move(entries), { longEntry(0x014A, fullSizeIfd, order) });
		return ifdAt(order, 8, entries, placement == FullSizeIfd::Chained ? fullSizeIfd : 0);
	};
	const uint32_t fullSizeIfd = 8 + static_cast<uint32_t>(ifd0(0, 0).size());
	const auto fullSizeEntries = [&](uint32_t data) { return withExtra(grayImageEntries(order, fullSize, data, 0), fullSizeExtra); };
	const uint32_t data = fullSizeIfd + static_cast<uint32_t>(ifdAt(order, fullSizeIfd, fullSizeEntries(0)).size());
	return tiffHeader(order) + ifd0(fullSizeIfd, data) + ifdAt(order, fullSizeIfd, fullSizeEntries(data + 8 * 4)) + QByteArray(8 * 4, '\0')
		+ QByteArray(64 * 32, '\xC8');
}

// With the terminating NUL
[[nodiscard]] inline QByteArray ascii(const char* text)
{
	return QByteArray{ text, static_cast<qsizetype>(std::strlen(text) + 1) };
}

[[nodiscard]] inline QByteArray pngChunk(const char* type, const QByteArray& data)
{
	return bytesOf(static_cast<uint32_t>(data.size()), ByteOrder::Big) + type + data + QByteArray(4, '\0'); // the CRC is not checked
}

// An APP2 segment holding one part of an ICC profile
[[nodiscard]] inline QByteArray iccSegment(uint8_t sequence, uint8_t count, const QByteArray& part)
{
	return segment(0xE2, QByteArray{ "ICC_PROFILE\0", 12 } + static_cast<char>(sequence) + static_cast<char>(count) + part);
}

// By directory, then tag: exifApp1FromTags() sorts each IFD's entries
[[nodiscard]] inline std::vector<ImageMetadata::ExifEntry> sortedEntries(std::vector<ImageMetadata::ExifEntry> entries)
{
	std::ranges::sort(entries, {}, [](const ImageMetadata::ExifEntry& entry) { return std::pair{ entry.directory, entry.tag }; });
	return entries;
}

[[nodiscard]] inline const ImageMetadata::ExifEntry* findEntry(const ImageMetadata::ExifTags& tags, ImageMetadata::ExifDirectory directory, uint16_t tag)
{
	const auto entry = std::ranges::find_if(tags.entries, [&](const ImageMetadata::ExifEntry& e) { return e.directory == directory && e.tag == tag; });
	return entry != tags.entries.end() ? &*entry : nullptr;
}

// One of data/samples.qrc's files
[[nodiscard]] inline QByteArray sampleFile(const char* name)
{
	QFile file{ QStringLiteral(":/image-metadata/") + QLatin1String{ name } };
	REQUIRE(file.open(QIODevice::ReadOnly));
	return file.readAll();
}
