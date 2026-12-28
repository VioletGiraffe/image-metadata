#include "CaptureMetadata.h"
#include "EmbeddedMetadata.h"
#include "Exif.h"
#include "ExifTagNames.h"
#include "ExifValues.h"
#include "Jpeg.h"
#include "MetadataTestData.h"
#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"

#include <QByteArray>
#include <QSize>
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

using namespace ImageMetadata;
using Transformations = QImageIOHandler::Transformations;

namespace {

[[nodiscard]] QByteArray jpegWithOrientation(uint16_t orientation, ByteOrder order = ByteOrder::Little)
{
	return jpegFile(exifSegment(exifTiff(order, { { OrientationTag, orientation } })));
}

// readJpegExif()'s verdict, which declaresAdobeRgb() must match for the same EXIF
[[nodiscard]] bool adobeRgbDeclared(const QByteArray& tiff)
{
	const bool fromJpeg = readJpegExif(jpegFile(exifSegment(tiff))).adobeRgb;
	REQUIRE(declaresAdobeRgb(exifTagsFromTiff(tiff)) == fromJpeg);
	return fromJpeg;
}

// Entries in every directory, with values in and out of their entries; the MakerNote's length is odd
struct SampleIfds
{
	std::vector<TestEntry> ifd0, exif, gps, interoperability, ifd1;
};

[[nodiscard]] SampleIfds sampleIfds(ByteOrder order)
{
	return {
		.ifd0 = { { MakeTag, AsciiType, 6, ascii("Canon") }, { OrientationTag, ShortType, 1, bytesOf<uint16_t>(6, order) } },
		.exif = {
			{ 0x829A, RationalType, 1, bytesOf<uint32_t>(1, order) + bytesOf<uint32_t>(250, order) }, // ExposureTime
			{ 0xA001, ShortType, 1, bytesOf<uint16_t>(1, order) },                                    // ColorSpace
			{ MakerNoteTag, UndefinedType, 9, QByteArray{ "MakerNote", 9 } },
		},
		.gps = { { 0x0000, ByteType, 4, QByteArray{ "\x02\x03\x00\x00", 4 } } }, // GPSVersionID
		.interoperability = { { 0x0001, AsciiType, 4, ascii("R98") } },
		.ifd1 = { { 0x0201, LongType, 1, bytesOf<uint32_t>(1234, order) } }, // JPEGInterchangeFormat
	};
}

[[nodiscard]] QByteArray sampleTiff(ByteOrder order)
{
	const SampleIfds ifds = sampleIfds(order);
	return tiffWithIfds(order, ifds.ifd0, ifds.exif, ifds.gps, ifds.interoperability, ifds.ifd1);
}

// sampleTiff()'s entries in the order exifTagsFromApp1() reads them: each sub-IFD where IFD0 or the Exif IFD points to it, IFD1 last
[[nodiscard]] ExifTags sampleTags(ByteOrder order)
{
	const SampleIfds ifds = sampleIfds(order);
	ExifTags tags{ .littleEndian = order == ByteOrder::Little };
	const auto add = [&](ExifDirectory directory, const std::vector<TestEntry>& entries) {
		for (const TestEntry& entry : entries)
			tags.entries.push_back({ directory, entry.tag, entry.type, entry.count, entry.value });
	};
	add(ExifDirectory::Ifd0, ifds.ifd0);
	add(ExifDirectory::Exif, ifds.exif);
	add(ExifDirectory::Interoperability, ifds.interoperability);
	add(ExifDirectory::Gps, ifds.gps);
	add(ExifDirectory::Ifd1, ifds.ifd1);
	return tags;
}

void removeDirectory(ExifTags& tags, ExifDirectory directory)
{
	std::erase_if(tags.entries, [&](const ExifEntry& entry) { return entry.directory == directory; });
}

// The EXIF of a JPEG source: Orientation, PixelXDimension as a SHORT, PixelYDimension as a LONG, a MakerNote, and IFD1
[[nodiscard]] QByteArray jpegSourceTiff(ByteOrder order, uint16_t orientation)
{
	return tiffWithIfds(order,
		{ { MakeTag, AsciiType, 6, ascii("Canon") }, { OrientationTag, ShortType, 1, bytesOf(orientation, order) } },
		{
			{ MakerNoteTag, UndefinedType, 9, QByteArray{ "MakerNote", 9 } },
			{ PixelXDimensionTag, ShortType, 1, bytesOf<uint16_t>(6000, order) },
			{ PixelYDimensionTag, LongType, 1, bytesOf<uint32_t>(4000, order) },
		},
		{}, {},
		{ { 0x0201, LongType, 1, bytesOf<uint32_t>(1234, order) } });
}

[[nodiscard]] QByteArray rational(uint32_t numerator, uint32_t denominator, ByteOrder order)
{
	return bytesOf(numerator, order) + bytesOf(denominator, order);
}

constexpr uint16_t BitsPerSampleTag = 0x0102, PhotometricTag = 0x0106, SamplesPerPixelTag = 0x0115, ExtraSamplesTag = 0x0152, SampleFormatTag = 0x0153;

[[nodiscard]] TestEntry shortsEntry(uint16_t tag, std::initializer_list<uint16_t> values, ByteOrder order)
{
	QByteArray bytes;
	for (const uint16_t value : values)
		bytes += bytesOf(value, order);
	return TestEntry{ tag, ShortType, static_cast<uint32_t>(values.size()), bytes };
}

[[nodiscard]] QByteArray webpChunk(const char* type, const QByteArray& data)
{
	QByteArray chunk = type + bytesOf(static_cast<uint32_t>(data.size()), ByteOrder::Little) + data;
	return data.size() % 2 ? chunk + '\0' : chunk;
}

[[nodiscard]] QByteArray webp(const QByteArray& chunks)
{
	return "RIFF" + bytesOf(static_cast<uint32_t>(4 + chunks.size()), ByteOrder::Little) + "WEBP" + chunks;
}

[[nodiscard]] ExifEntry exifEntry(ExifDirectory directory, uint16_t tag, uint16_t type, uint32_t count, QByteArray value)
{
	return { directory, tag, type, count, std::move(value) };
}

} // namespace

TEST_CASE("readJpegExif orientation: every orientation value in both byte orders", "[exif]")
{
	struct Expected
	{
		uint16_t value;
		Transformations transformations;
	};
	const Expected expected[]{
		{ 1, QImageIOHandler::TransformationNone },
		{ 2, QImageIOHandler::TransformationMirror },
		{ 3, QImageIOHandler::TransformationRotate180 },
		{ 4, QImageIOHandler::TransformationFlip },
		{ 5, QImageIOHandler::TransformationFlipAndRotate90 },
		{ 6, QImageIOHandler::TransformationRotate90 },
		{ 7, QImageIOHandler::TransformationMirrorAndRotate90 },
		{ 8, QImageIOHandler::TransformationRotate270 },
		// Outside the range EXIF defines
		{ 0, QImageIOHandler::TransformationNone },
		{ 9, QImageIOHandler::TransformationNone },
	};

	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		for (const auto& [value, transformations] : expected)
		{
			const bool littleEndian = order == ByteOrder::Little;
			CAPTURE(littleEndian, value);
			REQUIRE(readJpegExif(jpegWithOrientation(value, order)).orientation == transformations);
		}
	}
}

TEST_CASE("readJpegExif orientation: found among other entries and segments", "[exif]")
{
	const QByteArray exif = exifSegment(exifTiff(ByteOrder::Big, { { MakeTag, 3 }, { OrientationTag, 6 }, { 0x0131, 8 } }));
	const QByteArray app0 = segment(0xE0, QByteArray(14, '\0'));
	const QByteArray xmp = segment(0xE1, "http://ns.adobe.com/xap/1.0/");

	REQUIRE(readJpegExif(jpegFile(app0 + xmp + exif)).orientation == QImageIOHandler::TransformationRotate90);
	REQUIRE(readJpegExif(jpegFile(QByteArray{ "\xFF\xFF" } + exif)).orientation == QImageIOHandler::TransformationRotate90); // fill bytes before the marker
}

TEST_CASE("readJpegExif orientation: none without an orientation before the scan", "[exif]")
{
	const QByteArray exif = exifSegment(exifTiff(ByteOrder::Little, { { OrientationTag, 6 } }));

	REQUIRE(readJpegExif({}).orientation == QImageIOHandler::TransformationNone);
	REQUIRE(readJpegExif(Soi).orientation == QImageIOHandler::TransformationNone);
	REQUIRE(readJpegExif(jpegFile({})).orientation == QImageIOHandler::TransformationNone);
	REQUIRE(readJpegExif(jpegFile(exifSegment(exifTiff(ByteOrder::Little, { { MakeTag, 6 } })))).orientation == QImageIOHandler::TransformationNone);
	REQUIRE(readJpegExif(jpegFile(segment(0xE1, "http://ns.adobe.com/xap/1.0/"))).orientation == QImageIOHandler::TransformationNone);
	REQUIRE(readJpegExif(Soi + Scan + exif).orientation == QImageIOHandler::TransformationNone);
}

TEST_CASE("readJpegExif orientation: malformed input yields none", "[exif]")
{
	const QByteArray tiff = exifTiff(ByteOrder::Little, { { OrientationTag, 6 } });
	const QByteArray exif = exifSegment(tiff);
	REQUIRE(readJpegExif(jpegFile(exif)).orientation == QImageIOHandler::TransformationRotate90);

	SECTION("the file cut anywhere")
	{
		const QByteArray whole = jpegFile(exif);
		const qsizetype exifEnd = Soi.size() + exif.size();
		for (qsizetype cut = 0; cut < whole.size(); ++cut)
		{
			CAPTURE(cut);
			const Transformations found = readJpegExif(whole.first(cut)).orientation;
			REQUIRE(found == (cut < exifEnd ? QImageIOHandler::TransformationNone : QImageIOHandler::TransformationRotate90));
		}
	}

	SECTION("a segment length below its own two bytes")
	{
		QByteArray damaged = jpegFile(exif);
		damaged[Soi.size() + 2] = 0;
		damaged[Soi.size() + 3] = 1;
		REQUIRE(readJpegExif(damaged).orientation == QImageIOHandler::TransformationNone);
	}

	SECTION("a damaged TIFF header")
	{
		const auto withTiffByte = [&](qsizetype offset, char value) {
			QByteArray damaged = tiff;
			damaged[offset] = value;
			return jpegFile(exifSegment(damaged));
		};
		REQUIRE(readJpegExif(withTiffByte(0, 'X')).orientation == QImageIOHandler::TransformationNone);  // byte order mark
		REQUIRE(readJpegExif(withTiffByte(2, 43)).orientation == QImageIOHandler::TransformationNone);   // 42
		REQUIRE(readJpegExif(withTiffByte(4, 4)).orientation == QImageIOHandler::TransformationNone);    // IFD0 inside the header
		REQUIRE(readJpegExif(withTiffByte(4, 100)).orientation == QImageIOHandler::TransformationNone);  // IFD0 past the end
		REQUIRE(readJpegExif(jpegFile(exifSegment(tiff.first(7)))).orientation == QImageIOHandler::TransformationNone);
	}

	SECTION("an entry count past the end of the data")
	{
		QByteArray damaged = exifTiff(ByteOrder::Little, { { MakeTag, 6 } });
		damaged[8] = 100;
		REQUIRE(readJpegExif(jpegFile(exifSegment(damaged))).orientation == QImageIOHandler::TransformationNone);
	}
}

TEST_CASE("readJpegExif resolution: both densities per inch or centimeter; empty otherwise", "[exif]")
{
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const bool littleEndian = order == ByteOrder::Little;
		CAPTURE(littleEndian);
		const auto density = [order](uint16_t tag, uint32_t numerator, uint32_t denominator) {
			return TestEntry{ tag, RationalType, 1, bytesOf(numerator, order) + bytesOf(denominator, order) };
		};
		const auto dotsPerMeter = [order](const std::vector<TestEntry>& ifd0, const std::vector<TestEntry>& ifd1 = {}) {
			return readJpegExif(jpegFile(exifSegment(tiffWithIfds(order, ifd0, {}, {}, {}, ifd1)))).dotsPerMeter;
		};
		const TestEntry x = density(0x011A, 300, 1), y = density(0x011B, 1440, 10);
		const auto unit = [order](uint16_t value) { return shortEntry(0x0128, value, order); };

		CHECK(dotsPerMeter({ x, y, unit(2) }) == QSize{ 11811, 5669 });
		CHECK(dotsPerMeter({ x, y }) == QSize{ 11811, 5669 }); // inch is the default
		CHECK(dotsPerMeter({ x, y, unit(3) }) == QSize{ 30000, 14400 });

		CHECK(dotsPerMeter({ x, y, unit(1) }).isEmpty()); // no absolute unit
		CHECK(dotsPerMeter({ x, unit(2) }).isEmpty());
		CHECK(dotsPerMeter({ density(0x011A, 300, 0), y, unit(2) }).isEmpty());
		CHECK(dotsPerMeter({ density(0x011A, 0, 1), y, unit(2) }).isEmpty());
		CHECK(dotsPerMeter({ density(0x011A, 0xFFFFFFFF, 1), y, unit(2) }).isEmpty());
		CHECK(dotsPerMeter({ shortEntry(0x011A, 300, order), y, unit(2) }).isEmpty());
		CHECK(dotsPerMeter({ shortEntry(OrientationTag, 1, order) }, { x, y, unit(2) }).isEmpty()); // the thumbnail's
	}
}

TEST_CASE("readJpegExif and declaresAdobeRgb: ColorSpace 2 or uncalibrated with the interoperability index R03", "[exif]")
{
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const bool littleEndian = order == ByteOrder::Little;
		CAPTURE(littleEndian);
		REQUIRE(adobeRgbDeclared(exifTiffWithColorSpace(order, 0xFFFF, "R03")));
		REQUIRE(adobeRgbDeclared(exifTiffWithColorSpace(order, 2)));

		REQUIRE_FALSE(adobeRgbDeclared(exifTiffWithColorSpace(order, 1)));          // sRGB
		REQUIRE_FALSE(adobeRgbDeclared(exifTiffWithColorSpace(order, 1, "R03")));
		REQUIRE_FALSE(adobeRgbDeclared(exifTiffWithColorSpace(order, 0xFFFF)));
		REQUIRE_FALSE(adobeRgbDeclared(exifTiffWithColorSpace(order, 0xFFFF, "R98"))); // DCF's sRGB
	}

	REQUIRE_FALSE(readJpegExif(jpegWithOrientation(6)).adobeRgb);
}

TEST_CASE("readJpegExif and declaresAdobeRgb: malformed input yields none", "[exif]")
{
	const QByteArray tiff = exifTiffWithColorSpace(ByteOrder::Little, 0xFFFF, "R03");
	REQUIRE(adobeRgbDeclared(tiff));

	// Every cut through the index or before it; the interoperability IFD's next-IFD offset ends the data and is never read
	for (qsizetype cut = 0; cut < tiff.size() - 4; ++cut)
	{
		CAPTURE(cut);
		REQUIRE_FALSE(adobeRgbDeclared(tiff.first(cut)));
	}

	SECTION("a sub-IFD offset past the end")
	{
		QByteArray damaged = tiff;
		damaged[8 + 2 + 8] = 100; // IFD0's Exif IFD pointer
		REQUIRE_FALSE(adobeRgbDeclared(damaged));
	}
}

TEST_CASE("exifTagsFromApp1: the entries of every directory in both byte orders", "[exif]")
{
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const bool littleEndian = order == ByteOrder::Little;
		CAPTURE(littleEndian);
		REQUIRE(exifTagsFromApp1(exifPayload(sampleTiff(order))) == sampleTags(order));
	}
}

TEST_CASE("exifTagsFromApp1: no entries unless the payload holds EXIF", "[exif]")
{
	REQUIRE(exifTagsFromApp1({}).entries.empty());
	REQUIRE(exifTagsFromApp1("http://ns.adobe.com/xap/1.0/").entries.empty());
	REQUIRE(exifTagsFromApp1(sampleTiff(ByteOrder::Little)).entries.empty()); // no Exif header
	REQUIRE(exifTagsFromApp1(exifPayload(QByteArray{ "XX\x2A\0\x08\0\0\0", 8 })).entries.empty());
}

TEST_CASE("exifTagsFromApp1: malformed input keeps the entries it can read", "[exif]")
{
	const QByteArray payload = exifPayload(sampleTiff(ByteOrder::Little));
	const ExifTags whole = exifTagsFromApp1(payload);

	SECTION("the payload cut anywhere")
	{
		for (qsizetype cut = 0; cut < payload.size(); ++cut)
		{
			CAPTURE(cut);
			for (const ExifEntry& entry : exifTagsFromApp1(payload.first(cut)).entries)
				REQUIRE(std::ranges::contains(whole.entries, entry));
		}
	}

	SECTION("a value offset past the end")
	{
		QByteArray damaged = payload;
		damaged.replace(6 + 8 + 2 + 8, 4, QByteArray(4, '\xFF')); // Make's value offset
		ExifTags expected = whole;
		std::erase_if(expected.entries, [](const ExifEntry& entry) { return entry.tag == MakeTag; });
		REQUIRE(exifTagsFromApp1(damaged) == expected);
	}
}

TEST_CASE("exifTagsFromTiff: a file cannot multiply the entries or the size of their values", "[exif]")
{
	constexpr ByteOrder Order = ByteOrder::Little;
	constexpr uint16_t ExifPointer = 0x8769, InteroperabilityPointer = 0xA005;
	struct RawEntry
	{
		uint16_t tag, type;
		uint32_t count, value;
	};
	// The IFD without the next-IFD offset
	const auto ifd = [](const std::vector<RawEntry>& entries) {
		QByteArray bytes = bytesOf(static_cast<uint16_t>(entries.size()), Order);
		for (const RawEntry& entry : entries)
			bytes += bytesOf(entry.tag, Order) + bytesOf(entry.type, Order) + bytesOf(entry.count, Order) + bytesOf(entry.value, Order);
		return bytes;
	};
	const auto tiffWithFirstIfd = [](const QByteArray& ifd0) {
		return QByteArray{ "II\x2A\0\x08\0\0\0", 8 } + ifd0 + bytesOf<uint32_t>(0, Order);
	};

	SECTION("many pointers to one directory, which points to itself as another")
	{
		constexpr int Pointers = 20;
		constexpr uint32_t ExifIfd = 8 + 2 + Pointers * 12 + 4;
		std::vector<RawEntry> exifEntries(Pointers, { InteroperabilityPointer, LongType, 1, ExifIfd });
		exifEntries.push_back({ 0xA001, ShortType, 1, 2 }); // ColorSpace: Adobe RGB
		const QByteArray tiff = tiffWithFirstIfd(ifd(std::vector<RawEntry>(Pointers, { ExifPointer, LongType, 1, ExifIfd }))) + ifd(exifEntries);

		// As the Interoperability directory, its pointers are entries
		const ExifTags tags = exifTagsFromTiff(tiff);
		REQUIRE(std::ranges::count(tags.entries, ExifDirectory::Exif, &ExifEntry::directory) == 1);
		REQUIRE(std::ranges::count(tags.entries, ExifDirectory::Interoperability, &ExifEntry::directory) == Pointers + 1);
		REQUIRE(adobeRgbDeclared(tiff));
	}

	SECTION("the first of two pointers to different places")
	{
		constexpr uint32_t FirstIfd = 8 + 2 + 2 * 12 + 4, SecondIfd = FirstIfd + 2 + 12;
		const QByteArray tiff = tiffWithFirstIfd(ifd({ { ExifPointer, LongType, 1, FirstIfd }, { ExifPointer, LongType, 1, SecondIfd } }))
			+ ifd({ { 0xA001, ShortType, 1, 2 } }) + ifd({ { 0xA001, ShortType, 1, 1 } });
		REQUIRE(exifTagsFromTiff(tiff).entries.size() == 1);
		REQUIRE(adobeRgbDeclared(tiff));
	}

	SECTION("many entries with the same large value")
	{
		constexpr uint32_t Entries = 100, ValueSize = 10'000, ValueOffset = 8 + 2 + (Entries + 1) * 12 + 4;
		std::vector<RawEntry> entries(Entries, { MakerNoteTag, UndefinedType, ValueSize, ValueOffset });
		entries.push_back({ OrientationTag, ShortType, 1, 6 });
		const QByteArray tiff = tiffWithFirstIfd(ifd(entries)) + QByteArray(ValueSize, 'x');

		const ExifTags tags = exifTagsFromTiff(tiff);
		REQUIRE(std::ranges::count(tags.entries, MakerNoteTag, &ExifEntry::tag) == 2);
		REQUIRE(tags.entries.back().tag == OrientationTag); // Small values still fit
	}
}

TEST_CASE("exifTiffFromTags: reads back as the same entries without IFD1; each IFD sorted by tag", "[exif]")
{
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const bool littleEndian = order == ByteOrder::Little;
		CAPTURE(littleEndian);
		const ExifTags read = exifTagsFromTiff(exifTiffFromTags(sampleTags(order)));
		ExifTags expected = sampleTags(order);
		removeDirectory(expected, ExifDirectory::Ifd1);
		REQUIRE(read.littleEndian == littleEndian);
		REQUIRE(sortedEntries(read.entries) == sortedEntries(expected.entries));

		for (const ExifDirectory directory : { ExifDirectory::Ifd0, ExifDirectory::Exif, ExifDirectory::Gps, ExifDirectory::Interoperability })
		{
			std::vector<uint16_t> tags;
			for (const ExifEntry& entry : read.entries)
			{
				if (entry.directory == directory)
					tags.push_back(entry.tag);
			}
			REQUIRE(std::ranges::is_sorted(tags));
		}
	}
}

TEST_CASE("exifTiffFromTags: every IFD and every value outside its entry starts on a word boundary", "[exif]")
{
	const QByteArray bytes = exifTiffFromTags(sampleTags(ByteOrder::Little));
	// A copy: GCC's -Warray-bounds follows QByteArray::data() into its 1-byte empty-array fallback and flags these reads
	const std::vector<char> tiff(bytes.cbegin(), bytes.cend());
	const auto read16 = [&](qsizetype offset) { return qFromLittleEndian<uint16_t>(tiff.data() + offset); };
	const auto read32 = [&](qsizetype offset) { return qFromLittleEndian<uint32_t>(tiff.data() + offset); };
	const auto typeSize = [](uint16_t type) { return type == ShortType ? 2 : type == LongType ? 4 : type == RationalType ? 8 : 1; };

	std::vector<uint32_t> ifds{ read32(4) };
	for (size_t i = 0; i < ifds.size(); ++i)
	{
		const uint32_t ifd = ifds[i];
		CAPTURE(ifd);
		REQUIRE(ifd % 2 == 0);
		for (int e = 0; e < read16(ifd); ++e)
		{
			const qsizetype entry = ifd + 2 + 12 * e;
			const uint16_t tag = read16(entry);
			if ((i == 0 && (tag == 0x8769 || tag == 0x8825)) || tag == 0xA005)
				ifds.push_back(read32(entry + 8));
			else if (read32(entry + 4) * typeSize(read16(entry + 2)) > 4)
				REQUIRE(read32(entry + 8) % 2 == 0);
		}
	}
	REQUIRE(ifds.size() == 4);
}

TEST_CASE("exifTiffFromTags: empty without entries to write or with more than an IFD can count", "[exif]")
{
	REQUIRE(exifTiffFromTags({}).isEmpty());

	ExifTags onlyIfd1 = sampleTags(ByteOrder::Little);
	std::erase_if(onlyIfd1.entries, [](const ExifEntry& entry) { return entry.directory != ExifDirectory::Ifd1; });
	REQUIRE(exifTiffFromTags(onlyIfd1).isEmpty());

	const std::vector<ExifEntry> mostEntries(65535, { ExifDirectory::Gps, 0x0000, ByteType, 1, "x" });
	REQUIRE(exifTagsFromTiff(exifTiffFromTags({ .entries = mostEntries })).entries.size() == mostEntries.size());
	std::vector<ExifEntry> tooMany = mostEntries;
	tooMany.push_back(mostEntries.front());
	REQUIRE(exifTiffFromTags({ .entries = tooMany }).isEmpty());
}

TEST_CASE("jpegWithExif and pngWithExif: EXIF too large for a JPEG's segment goes into a PNG", "[exif]")
{
	// The TIFF header and an IFD0 of one entry take 26 bytes of the 65527 a segment holds after the Exif header; an odd value is padded
	const auto tiffWithValueOf = [](qsizetype size) {
		return exifTiffFromTags({ .entries = { { ExifDirectory::Ifd0, 0x9C9C, ByteType, static_cast<uint32_t>(size), QByteArray(size, 'x') } } });
	};
	const QByteArray fitting = tiffWithValueOf(65500), tooLarge = tiffWithValueOf(65501);
	REQUIRE(fitting.size() == MaxJpegExifTiffSize - 1);
	REQUIRE(tooLarge.size() == MaxJpegExifTiffSize + 1);

	CHECK(readEmbeddedMetadata(jpegWithExif(jpegFile({}), fitting)).exif == exifTagsFromTiff(fitting));
	CHECK(jpegWithExif(jpegFile({}), tooLarge) == jpegFile({}));

	const QByteArray png = QByteArray{ "\x89PNG\r\n\x1A\n", 8 } + pngChunk("IHDR", QByteArray(13, '\0')) + pngChunk("IEND", {});
	CHECK(readEmbeddedMetadata(pngWithExif(png, tooLarge)).exif == exifTagsFromTiff(tooLarge));
}

TEST_CASE("pngWithExif: a chunk after IHDR with its CRC", "[exif]")
{
	const QByteArray header = QByteArray{ "\x89PNG\r\n\x1A\n", 8 } + pngChunk("IHDR", QByteArray(13, '\0'));
	const QByteArray rest = pngChunk("IDAT", "x") + pngChunk("IEND", {});
	const QByteArray tiff{ "II*\0\x08\0\0\0\0\0\0\0\0\0", 14 };

	const QByteArray crc = QByteArray::fromHex("6fca5c47"); // from zlib's crc32()
	CHECK(pngWithExif(header + rest, tiff) == header + bytesOf<uint32_t>(14, ByteOrder::Big) + "eXIf" + tiff + crc + rest);
	CHECK(pngWithExif(header + rest, {}) == header + rest);
}

TEST_CASE("prepareExifTagsForOutput: keeps what describes the output image", "[exif]")
{
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const bool littleEndian = order == ByteOrder::Little;
		CAPTURE(littleEndian);
		ExifTags tags = sampleTags(order);
		tags.entries.push_back({ ExifDirectory::Ifd0, 0x0111, LongType, 1, bytesOf<uint32_t>(5000, order) });          // StripOffsets
		tags.entries.push_back({ ExifDirectory::Ifd0, 0xC612, ByteType, 4, QByteArray{ "\x01\x04\x00\x00", 4 } });      // DNGVersion
		tags.entries.push_back({ ExifDirectory::Exif, PixelXDimensionTag, ShortType, 1, bytesOf<uint16_t>(6000, order) }); // without PixelYDimension
		prepareExifTagsForOutput(tags, QSize{ 300, 200 });

		ExifTags expected = sampleTags(order);
		removeDirectory(expected, ExifDirectory::Ifd1);
		std::erase_if(expected.entries, [](const ExifEntry& entry) { return entry.tag == MakerNoteTag; });
		for (ExifEntry& entry : expected.entries)
		{
			if (entry.tag == OrientationTag)
				entry.value = bytesOf<uint16_t>(1, order);
		}
		expected.entries.push_back({ ExifDirectory::Exif, PixelXDimensionTag, LongType, 1, bytesOf<uint32_t>(300, order) });
		expected.entries.push_back({ ExifDirectory::Exif, PixelYDimensionTag, LongType, 1, bytesOf<uint32_t>(200, order) });
		REQUIRE(sortedEntries(tags.entries) == sortedEntries(expected.entries));
	}
}

TEST_CASE("prepareExifTagsForOutput: adds no orientation; no pixel dimensions without other Exif entries", "[exif]")
{
	const ExifTags make{ .entries = { { ExifDirectory::Ifd0, MakeTag, AsciiType, 6, ascii("Canon") } } };
	ExifTags tags = make;
	prepareExifTagsForOutput(tags, QSize{ 300, 200 });
	REQUIRE(tags == make);
}

TEST_CASE("jpegExifTiffForOutput: the JPEG's own EXIF edited in place", "[exif]")
{
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		for (const uint16_t orientation : { uint16_t{ 1 }, uint16_t{ 6 } })
		{
			const bool littleEndian = order == ByteOrder::Little;
			CAPTURE(littleEndian, orientation);
			const QByteArray sourceTiff = jpegSourceTiff(order, orientation);
			const QByteArray output = jpegExifTiffForOutput(jpegFile(exifSegment(sourceTiff)), QSize{ 300, 200 });
			REQUIRE(output.size() == sourceTiff.size());

			ExifTags expected = exifTagsFromTiff(sourceTiff);
			for (ExifEntry& entry : expected.entries)
			{
				if (entry.tag == OrientationTag)
					entry.value = bytesOf<uint16_t>(1, order);
				else if (entry.tag == PixelXDimensionTag)
					entry.value = bytesOf<uint16_t>(300, order);
				else if (entry.tag == PixelYDimensionTag)
					entry.value = bytesOf<uint32_t>(200, order);
			}
			// The thumbnail keeps the source's orientation
			if (orientation != 1)
				removeDirectory(expected, ExifDirectory::Ifd1);
			REQUIRE(exifTagsFromTiff(output) == expected);
		}
	}
}

TEST_CASE("jpegExifTiffForOutput: empty for a JPEG without EXIF", "[exif]")
{
	REQUIRE(jpegExifTiffForOutput(jpegFile({}), QSize{ 300, 200 }).isEmpty());
	REQUIRE(jpegExifTiffForOutput(jpegFile(segment(0xE1, "http://ns.adobe.com/xap/1.0/")), QSize{ 300, 200 }).isEmpty());
}

TEST_CASE("ExifTagsAssembler: leaves out sub-IFD pointers; unknown types; the MakerNote; a tag found again", "[exif]")
{
	ExifTagsAssembler assembler;
	CHECK_FALSE(assembler.takenValueSize(ExifDirectory::Ifd0, 0x8769, LongType, 1)); // the Exif IFD's pointer
	CHECK_FALSE(assembler.takenValueSize(ExifDirectory::Exif, 0xA005, LongType, 1)); // the interoperability IFD's
	CHECK_FALSE(assembler.takenValueSize(ExifDirectory::Exif, 0x829A, 14, 1));
	CHECK_FALSE(assembler.takenValueSize(ExifDirectory::Exif, MakerNoteTag, UndefinedType, 9));
	CHECK(assembler.takenValueSize(ExifDirectory::Exif, 0x829A, RationalType, 2) == 16);

	const ExifEntry iso{ ExifDirectory::Exif, 0x8827, ShortType, 1, bytesOf<uint16_t>(400, ByteOrder::Little) };
	assembler.add(iso, true);
	CHECK_FALSE(assembler.takenValueSize(ExifDirectory::Exif, 0x8827, ShortType, 1));
	assembler.add({ ExifDirectory::Exif, 0x8827, ShortType, 1, bytesOf<uint16_t>(800, ByteOrder::Little) }, true);
	assembler.add({ ExifDirectory::Exif, MakerNoteTag, UndefinedType, 9, QByteArray{ "MakerNote", 9 } }, true);
	CHECK(assembler.takeTags() == ExifTags{ .littleEndian = true, .entries = { iso } });
}

TEST_CASE("ExifTagsAssembler: the first entry's byte order; the values of others reversed into it", "[exif]")
{
	ExifTagsAssembler assembler;
	assembler.add({ ExifDirectory::Exif, 0x8827, ShortType, 1, bytesOf<uint16_t>(400, ByteOrder::Big) }, false);
	assembler.add({ ExifDirectory::Exif, PixelXDimensionTag, LongType, 1, bytesOf<uint32_t>(6000, ByteOrder::Little) }, true);
	assembler.add({ ExifDirectory::Exif, 0x829A, RationalType, 1, rational(1, 250, ByteOrder::Little) }, true);
	assembler.add({ ExifDirectory::Exif, 0x9003, AsciiType, 3, ascii("ab") }, true);

	const ExifTags expected{ .littleEndian = false, .entries = {
		{ ExifDirectory::Exif, 0x8827, ShortType, 1, bytesOf<uint16_t>(400, ByteOrder::Big) },
		{ ExifDirectory::Exif, PixelXDimensionTag, LongType, 1, bytesOf<uint32_t>(6000, ByteOrder::Big) },
		{ ExifDirectory::Exif, 0x829A, RationalType, 1, rational(1, 250, ByteOrder::Big) },
		{ ExifDirectory::Exif, 0x9003, AsciiType, 3, ascii("ab") },
	} };
	CHECK(assembler.takeTags() == expected);
}

TEST_CASE("ExifTagsAssembler: IFD0 is the first candidate holding a Make or else the first; it precedes the other directories", "[exif]")
{
	const ExifEntry width{ ExifDirectory::Ifd0, 0x0100, LongType, 1, bytesOf<uint32_t>(6000, ByteOrder::Little) };
	const ExifEntry make{ ExifDirectory::Ifd0, MakeTag, AsciiType, 9, ascii("FUJIFILM") };
	const ExifEntry orientation{ ExifDirectory::Ifd0, OrientationTag, ShortType, 1, bytesOf<uint16_t>(1, ByteOrder::Little) };
	const ExifEntry exposure{ ExifDirectory::Exif, 0x829A, RationalType, 1, rational(1, 250, ByteOrder::Little) };

	ExifTagsAssembler assembler;
	assembler.add(exposure, true);
	assembler.add(width, true, 0);
	assembler.add(make, true, 1);
	assembler.add(width, true, 1); // the same tag in another IFD
	CHECK(assembler.takeTags().entries == std::vector{ make, width, exposure });
	CHECK(assembler.takeTags() == ExifTags{});

	assembler.add(width, true, 1);
	assembler.add(orientation, true, -1);
	CHECK(assembler.takeTags().entries == std::vector{ orientation });
}

TEST_CASE("jpegWithExif: the segment follows SOI and APP0 when present", "[exif]")
{
	const QByteArray tiff = sampleTiff(ByteOrder::Little), payload = exifPayload(tiff);
	const QByteArray app0 = segment(0xE0, QByteArray{ "JFIF\0\x01\x01\0\0\x01\0\x01\0\0", 14 });

	REQUIRE(jpegWithExif(jpegFile({}), tiff) == jpegFile(segment(0xE1, payload)));
	REQUIRE(jpegWithExif(jpegFile(app0), tiff) == jpegFile(app0 + segment(0xE1, payload)));
	REQUIRE(jpegWithExif(jpegFile(app0), {}) == jpegFile(app0));

	const QByteArray written = jpegWithExif(jpegFile(app0), tiff);
	const std::optional<QByteArrayView> found = findExifApp1(written);
	REQUIRE(found);
	REQUIRE(found->toByteArray() == payload);
}

TEST_CASE("readEmbeddedMetadata JPEG: the EXIF and the ICC profile joined from its parts in sequence order", "[exif]")
{
	const QByteArray tiff = sampleTiff(ByteOrder::Little);
	const EmbeddedMetadata metadata = readEmbeddedMetadata(jpegFile(exifSegment(tiff) + iccSegment(2, 2, "-second") + iccSegment(1, 2, "first")));
	CHECK(metadata.exif == exifTagsFromTiff(tiff));
	CHECK(metadata.iccProfile == "first-second");

	SECTION("a profile missing a part is left out")
	{
		CHECK(readEmbeddedMetadata(jpegFile(iccSegment(1, 2, "first"))).iccProfile.isEmpty());
		CHECK(readEmbeddedMetadata(jpegFile(iccSegment(2, 2, "-second") + iccSegment(3, 2, "third"))).iccProfile.isEmpty());
	}
}

TEST_CASE("readEmbeddedMetadata TIFF: the file's own directories and InterColorProfile", "[exif]")
{
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const QByteArray profile{ "profile data" };
		const QByteArray tiff = tiffWithIfds(order, { { MakeTag, AsciiType, 6, ascii("Canon") }, { 0x8773, UndefinedType, 12, profile } });
		const EmbeddedMetadata metadata = readEmbeddedMetadata(tiff);
		CHECK(metadata.exif == exifTagsFromTiff(tiff));
		CHECK(metadata.exif.entries.size() == 2);
		CHECK(metadata.iccProfile == profile);
	}
}

TEST_CASE("readEmbeddedMetadata PNG: eXIf with or without APP1's header; iCCP decompressed", "[exif]")
{
	const QByteArray tiff = sampleTiff(ByteOrder::Big);
	const QByteArray profile = QByteArray{ "an ICC profile, " }.repeated(20);
	// qCompress puts the size first, then the zlib stream iCCP holds
	const QByteArray iccp = QByteArray{ "Profile name" } + '\0' + '\0' + qCompress(profile).sliced(4);
	const QByteArray header = QByteArray{ "\x89PNG\r\n\x1A\n", 8 } + pngChunk("IHDR", QByteArray(13, '\0'));

	for (const QByteArray& exifChunk : { tiff, exifPayload(tiff) })
	{
		const EmbeddedMetadata metadata = readEmbeddedMetadata(header + pngChunk("iCCP", iccp) + pngChunk("IDAT", "x") + pngChunk("eXIf", exifChunk)
			+ pngChunk("IEND", {}));
		CHECK(metadata.exif == exifTagsFromTiff(tiff));
		CHECK(metadata.iccProfile == profile);
	}

	SECTION("a chunk running past the end ends the walk")
	{
		const QByteArray truncated = header + pngChunk("eXIf", tiff).chopped(5);
		CHECK(readEmbeddedMetadata(truncated).exif.entries.empty());
	}
}

TEST_CASE("readEmbeddedMetadata TIFF: a file that starts with its thumbnail states its full-size image's fields", "[exif]")
{
	const FullSizeIfd placement = GENERATE(FullSizeIfd::SubIfd, FullSizeIfd::Chained);
	constexpr ByteOrder order = ByteOrder::Little;
	constexpr uint16_t ModelTag = 0x0110, ImageWidthTag = 0x0100;
	const TestEntry thumbnailProfile{ 0x8773, UndefinedType, 9, "thumbnail" };
	const EmbeddedMetadata metadata = readEmbeddedMetadata(tiffWithThumbnailFirst(order, placement,
		{ { MakeTag, AsciiType, 6, ascii("Canon") }, { ModelTag, AsciiType, 6, ascii("Thumb") }, thumbnailProfile }, { { ModelTag, AsciiType, 5, ascii("Full") } }));

	const auto valuesOf = [&](uint16_t tag) {
		std::vector<QByteArray> values;
		for (const ExifEntry& entry : metadata.exif.entries)
		{
			if (entry.directory == ExifDirectory::Ifd0 && entry.tag == tag)
				values.push_back(entry.value);
		}
		return values;
	};
	CHECK(valuesOf(ImageWidthTag) == std::vector{ bytesOf<uint32_t>(64, order) });
	CHECK(valuesOf(ModelTag) == std::vector{ ascii("Full") });
	CHECK(valuesOf(MakeTag) == std::vector{ ascii("Canon") }); // only IFD0 states it
	CHECK(metadata.iccProfile.isEmpty()); // the thumbnail's own
	REQUIRE(metadata.bitDepth);
	CHECK(metadata.bitDepth->bits == 8);
}

TEST_CASE("pngFrameCount: an animated PNG's frames; 1 for another PNG; 0 for another file", "[exif]")
{
	const QByteArray header = QByteArray{ "\x89PNG\r\n\x1A\n", 8 } + pngChunk("IHDR", QByteArray(13, '\0'));
	const QByteArray image = pngChunk("IDAT", "x") + pngChunk("IEND", {});
	const auto animationControl = [](uint32_t frames) { return pngChunk("acTL", bytesOf(frames, ByteOrder::Big) + QByteArray(4, '\0')); };

	CHECK(pngFrameCount(header + image) == 1);
	CHECK(pngFrameCount(header + animationControl(1) + image) == 1);
	CHECK(pngFrameCount(header + animationControl(3) + image) == 3);
	CHECK(pngFrameCount(header + animationControl(0xFFFFFFFF) + image) == std::numeric_limits<int>::max());
	CHECK(pngFrameCount(header + pngChunk("acTL", "abc") + image) == 1); // too short to state a count
	CHECK(pngFrameCount("not a PNG") == 0);
}

TEST_CASE("readEmbeddedMetadata WebP: EXIF with or without APP1's header and ICCP after an odd-sized chunk", "[exif]")
{
	const QByteArray tiff = sampleTiff(ByteOrder::Little);
	for (const QByteArray& exifChunk : { tiff, exifPayload(tiff) })
	{
		const EmbeddedMetadata metadata = readEmbeddedMetadata(webp(webpChunk("VP8X", "odd") + webpChunk("ICCP", "profile") + webpChunk("EXIF", exifChunk)));
		CHECK(metadata.exif == exifTagsFromTiff(tiff));
		CHECK(metadata.iccProfile == "profile");
	}
}

TEST_CASE("pngOrWebPOrientation: from the EXIF; none without one; empty for another file", "[exif]")
{
	const QByteArray turned = exifTiff(ByteOrder::Big, { { OrientationTag, 6 } });
	const auto png = [](const QByteArray& chunks) {
		return QByteArray{ "\x89PNG\r\n\x1A\n", 8 } + pngChunk("IHDR", QByteArray(13, '\0')) + chunks + pngChunk("IDAT", "x") + pngChunk("IEND", {});
	};
	CHECK(pngOrWebPOrientation(png(pngChunk("eXIf", turned))) == QImageIOHandler::TransformationRotate90);
	CHECK(pngOrWebPOrientation(png({})) == QImageIOHandler::TransformationNone);
	CHECK(pngOrWebPOrientation(webp(webpChunk("VP8 ", "data") + webpChunk("EXIF", exifPayload(turned)))) == QImageIOHandler::TransformationRotate90);
	CHECK(pngOrWebPOrientation(webp(webpChunk("VP8 ", "data"))) == QImageIOHandler::TransformationNone);
	CHECK_FALSE(pngOrWebPOrientation(jpegFile(exifSegment(turned))));
}

TEST_CASE("readEmbeddedMetadata bit depth: a JPEG's frame precision; a PNG's IHDR; WebP 8 bits", "[exif]")
{
	// SOF1: 12 bits, 16x16, one component sampled 1x1
	const QByteArray frame = segment(0xC1, QByteArray{ "\x0C\x00\x10\x00\x10\x01\x01\x11\x00", 9 });
	CHECK(readEmbeddedMetadata(jpegFile(frame)).bitDepth == BitDepth{ .bits = 12 });
	CHECK_FALSE(readEmbeddedMetadata(jpegFile({})).bitDepth);

	// IHDR: the width and the height, then the bit depth and the color type
	const auto png = [](char bits, char colorType) {
		return QByteArray{ "\x89PNG\r\n\x1A\n", 8 } + pngChunk("IHDR", QByteArray(8, '\0') + bits + colorType + QByteArray(3, '\0')) + pngChunk("IEND", {});
	};
	CHECK(readEmbeddedMetadata(png(16, 2)).bitDepth == BitDepth{ .bits = 16 });
	CHECK(readEmbeddedMetadata(png(4, 3)).bitDepth == BitDepth{ .bits = 4, .unit = BitDepth::Unit::PaletteIndex });
	CHECK_FALSE(readEmbeddedMetadata(png(0, 2)).bitDepth);

	CHECK(readEmbeddedMetadata(webp(webpChunk("VP8L", "data"))).bitDepth == BitDepth{ .bits = 8 });
}

TEST_CASE("readEmbeddedMetadata JPEG traits: readJpegTraits()'s; none for other files", "[exif]")
{
	// SOF1: 12 bits, 16x16, one component sampled 1x1
	const QByteArray jpeg = jpegFile(segment(0xC1, QByteArray{ "\x0C\x00\x10\x00\x10\x01\x01\x11\x00", 9 }));
	const std::optional<JpegTraits> traits = readEmbeddedMetadata(jpeg).jpegTraits;
	REQUIRE(traits);
	CHECK(traits->storedSize == QSize{ 16, 16 });
	CHECK(traits->precision == 12);
	CHECK(traits->components == readJpegTraits(jpeg)->components);

	CHECK_FALSE(readEmbeddedMetadata(jpegFile({})).jpegTraits);
	CHECK_FALSE(readEmbeddedMetadata(webp(webpChunk("VP8L", "data"))).jpegTraits);
}

TEST_CASE("readEmbeddedMetadata TIFF bit depth: BitsPerSample and SampleFormat taken from the tags; palette; unequal samples", "[exif]")
{
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const auto shorts = [order](uint16_t tag, std::initializer_list<uint16_t> values) { return shortsEntry(tag, values, order); };
		const TestEntry make{ MakeTag, AsciiType, 6, ascii("Canon") };

		const EmbeddedMetadata floats = readEmbeddedMetadata(tiffWithIfds(order, { make, shorts(BitsPerSampleTag, { 16, 16, 16 }), shorts(SampleFormatTag, { 3, 3, 3 }) }));
		CHECK(floats.bitDepth == BitDepth{ .bits = 16, .format = SampleFormat::Float });
		REQUIRE(floats.exif.entries.size() == 1);
		CHECK(floats.exif.entries.front().tag == MakeTag);

		CHECK(readEmbeddedMetadata(tiffWithIfds(order, { shorts(BitsPerSampleTag, { 8, 8 }) })).bitDepth
			== BitDepth{ .bits = 8, .format = SampleFormat::UnsignedInteger });
		CHECK(readEmbeddedMetadata(tiffWithIfds(order, { make })).bitDepth == BitDepth{ .bits = 1, .format = SampleFormat::UnsignedInteger });
		CHECK(readEmbeddedMetadata(tiffWithIfds(order, { shorts(BitsPerSampleTag, { 4 }), shorts(PhotometricTag, { 3 }) })).bitDepth
			== BitDepth{ .bits = 4, .unit = BitDepth::Unit::PaletteIndex });
		CHECK(readEmbeddedMetadata(tiffWithIfds(order, { shorts(BitsPerSampleTag, { 8 }), shorts(SampleFormatTag, { 4 }) })).bitDepth
			== BitDepth{ .bits = 8 });

		const EmbeddedMetadata unequal = readEmbeddedMetadata(tiffWithIfds(order, { shorts(BitsPerSampleTag, { 5, 6, 5 }), shorts(SampleFormatTag, { 1, 1, 1 }) }));
		CHECK_FALSE(unequal.bitDepth);
		CHECK(unequal.exif.entries.size() == 2);
	}
}

TEST_CASE("readEmbeddedMetadata channels: a JPEG's color space; a PNG's color type and tRNS; a TIFF's photometric interpretation", "[exif]")
{
	using Model = Channels::Model;
	// SOF0: 8 bits, 16x16, one component sampled 1x1
	CHECK(readEmbeddedMetadata(jpegFile(segment(0xC0, QByteArray{ "\x08\x00\x10\x00\x10\x01\x01\x11\x00", 9 }))).channels
		== Channels{ .count = 1, .model = Model::Gray });

	const auto png = [](char colorType, bool transparencyChunk) {
		QByteArray file = QByteArray{ "\x89PNG\r\n\x1A\n", 8 } + pngChunk("IHDR", QByteArray(8, '\0') + char{ 8 } + colorType + QByteArray(3, '\0'));
		if (transparencyChunk)
			file += pngChunk("tRNS", QByteArray(2, '\0'));
		return file + pngChunk("IEND", {});
	};
	CHECK(readEmbeddedMetadata(png(2, false)).channels == Channels{ .count = 3, .model = Model::Rgb });
	CHECK(readEmbeddedMetadata(png(6, false)).channels == Channels{ .count = 4, .model = Model::Rgb, .alpha = true });
	CHECK(readEmbeddedMetadata(png(4, false)).channels == Channels{ .count = 2, .model = Model::Gray, .alpha = true });
	CHECK(readEmbeddedMetadata(png(3, true)).channels == Channels{ .count = 1, .model = Model::Palette, .transparency = true });
	CHECK(readEmbeddedMetadata(png(0, true)).channels == Channels{ .count = 1, .model = Model::Gray, .transparency = true });
	CHECK_FALSE(readEmbeddedMetadata(png(5, false)).channels);

	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const auto shorts = [order](uint16_t tag, std::initializer_list<uint16_t> values) { return shortsEntry(tag, values, order); };
		const auto channelsOf = [order](std::vector<TestEntry> ifd0) { return readEmbeddedMetadata(tiffWithIfds(order, std::move(ifd0))).channels; };
		const TestEntry make{ MakeTag, AsciiType, 6, ascii("Canon") };

		const EmbeddedMetadata rgba = readEmbeddedMetadata(tiffWithIfds(order, { make, shorts(SamplesPerPixelTag, { 4 }), shorts(PhotometricTag, { 2 }),
			shorts(ExtraSamplesTag, { 2 }) }));
		CHECK(rgba.channels == Channels{ .count = 4, .model = Model::Rgb, .alpha = true });
		REQUIRE(rgba.exif.entries.size() == 1);
		CHECK(rgba.exif.entries.front().tag == MakeTag);

		CHECK(channelsOf({ shorts(SamplesPerPixelTag, { 4 }), shorts(PhotometricTag, { 5 }) }) == Channels{ .count = 4, .model = Model::Cmyk });
		CHECK(channelsOf({ shorts(SamplesPerPixelTag, { 3 }), shorts(PhotometricTag, { 6 }) }) == Channels{ .count = 3, .model = Model::YCbCr });
		CHECK(channelsOf({ shorts(PhotometricTag, { 3 }) }) == Channels{ .count = 1, .model = Model::Palette });
		CHECK(channelsOf({ shorts(PhotometricTag, { 1 }) }) == Channels{ .count = 1, .model = Model::Gray });
		CHECK(channelsOf({ shorts(SamplesPerPixelTag, { 2 }), shorts(PhotometricTag, { 1 }), shorts(ExtraSamplesTag, { 0 }) })
			== Channels{ .count = 2, .model = Model::Gray });

		const EmbeddedMetadata mismatched = readEmbeddedMetadata(tiffWithIfds(order, { shorts(SamplesPerPixelTag, { 4 }), shorts(PhotometricTag, { 2 }) }));
		CHECK_FALSE(mismatched.channels);
		CHECK(mismatched.exif.entries.size() == 2);
		CHECK_FALSE(channelsOf({ make }));
	}
}

TEST_CASE("readEmbeddedMetadata TIFF samples: the bit depth and the channels of files ImageMagick wrote; the first of two pages", "[exif]")
{
	using Model = Channels::Model;
	constexpr SampleFormat Unsigned = SampleFormat::UnsignedInteger;
	struct Expected
	{
		const char* name;
		BitDepth bitDepth;
		Channels channels;
		int pageCount = 1;
	};
	const Expected expected[]{
		{ "tiff-rgb8.tif", { .bits = 8, .format = Unsigned }, { .count = 3, .model = Model::Rgb } },
		{ "tiff-rgba16-be.tif", { .bits = 16, .format = Unsigned }, { .count = 4, .model = Model::Rgb, .alpha = true } },
		{ "tiff-gray8.tif", { .bits = 8, .format = Unsigned }, { .count = 1, .model = Model::Gray } },
		{ "tiff-bilevel.tif", { .bits = 1, .format = Unsigned }, { .count = 1, .model = Model::Gray } },
		{ "tiff-palette.tif", { .bits = 4, .unit = BitDepth::Unit::PaletteIndex }, { .count = 1, .model = Model::Palette } },
		{ "tiff-cmyk8.tif", { .bits = 8, .format = Unsigned }, { .count = 4, .model = Model::Cmyk } },
		{ "tiff-float32.tif", { .bits = 32, .format = SampleFormat::Float }, { .count = 3, .model = Model::Rgb } },
		{ "tiff-ycbcr-jpeg.tif", { .bits = 8, .format = Unsigned }, { .count = 3, .model = Model::YCbCr } },
		{ "tiff-two-pages.tif", { .bits = 8, .format = Unsigned }, { .count = 1, .model = Model::Gray }, 2 }, // the second page is 16-bit RGB
	};
	constexpr uint16_t ImageWidthTag = 0x0100;
	for (const Expected& sample : expected)
	{
		CAPTURE(sample.name);
		const EmbeddedMetadata metadata = readEmbeddedMetadata(sampleFile(sample.name));
		CHECK(metadata.bitDepth == sample.bitDepth);
		CHECK(metadata.channels == sample.channels);
		CHECK(metadata.pageCount == sample.pageCount);
		CHECK(std::ranges::none_of(metadata.exif.entries, [](const ExifEntry& entry) { return entry.directory == ExifDirectory::Ifd1; }));
		for (const uint16_t tag : { BitsPerSampleTag, PhotometricTag, SamplesPerPixelTag, ExtraSamplesTag, SampleFormatTag })
			CHECK_FALSE(findEntry(metadata.exif, ExifDirectory::Ifd0, tag));
		CHECK(findEntry(metadata.exif, ExifDirectory::Ifd0, ImageWidthTag)); // the other structure tags stay
	}
	CHECK_FALSE(readEmbeddedMetadata(sampleFile("tiff-rgba16-be.tif")).exif.littleEndian);
}

TEST_CASE("tiffPageCount: the IFD chain less reduced-resolution images; a chain that loops back; no TIFF header", "[exif]")
{
	constexpr uint16_t NewSubfileTypeTag = 0x00FE, SubfileTypeTag = 0x00FF;
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const TestEntry make{ MakeTag, AsciiType, 6, ascii("Canon") };
		const auto subfileType = [order](uint16_t tag, uint16_t type, uint32_t value) {
			return TestEntry{ tag, type, 1, type == ShortType ? bytesOf(static_cast<uint16_t>(value), order) : bytesOf(value, order) };
		};
		const auto pagesWithIfd1 = [&](const TestEntry& entry) { return tiffPageCount(tiffWithIfds(order, { make }, {}, {}, {}, { entry })); };

		CHECK(tiffPageCount(tiffWithIfds(order, { make })) == 1);
		CHECK(pagesWithIfd1(subfileType(NewSubfileTypeTag, LongType, 2)) == 2); // bit 1: a page
		CHECK(pagesWithIfd1(subfileType(NewSubfileTypeTag, LongType, 1)) == 1); // bit 0: reduced resolution
		CHECK(pagesWithIfd1(subfileType(NewSubfileTypeTag, ShortType, 1)) == 1);
		CHECK(pagesWithIfd1(subfileType(SubfileTypeTag, ShortType, 2)) == 1); // the older tag: 2 is reduced resolution
		CHECK(pagesWithIfd1(subfileType(SubfileTypeTag, ShortType, 3)) == 2); // 3: a page

		// IFD0 at 8 without entries, its next-IFD offset pointing back at itself
		const QByteArray looping = (order == ByteOrder::Little ? QByteArray{ "II" } : QByteArray{ "MM" }) + bytesOf<uint16_t>(42, order)
			+ bytesOf<uint32_t>(8, order) + bytesOf<uint16_t>(0, order) + bytesOf<uint32_t>(8, order);
		CHECK(tiffPageCount(looping) == 1);
	}
	CHECK(tiffPageCount("not a TIFF") == 0);
}

TEST_CASE("readEmbeddedMetadata WebP channels: lossy YCbCr; lossless RGB; alpha from ALPH or VP8L or VP8X; an animation's first frame", "[exif]")
{
	using Model = Channels::Model;
	// VP8L: the signature, then the width and the height less one in 14 bits each, then the alpha flag
	const auto lossless = [](bool alpha) { return webpChunk("VP8L", QByteArray{ "\x2F", 1 } + bytesOf<uint32_t>(alpha ? 1u << 28 : 0u, ByteOrder::Little)); };
	const auto channelsOf = [](const QByteArray& chunks) { return readEmbeddedMetadata(webp(chunks)).channels; };

	CHECK(channelsOf(webpChunk("VP8 ", "data")) == Channels{ .count = 3, .model = Model::YCbCr });
	CHECK(channelsOf(webpChunk("VP8X", QByteArray(10, '\0')) + webpChunk("ALPH", "a") + webpChunk("VP8 ", "data"))
		== Channels{ .count = 4, .model = Model::YCbCr, .alpha = true });
	CHECK(channelsOf(lossless(false)) == Channels{ .count = 3, .model = Model::Rgb });
	CHECK(channelsOf(lossless(true)) == Channels{ .count = 4, .model = Model::Rgb, .alpha = true });
	CHECK(channelsOf(webpChunk("VP8X", QByteArray{ "\x10", 1 } + QByteArray(9, '\0')) + lossless(false))
		== Channels{ .count = 4, .model = Model::Rgb, .alpha = true });

	// ANMF: the frame's position, size, duration and flags in 16 bytes, then its image chunks
	const QByteArray frame = webpChunk("ANMF", QByteArray(16, '\0') + webpChunk("VP8 ", "data"));
	CHECK(channelsOf(webpChunk("VP8X", QByteArray(10, '\0')) + webpChunk("ANIM", QByteArray(6, '\0')) + frame) == Channels{ .count = 3, .model = Model::YCbCr });
	CHECK_FALSE(channelsOf(webpChunk("VP8X", QByteArray(10, '\0'))));
}

TEST_CASE("readEmbeddedMetadata GIF: the palette's bits from the global or the first local table; transparency from a Graphic Control Extension", "[exif]")
{
	using Model = Channels::Model;
	// The color table flag in bit 7, 2^(n + 1) entries for n in bits 0 to 2
	const auto table = [](uchar flags) { return (flags & 0x80) != 0 ? QByteArray(3 << ((flags & 7) + 1), '\0') : QByteArray{}; };
	// The logical screen descriptor: the size, the packed flags, the background index, the aspect ratio; then the global table
	const auto gif = [&](uchar flags, const QByteArray& blocks) {
		return QByteArray{ "GIF89a\x01\x00\x01\x00", 10 } + static_cast<char>(flags) + QByteArray(2, '\0') + table(flags) + blocks + ';';
	};
	// An image descriptor: the position and the size, the packed flags, then its local table; the image data is left out
	const auto image = [&](uchar flags) { return QByteArray{ "," } + QByteArray(8, '\0') + static_cast<char>(flags) + table(flags); };
	// A Graphic Control Extension: one sub-block of the packed flags, the delay and the transparent index
	const auto control = [](bool transparent) { return QByteArray{ "\x21\xF9\x04", 3 } + static_cast<char>(transparent ? 1 : 0) + QByteArray(4, '\0'); };
	const QByteArray comment = QByteArray{ "\x21\xFE\x03" "abc" "\x02" "de", 9 } + '\0';

	const EmbeddedMetadata global = readEmbeddedMetadata(gif(0xF7, image(0)));
	CHECK(global.bitDepth == BitDepth{ .bits = 8, .unit = BitDepth::Unit::PaletteIndex });
	CHECK(global.channels == Channels{ .count = 1, .model = Model::Palette });
	CHECK(readEmbeddedMetadata(gif(0x81, image(0))).bitDepth == BitDepth{ .bits = 2, .unit = BitDepth::Unit::PaletteIndex });
	CHECK(readEmbeddedMetadata(gif(0, image(0x82))).bitDepth == BitDepth{ .bits = 3, .unit = BitDepth::Unit::PaletteIndex });
	CHECK(readEmbeddedMetadata(gif(0x87, comment + control(true) + image(0))).channels
		== Channels{ .count = 1, .model = Model::Palette, .transparency = true });
	CHECK(readEmbeddedMetadata(gif(0x87, control(false) + image(0))).channels == Channels{ .count = 1, .model = Model::Palette });

	const EmbeddedMetadata tableless = readEmbeddedMetadata(gif(0, image(0)));
	CHECK_FALSE(tableless.bitDepth);
	CHECK_FALSE(tableless.channels);
}

TEST_CASE("readEmbeddedMetadata BMP: palette bit counts; 16 24 and 32-bit RGB; alpha from a version 4 header's mask; bit fields", "[exif]")
{
	using Model = Channels::Model;
	// The file header, then the DIB header: its size, the width, the height, the planes, the bit count, the compression.
	// The masks are in the header from version 4 (108 bytes), else after it.
	const auto bmp = [](uint32_t headerSize, uint16_t bitCount, uint32_t compression, std::initializer_list<uint32_t> masks = {}) {
		QByteArray header = bytesOf(headerSize, ByteOrder::Little) + bytesOf<int32_t>(1, ByteOrder::Little) + bytesOf<int32_t>(1, ByteOrder::Little)
			+ bytesOf<uint16_t>(1, ByteOrder::Little) + bytesOf(bitCount, ByteOrder::Little) + bytesOf(compression, ByteOrder::Little);
		header = header.leftJustified(headerSize, '\0');
		QByteArray maskBytes;
		for (const uint32_t mask : masks)
			maskBytes += bytesOf(mask, ByteOrder::Little);
		if (headerSize >= 108)
			header.replace(40, maskBytes.size(), maskBytes);
		else
			header += maskBytes;
		return QByteArray{ "BM" } + QByteArray(12, '\0') + header;
	};
	const auto read = [](const QByteArray& file) { return readEmbeddedMetadata(file); };

	CHECK(read(bmp(40, 8, 0)).bitDepth == BitDepth{ .bits = 8, .unit = BitDepth::Unit::PaletteIndex });
	CHECK(read(bmp(40, 8, 0)).channels == Channels{ .count = 1, .model = Model::Palette });
	CHECK(read(bmp(40, 4, 2)).bitDepth == BitDepth{ .bits = 4, .unit = BitDepth::Unit::PaletteIndex }); // RLE4
	// The core header: 16-bit width and height, the planes, then the bit count
	const QByteArray core = QByteArray{ "BM" } + QByteArray(12, '\0') + bytesOf<uint32_t>(12, ByteOrder::Little) + QByteArray(6, '\0')
		+ bytesOf<uint16_t>(1, ByteOrder::Little);
	CHECK(read(core).bitDepth == BitDepth{ .bits = 1, .unit = BitDepth::Unit::PaletteIndex });

	const EmbeddedMetadata rgb24 = read(bmp(40, 24, 0));
	CHECK(rgb24.bitDepth == BitDepth{ .bits = 8 });
	CHECK(rgb24.channels == Channels{ .count = 3, .model = Model::Rgb });
	CHECK(read(bmp(40, 16, 0)).bitDepth == BitDepth{ .bits = 5 });
	CHECK(read(bmp(40, 32, 0)).channels == Channels{ .count = 3, .model = Model::Rgb });
	CHECK(read(bmp(108, 32, 0, { 0xFF0000, 0xFF00, 0xFF, 0xFF000000 })).channels == Channels{ .count = 4, .model = Model::Rgb, .alpha = true });

	const EmbeddedMetadata rgb565 = read(bmp(40, 16, 3, { 0xF800, 0x07E0, 0x001F }));
	CHECK(rgb565.channels == Channels{ .count = 3, .model = Model::Rgb });
	CHECK_FALSE(rgb565.bitDepth);
	const EmbeddedMetadata argb = read(bmp(124, 32, 3, { 0xFF0000, 0xFF00, 0xFF, 0xFF000000 }));
	CHECK(argb.channels == Channels{ .count = 4, .model = Model::Rgb, .alpha = true });
	CHECK(argb.bitDepth == BitDepth{ .bits = 8 });

	// OS/2 version 2: the masks follow its 64-byte header
	CHECK(read(bmp(64, 24, 0)).channels == Channels{ .count = 3, .model = Model::Rgb });
	CHECK(read(bmp(64, 32, 3, { 0xFF0000, 0xFF00, 0xFF })).bitDepth == BitDepth{ .bits = 8 });
	CHECK_FALSE(read(bmp(56, 24, 0)).channels); // a header size Qt does not read
	CHECK_FALSE(read(bmp(40, 4, 1)).channels);  // RLE8 at 4 bits: Qt does not decode it
}

TEST_CASE("readEmbeddedMetadata: nothing from other files", "[exif]")
{
	CHECK(readEmbeddedMetadata("GIF89a").exif.entries.empty());
	CHECK(readEmbeddedMetadata({}).iccProfile.isEmpty());
}

TEST_CASE("exifTagName: each directory's table", "[exif]")
{
	CHECK(exifTagName(ExifDirectory::Ifd0, MakeTag) == "Make");
	CHECK(exifTagName(ExifDirectory::Exif, 0x829A) == "ExposureTime");
	CHECK(exifTagName(ExifDirectory::Ifd0, 0xC612) == "DNGVersion");
	CHECK(exifTagName(ExifDirectory::Ifd1, 0x0201) == "JPEGInterchangeFormat");
	CHECK(exifTagName(ExifDirectory::Gps, 0x0001) == "GPSLatitudeRef");
	CHECK(exifTagName(ExifDirectory::Interoperability, 0x0001) == "InteroperabilityIndex");
	CHECK(exifTagName(ExifDirectory::Ifd0, 0x0001).empty());
	CHECK(exifTagName(ExifDirectory::Exif, 0xFFFF).empty());
}

TEST_CASE("exifEntryValue: numbers in the entry's byte order; as many as the value holds", "[exif]")
{
	using Integers = std::vector<int64_t>;
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const bool littleEndian = order == ByteOrder::Little;
		const auto value = [&](uint16_t type, uint32_t count, const QByteArray& bytes) {
			return exifEntryValue(exifEntry(ExifDirectory::Exif, 0x1234, type, count, bytes), littleEndian);
		};
		CHECK(value(ShortType, 2, bytesOf<uint16_t>(3, order) + bytesOf<uint16_t>(65535, order)) == ExifValue{ Integers{ 3, 65535 } });
		CHECK(value(LongType, 1, bytesOf<uint32_t>(4000000000, order)) == ExifValue{ Integers{ 4000000000 } });
		CHECK(value(9, 1, bytesOf<int32_t>(-5, order)) == ExifValue{ Integers{ -5 } }); // SLONG
		CHECK(value(ByteType, 4, QByteArray{ "\x02\x03\x00\xFF", 4 }) == ExifValue{ Integers{ 2, 3, 0, 255 } });
		CHECK(value(RationalType, 1, rational(1, 250, order)) == ExifValue{ std::vector<ExifRational>{ { 1, 250 } } });
		CHECK(value(SRationalType, 1, bytesOf<int32_t>(-2, order) + bytesOf<int32_t>(3, order)) == ExifValue{ std::vector<ExifRational>{ { -2, 3 } } });
		CHECK(value(FloatType, 1, bytesOf(std::bit_cast<uint32_t>(1.5f), order)) == ExifValue{ std::vector<double>{ 1.5 } });
		CHECK(value(DoubleType, 1, bytesOf(std::bit_cast<uint64_t>(-0.25), order)) == ExifValue{ std::vector<double>{ -0.25 } });
		// A count past the value
		CHECK(value(ShortType, 3, bytesOf<uint16_t>(7, order)) == ExifValue{ Integers{ 7 } });
	}
}

TEST_CASE("exifEntryValue: text", "[exif]")
{
	const auto value = [](ExifDirectory directory, uint16_t tag, uint16_t type, const QByteArray& bytes, bool littleEndian = true) {
		return exifEntryValue(exifEntry(directory, tag, type, static_cast<uint32_t>(bytes.size()), bytes), littleEndian);
	};
	SECTION("ASCII: NUL-separated strings, trimmed, the empty ones left out")
	{
		CHECK(value(ExifDirectory::Ifd0, 0x8298, AsciiType, QByteArray{ "Photographer \0\0 Editor\0", 24 }) == ExifValue{ QString{ "Photographer; Editor" } });
		CHECK(value(ExifDirectory::Ifd0, 0x010E, AsciiType, QByteArray{ "    \0", 5 }) == ExifValue{ QString{} });
	}
	SECTION("ASCII: UTF-8 when valid, else Latin-1")
	{
		CHECK(value(ExifDirectory::Ifd0, 0x013B, AsciiType, ascii("Jos\xC3\xA9")) == ExifValue{ QString{ u"José" } });
		CHECK(value(ExifDirectory::Ifd0, 0x013B, AsciiType, ascii("Jos\xE9")) == ExifValue{ QString{ u"José" } });
	}
	SECTION("UNDEFINED: printable ASCII is text, anything else bytes")
	{
		CHECK(value(ExifDirectory::Exif, 0x9000, UndefinedType, "0232") == ExifValue{ QString{ "0232" } }); // ExifVersion
		CHECK(value(ExifDirectory::Exif, 0x927C, UndefinedType, QByteArray{ "AB\x01", 3 }) == ExifValue{ QByteArray{ "AB\x01", 3 } });
	}
	SECTION("UserComment and GPS text: by their character code")
	{
		CHECK(value(ExifDirectory::Exif, 0x9286, UndefinedType, QByteArray{ "ASCII\0\0\0Hello", 13 }) == ExifValue{ QString{ "Hello" } });
		CHECK(value(ExifDirectory::Exif, 0x9286, UndefinedType, QByteArray(8, '\0') + "Hi  ") == ExifValue{ QString{ "Hi" } });
		CHECK(value(ExifDirectory::Exif, 0x9286, UndefinedType, QByteArray{ "UNICODE\0\0H\0i", 12 }, false) == ExifValue{ QString{ "Hi" } });
		CHECK(value(ExifDirectory::Gps, 0x1B, UndefinedType, QByteArray{ "ASCII\0\0\0GPS", 11 }) == ExifValue{ QString{ "GPS" } });
		const QByteArray jis = QByteArray{ "JIS\0\0\0\0\0", 8 } + "\x1B$B";
		CHECK(value(ExifDirectory::Exif, 0x9286, UndefinedType, jis) == ExifValue{ jis });
	}
	SECTION("XP tags: UTF-16LE in any byte order")
	{
		CHECK(value(ExifDirectory::Ifd0, 0x9C9B, ByteType, QByteArray{ "T\0i\0t\0\0\0", 8 }, false) == ExifValue{ QString{ "Tit" } });
	}
}

TEST_CASE("takeCaptureMetadata: decodes its fields and leaves the other entries", "[exif]")
{
	for (const ByteOrder order : { ByteOrder::Little, ByteOrder::Big })
	{
		const QByteArray tiff = tiffWithIfds(order,
			{
				{ MakeTag, AsciiType, 6, ascii("Canon") },
				{ 0x0110, AsciiType, 13, ascii("Canon EOS R5") },
				{ OrientationTag, ShortType, 1, bytesOf<uint16_t>(6, order) },
				{ 0x8298, AsciiType, 4, ascii("Me!") }, // Copyright
			},
			{
				{ 0x829A, RationalType, 1, rational(1, 250, order) },                                // ExposureTime
				{ 0x829D, RationalType, 1, rational(28, 10, order) },                               // FNumber
				{ 0x8827, ShortType, 1, bytesOf<uint16_t>(400, order) },                            // PhotographicSensitivity
				{ 0x9204, SRationalType, 1, bytesOf<int32_t>(-2, order) + bytesOf<int32_t>(3, order) }, // ExposureBiasValue
				{ 0x920A, RationalType, 1, rational(50, 1, order) },                                // FocalLength
				{ 0xA405, ShortType, 1, bytesOf<uint16_t>(0, order) },                              // FocalLengthIn35mmFilm: unknown
				{ 0x9207, ShortType, 1, bytesOf<uint16_t>(5, order) },                              // MeteringMode
				{ 0x9209, ShortType, 1, bytesOf<uint16_t>(0x10, order) },                           // Flash
				{ 0xA434, AsciiType, 7, ascii("RF50mm") },                                          // LensModel
				{ 0xA432, RationalType, 4, rational(24, 1, order) + rational(70, 1, order) + rational(4, 1, order) + rational(0, 0, order) }, // LensSpecification
				{ 0x9003, AsciiType, 20, ascii("2024:05:06 07:08:09") },                            // DateTimeOriginal
				{ 0x9291, AsciiType, 3, ascii("05") },                                              // SubSecTimeOriginal
				{ 0x9011, AsciiType, 7, ascii("-03:30") },                                          // OffsetTimeOriginal
				{ MakerNoteTag, UndefinedType, 9, QByteArray{ "MakerNote", 9 } },
			},
			{
				{ 0x0000, ByteType, 4, QByteArray{ "\x02\x03\x00\x00", 4 } }, // GPSVersionID
				{ 0x0001, AsciiType, 2, ascii("S") },
				{ 0x0002, RationalType, 3, rational(33, 1, order) + rational(51, 1, order) + rational(3000, 100, order) },
				{ 0x0003, AsciiType, 2, ascii("E") },
				{ 0x0004, RationalType, 3, rational(151, 1, order) + rational(12, 1, order) + rational(0, 1, order) },
				{ 0x0005, ByteType, 1, QByteArray{ "\x01", 1 } }, // below sea level
				{ 0x0006, RationalType, 1, rational(50, 1, order) },
			});
		ExifTags tags = exifTagsFromTiff(tiff);
		const CaptureMetadata metadata = takeCaptureMetadata(tags);

		CHECK(metadata.make == "Canon");
		CHECK(metadata.model == "Canon EOS R5");
		CHECK(metadata.copyright == "Me!");
		CHECK(metadata.lens == "RF50mm");
		CHECK(metadata.lensSpecification == LensSpecification{ 24.0, 70.0, 4.0, std::nullopt }); // 0/0: unknown
		CHECK(metadata.orientation == 6);
		CHECK(metadata.exposureTime == ExifRational{ 1, 250 });
		CHECK(metadata.fNumber == Approx(2.8));
		CHECK(metadata.iso == 400u);
		CHECK(metadata.exposureBias == ExifRational{ -2, 3 });
		CHECK(metadata.focalLength == Approx(50.0));
		CHECK_FALSE(metadata.focalLength35mm);
		CHECK(metadata.meteringMode == 5);
		CHECK(metadata.flash == 0x10);
		CHECK_FALSE(metadata.whiteBalance);
		CHECK(metadata.captureTime == CaptureTime{ QDate{ 2024, 5, 6 }, QTime{ 7, 8, 9, 50 }, -(3 * 3600 + 30 * 60) });
		REQUIRE(metadata.gps);
		CHECK(metadata.gps->latitude == Approx(-(33 + 51 / 60.0 + 30 / 3600.0)));
		CHECK(metadata.gps->longitude == Approx(151.2));
		CHECK(metadata.gps->altitude == Approx(-50.0));

		REQUIRE(tags.entries.size() == 2);
		CHECK(findEntry(tags, ExifDirectory::Exif, MakerNoteTag));
		CHECK(findEntry(tags, ExifDirectory::Gps, 0x0000));
	}
}

TEST_CASE("takeCaptureMetadata: entries that fail to decode stay", "[exif]")
{
	constexpr ByteOrder order = ByteOrder::Little;
	const QByteArray tiff = tiffWithIfds(order, {},
		{
			{ 0x829A, RationalType, 1, rational(1, 0, order) },             // ExposureTime: no denominator
			{ 0x829D, ShortType, 1, bytesOf<uint16_t>(4, order) },          // FNumber: not a RATIONAL
			{ 0x9003, AsciiType, 20, ascii("0000:00:00 00:00:00") },        // DateTimeOriginal: unset
			{ 0x9011, AsciiType, 7, ascii("+01:00") },                      // OffsetTimeOriginal
		},
		{
			{ 0x0002, RationalType, 3, rational(33, 1, order) + rational(51, 1, order) + rational(0, 1, order) }, // a latitude without a longitude
		});
	ExifTags tags = exifTagsFromTiff(tiff);
	const ExifTags read = tags;
	const CaptureMetadata metadata = takeCaptureMetadata(tags);
	CHECK(metadata == CaptureMetadata{});
	CHECK(tags == read);
}

TEST_CASE("takeCaptureMetadata lens specification: DNG's LensInfo when LensSpecification is missing or invalid", "[exif]")
{
	constexpr ByteOrder order = ByteOrder::Little;
	const QByteArray lensInfo = rational(90, 1, order) + rational(90, 1, order) + rational(28, 10, order) + rational(28, 10, order);
	const QByteArray noFocalRange = rational(0, 1, order) + rational(70, 1, order) + rational(0, 0, order) + rational(0, 0, order);
	ExifTags tags = exifTagsFromTiff(tiffWithIfds(order, { { 0xC630, RationalType, 4, lensInfo } }, { { 0xA432, RationalType, 4, noFocalRange } }));
	const CaptureMetadata metadata = takeCaptureMetadata(tags);
	CHECK(metadata.lensSpecification == LensSpecification{ 90.0, 90.0, 2.8, 2.8 });
	REQUIRE(tags.entries.size() == 1);
	CHECK(findEntry(tags, ExifDirectory::Exif, 0xA432));
}

TEST_CASE("The names of EXIF codes", "[exif]")
{
	CHECK(meteringModeName(5) == "Pattern");
	CHECK(meteringModeName(7).empty());
	CHECK(exposureProgramName(3) == "Aperture priority");
	CHECK(whiteBalanceName(1) == "Manual");
	CHECK(colorSpaceName(0xFFFF) == "Uncalibrated");
	CHECK(orientationName(6) == "Rotate 90° clockwise");
	CHECK(orientationName(0).empty());

	CHECK(flashDescription(0x00) == "Did not fire");
	CHECK(flashDescription(0x10) == "Did not fire, suppressed");
	CHECK(flashDescription(0x19) == "Fired, auto mode");
	CHECK(flashDescription(0x5F) == "Fired, auto mode, return light detected, red-eye reduction");
	CHECK(flashDescription(0x20) == "No flash function");
}

