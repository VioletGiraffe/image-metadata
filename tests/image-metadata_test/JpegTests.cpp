#include "Jpeg.h"
#include "MetadataTestData.h"
#include "compiler/compiler_warnings_control.h"

DISABLE_COMPILER_WARNINGS
#include "3rdparty/catch2/catch.hpp"

#include <QByteArray>
#include <QSize>
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <utility>
#include <vector>

using namespace ImageMetadata;

namespace {

struct Sampling
{
	uint8_t horizontal, vertical;
};

const std::vector<Sampling> Yuv420{ { 2, 2 }, { 1, 1 }, { 1, 1 } };
const QSize FrameSize{ 640, 480 };

// SOFn for n = marker - 0xC0, the components numbered from 1
[[nodiscard]] QByteArray frameSegment(uint8_t marker, QSize size, const std::vector<Sampling>& components, uint8_t precision = 8)
{
	QByteArray payload(1, static_cast<char>(precision));
	payload += bytesOf(static_cast<uint16_t>(size.height()), ByteOrder::Big) + bytesOf(static_cast<uint16_t>(size.width()), ByteOrder::Big);
	payload += static_cast<char>(components.size());
	for (size_t i = 0; i < components.size(); ++i)
	{
		payload += static_cast<char>(i + 1);
		payload += static_cast<char>((components[i].horizontal << 4) | components[i].vertical);
		payload += '\0'; // quantization table
	}
	return segment(marker, payload);
}

[[nodiscard]] QByteArray restartSegment(uint16_t interval)
{
	return segment(0xDD, bytesOf(interval, ByteOrder::Big));
}

struct HuffmanTable
{
	uint8_t classAndId; // 0x0n DC, 0x1n AC
	std::vector<uint8_t> counts; // by code length 1 to 16
	std::vector<uint8_t> symbols;
};

[[nodiscard]] QByteArray huffmanSegment(const std::vector<HuffmanTable>& tables)
{
	QByteArray payload;
	for (const HuffmanTable& table : tables)
	{
		payload += static_cast<char>(table.classAndId);
		for (const uint8_t count : table.counts)
			payload += static_cast<char>(count);
		for (const uint8_t symbol : table.symbols)
			payload += static_cast<char>(symbol);
	}
	return segment(0xC4, payload);
}

// The standard's luminance DC table (Annex K.3.3.1)
const HuffmanTable StandardDcTable{ 0x00, { 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 }, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 } };
// Three of the twelve DC symbols
const HuffmanTable OptimizedDcTable{ 0x01, { 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, { 0, 1, 2 } };
// All twelve DC symbols, coded otherwise than the standard's tables
const HuffmanTable CustomDcTable{ 0x01, { 0, 2, 2, 2, 2, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 } };

[[nodiscard]] JpegTraits traitsOf(const QByteArray& segments)
{
	std::optional<JpegTraits> traits = readJpegTraits(jpegFile(segments));
	REQUIRE(traits);
	return std::move(*traits);
}

[[nodiscard]] JpegChromaSubsampling subsamplingOf(const std::vector<Sampling>& components)
{
	return traitsOf(frameSegment(0xC0, FrameSize, components)).chromaSubsampling();
}

} // namespace

TEST_CASE("readJpegTraits: sample files from other encoders", "[jpeg]")
{
	struct Expected
	{
		const char* name;
		QSize size;
		size_t componentCount;
		JpegChromaSubsampling subsampling;
		bool progressive, arithmetic;
		int restartInterval;
		JpegHuffmanTables huffmanTables; // ImageMagick optimizes them, Pillow does not by default
	};
	using enum JpegHuffmanTables;
	const Expected expected[]{
		{ "baseline-444.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma444, false, false, 0, Optimized },
		{ "baseline-422.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma422, false, false, 0, Optimized },
		{ "baseline-420.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma420, false, false, 0, Optimized },
		{ "baseline-440.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma440, false, false, 0, Optimized },
		{ "baseline-411.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma411, false, false, 0, Optimized },
		{ "gray.jpg", { 16, 16 }, 1, JpegChromaSubsampling::Gray, false, false, 0, Optimized },
		{ "cmyk.jpg", { 16, 16 }, 4, JpegChromaSubsampling::Chroma420, false, false, 0, Optimized },
		{ "progressive-420.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma420, true, false, 0, NotProbed },
		{ "arithmetic-420.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma420, false, true, 0, NotProbed },
		{ "restart-420.jpg", { 32, 16 }, 3, JpegChromaSubsampling::Chroma420, false, false, 1, Standard },
	};
	for (const Expected& sample : expected)
	{
		CAPTURE(sample.name);
		const std::optional<JpegTraits> traits = readJpegTraits(sampleFile(sample.name));
		REQUIRE(traits);
		CHECK(traits->storedSize == sample.size);
		CHECK(traits->precision == 8);
		CHECK(traits->components.size() == sample.componentCount);
		// libjpeg writes CMYK as YCCK, marked by Adobe transform 2
		const JpegColorSpace colorSpace = sample.componentCount == 1 ? JpegColorSpace::Gray : sample.componentCount == 3 ? JpegColorSpace::YCbCr : JpegColorSpace::Ycck;
		CHECK(traits->colorSpace == colorSpace);
		CHECK(traits->chromaSubsampling() == sample.subsampling);
		CHECK(traits->baseline == (!sample.progressive && !sample.arithmetic));
		CHECK(traits->progressive == sample.progressive);
		CHECK(traits->arithmetic == sample.arithmetic);
		CHECK_FALSE(traits->lossless);
		CHECK(traits->restartInterval == sample.restartInterval);
		CHECK(traits->huffmanTables == sample.huffmanTables);
	}
	CHECK(readJpegTraits(sampleFile("exif-orientation-6.jpg"))->huffmanTables == Standard);
}

TEST_CASE("readJpegTraits: the Huffman tables before the first scan compared with the standard's", "[jpeg]")
{
	using enum JpegHuffmanTables;
	const QByteArray baseline = frameSegment(0xC0, FrameSize, Yuv420);
	const auto tablesOf = [&](const QByteArray& segments) { return traitsOf(segments).huffmanTables; };

	CHECK(tablesOf(baseline) == None);
	CHECK(tablesOf(huffmanSegment({ StandardDcTable }) + baseline) == Standard);
	CHECK(tablesOf(baseline + huffmanSegment({ StandardDcTable })) == Standard);
	CHECK(tablesOf(baseline + huffmanSegment({ OptimizedDcTable })) == Optimized);
	CHECK(tablesOf(baseline + huffmanSegment({ CustomDcTable })) == Custom);
	CHECK(tablesOf(frameSegment(0xC1, FrameSize, Yuv420) + huffmanSegment({ OptimizedDcTable })) == Optimized);

	SECTION("several tables, in one segment or several: any optimized one decides, then any custom one")
	{
		CHECK(tablesOf(baseline + huffmanSegment({ StandardDcTable, CustomDcTable })) == Custom);
		CHECK(tablesOf(baseline + huffmanSegment({ CustomDcTable, OptimizedDcTable, StandardDcTable })) == Optimized);
		CHECK(tablesOf(baseline + huffmanSegment({ StandardDcTable }) + huffmanSegment({ OptimizedDcTable })) == Optimized);
	}

	SECTION("an AC table with fewer than the standard's 162 symbols is optimized")
	{
		const HuffmanTable ac{ 0x10, { 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }, { 0x00, 0x01 } };
		CHECK(tablesOf(baseline + huffmanSegment({ ac })) == Optimized);
	}

	SECTION("not probed for other frames, 12-bit ones, or tables that do not parse")
	{
		for (const uint8_t marker : std::initializer_list<uint8_t>{ 0xC2, 0xC3, 0xC5, 0xC9 })
		{
			const int markerCode = marker;
			CAPTURE(markerCode);
			CHECK(tablesOf(frameSegment(marker, FrameSize, Yuv420) + huffmanSegment({ StandardDcTable })) == NotProbed);
		}
		CHECK(tablesOf(frameSegment(0xC1, FrameSize, Yuv420, 12) + huffmanSegment({ CustomDcTable })) == NotProbed); // 12-bit

		CHECK(tablesOf(baseline + segment(0xC4, huffmanSegment({ StandardDcTable }).sliced(4).chopped(1))) == NotProbed); // a symbol short
		CHECK(tablesOf(baseline + segment(0xC4, QByteArray(10, '\0'))) == NotProbed);                                    // counts cut short
		CHECK(tablesOf(baseline + huffmanSegment({ { 0x20, StandardDcTable.counts, StandardDcTable.symbols } })) == NotProbed); // class 2
	}
}

TEST_CASE("readJpegUprightSize: sample files with and without EXIF orientation", "[jpeg]")
{
	CHECK(readJpegUprightSize(sampleFile("exif-orientation-6.jpg")) == QSize{ 16, 32 });
	CHECK(readJpegUprightSize(sampleFile("restart-420.jpg")) == QSize{ 32, 16 });
}

TEST_CASE("readJpegTraits: the frame header's size; precision; components", "[jpeg]")
{
	const QByteArray dht = segment(0xC4, QByteArray(20, '\x01')); // DHT, coded among the frame markers
	const JpegTraits traits = traitsOf(dht + frameSegment(0xC0, FrameSize, Yuv420) + dht);
	CHECK(traits.storedSize == FrameSize);
	CHECK(traits.precision == 8);
	CHECK(traits.components == std::vector<JpegComponent>{ { 1, 2, 2 }, { 2, 1, 1 }, { 3, 1, 1 } });
	CHECK(traits.chromaSubsampling() == JpegChromaSubsampling::Chroma420);
	CHECK(traits.baseline);
	CHECK_FALSE(traits.progressive);
	CHECK_FALSE(traits.lossless);
	CHECK_FALSE(traits.arithmetic);
	CHECK(traits.restartInterval == 0);

	CHECK(traitsOf(frameSegment(0xC1, FrameSize, { { 1, 1 } }, 12)).precision == 12);
}

TEST_CASE("readJpegTraits: the coding process from the frame marker", "[jpeg]")
{
	struct Expected
	{
		uint8_t marker;
		bool baseline, progressive, lossless, arithmetic;
	};
	const Expected expected[]{
		{ 0xC0, true, false, false, false },
		{ 0xC1, false, false, false, false },
		{ 0xC2, false, true, false, false },
		{ 0xC3, false, false, true, false },
		{ 0xC9, false, false, false, true },
		{ 0xCA, false, true, false, true },
		{ 0xCB, false, false, true, true },
	};
	for (const auto& [marker, baseline, progressive, lossless, arithmetic] : expected)
	{
		const int markerCode = marker;
		CAPTURE(markerCode);
		const JpegTraits traits = traitsOf(frameSegment(marker, FrameSize, Yuv420));
		CHECK(traits.baseline == baseline);
		CHECK(traits.progressive == progressive);
		CHECK(traits.lossless == lossless);
		CHECK(traits.arithmetic == arithmetic);
	}
}

TEST_CASE("readJpegTraits: the restart interval the last DRI before the first scan sets", "[jpeg]")
{
	const QByteArray frame = frameSegment(0xC0, FrameSize, Yuv420);
	CHECK(traitsOf(restartSegment(16) + frame).restartInterval == 16);
	CHECK(traitsOf(frame + restartSegment(4)).restartInterval == 4);
	CHECK(traitsOf(restartSegment(16) + frame + restartSegment(0)).restartInterval == 0);

	const std::optional<JpegTraits> afterScan = readJpegTraits(Soi + frame + Scan + restartSegment(8));
	REQUIRE(afterScan);
	CHECK(afterScan->restartInterval == 0);
}

TEST_CASE("JpegTraits::chromaSubsampling: the luma's sampling relative to the chroma's", "[jpeg]")
{
	CHECK(subsamplingOf({ { 1, 1 } }) == JpegChromaSubsampling::Gray);
	CHECK(subsamplingOf({ { 1, 1 }, { 1, 1 }, { 1, 1 } }) == JpegChromaSubsampling::Chroma444);
	CHECK(subsamplingOf({ { 2, 1 }, { 1, 1 }, { 1, 1 } }) == JpegChromaSubsampling::Chroma422);
	CHECK(subsamplingOf({ { 2, 2 }, { 1, 1 }, { 1, 1 } }) == JpegChromaSubsampling::Chroma420);
	CHECK(subsamplingOf({ { 1, 2 }, { 1, 1 }, { 1, 1 } }) == JpegChromaSubsampling::Chroma440);
	CHECK(subsamplingOf({ { 4, 1 }, { 1, 1 }, { 1, 1 } }) == JpegChromaSubsampling::Chroma411);
	CHECK(subsamplingOf({ { 1, 4 }, { 1, 1 }, { 1, 1 } }) == JpegChromaSubsampling::Chroma441);
	CHECK(subsamplingOf({ { 4, 2 }, { 2, 2 }, { 2, 2 } }) == JpegChromaSubsampling::Chroma422);
	CHECK(subsamplingOf({ { 2, 2 }, { 1, 1 }, { 1, 1 }, { 2, 2 } }) == JpegChromaSubsampling::Chroma420); // a fourth sampled as the first

	CHECK(subsamplingOf({ { 3, 1 }, { 1, 1 }, { 1, 1 } }) == JpegChromaSubsampling::Other);
	CHECK(subsamplingOf({ { 3, 2 }, { 2, 1 }, { 2, 1 } }) == JpegChromaSubsampling::Other);
	CHECK(subsamplingOf({ { 1, 1 }, { 2, 2 }, { 2, 2 } }) == JpegChromaSubsampling::Other);
	CHECK(subsamplingOf({ { 2, 2 }, { 1, 1 }, { 2, 1 } }) == JpegChromaSubsampling::Other);
	CHECK(subsamplingOf({ { 2, 2 }, { 1, 1 } }) == JpegChromaSubsampling::Other);
	CHECK(subsamplingOf({ { 2, 2 }, { 1, 1 }, { 1, 1 }, { 1, 1 } }) == JpegChromaSubsampling::Other);
}

TEST_CASE("readJpegTraits: empty without a valid frame header followed by the first scan", "[jpeg]")
{
	const QByteArray frame = frameSegment(0xC0, FrameSize, Yuv420);
	CHECK_FALSE(readJpegTraits({}));
	CHECK_FALSE(readJpegTraits(Soi));
	CHECK_FALSE(readJpegTraits(jpegFile({})));
	CHECK_FALSE(readJpegTraits(Soi + frame + QByteArray{ "\xFF\xD9" })); // EOI
	CHECK_FALSE(readJpegTraits(jpegFile(frameSegment(0xC0, FrameSize, { { 0, 1 } }))));
	CHECK_FALSE(readJpegTraits(jpegFile(frameSegment(0xC0, FrameSize, { { 5, 1 } }))));
	CHECK_FALSE(readJpegTraits(jpegFile(frameSegment(0xC0, FrameSize, {}))));
	CHECK_FALSE(readJpegTraits(jpegFile(segment(0xC0, frame.sliced(4).chopped(1))))); // the last component cut short

	SECTION("the file cut anywhere before the scan")
	{
		const QByteArray whole = jpegFile(frame);
		const qsizetype scanMarkerEnd = Soi.size() + frame.size() + 4;
		for (qsizetype cut = 0; cut < whole.size(); ++cut)
		{
			CAPTURE(cut);
			CHECK(readJpegTraits(whole.first(cut)).has_value() == (cut >= scanMarkerEnd));
		}
	}
}

TEST_CASE("readJpegTraits: TEM and RSTn before the first scan skipped as markers without a length", "[jpeg]")
{
	const QByteArray frame = frameSegment(0xC0, FrameSize, Yuv420);
	for (const char code : { '\x01', '\xD0', '\xD7' })
	{
		CAPTURE(int{ static_cast<uchar>(code) });
		const QByteArray marker = QByteArray{ "\xFF" } + code;
		const std::optional<JpegTraits> traits = readJpegTraits(jpegFile(marker + frame + marker));
		REQUIRE(traits);
		CHECK(traits->storedSize == FrameSize);
	}

	SECTION("the file cut anywhere before the scan")
	{
		const QByteArray rst0{ "\xFF\xD0" };
		const QByteArray whole = jpegFile(rst0 + frame);
		const qsizetype scanMarkerEnd = Soi.size() + rst0.size() + frame.size() + 4;
		for (qsizetype cut = 0; cut < whole.size(); ++cut)
		{
			CAPTURE(cut);
			CHECK(readJpegTraits(whole.first(cut)).has_value() == (cut >= scanMarkerEnd));
		}
	}
}

TEST_CASE("readJpegUprightSize: the frame's size turned by the first EXIF's orientation", "[jpeg]")
{
	const QByteArray frame = frameSegment(0xC0, FrameSize, Yuv420);
	const auto exifWith = [](uint16_t orientation) { return exifSegment(exifTiff(ByteOrder::Little, { { OrientationTag, orientation } })); };
	const QByteArray xmp = segment(0xE1, "http://ns.adobe.com/xap/1.0/");

	CHECK(readJpegUprightSize(jpegFile(frame)) == FrameSize);
	CHECK(readJpegUprightSize(jpegFile(exifWith(6) + frame)) == FrameSize.transposed());
	CHECK(readJpegUprightSize(jpegFile(exifWith(3) + frame)) == FrameSize);
	CHECK(readJpegUprightSize(jpegFile(xmp + exifWith(8) + frame)) == FrameSize.transposed());
	CHECK(readJpegUprightSize(jpegFile(exifWith(1) + exifWith(6) + frame)) == FrameSize);
	CHECK(readJpegUprightSize(jpegFile(frame + exifWith(6))) == FrameSize);
	CHECK(readJpegUprightSize(Soi + frame) == FrameSize);

	CHECK(readJpegUprightSize(jpegFile({})).isEmpty());
	CHECK(readJpegUprightSize(Soi + frame.first(8)).isEmpty());
}

TEST_CASE("readJpegTraits color space: JFIF and Adobe segments first; then the component IDs; lossless frames RGB", "[jpeg]")
{
	// A frame header with the given component IDs, each sampled 1x1
	const auto frame = [](uint8_t marker, QByteArrayView ids) {
		QByteArray payload{ "\x08\x00\x10\x00\x10", 5 };
		payload += static_cast<char>(ids.size());
		for (const char id : ids)
			payload += QByteArray{ 1, id } + QByteArray{ "\x11\x00", 2 };
		return segment(marker, payload);
	};
	const QByteArray jfif = segment(0xE0, QByteArray{ "JFIF\0\x01\x01\0\0\x01\0\x01\0\0", 14 });
	const auto adobe = [](char transform) { return segment(0xEE, QByteArray{ "Adobe\0\x64\0\0\0\0", 11 } + transform); };
	const auto colorSpaceOf = [](const QByteArray& segments) { return traitsOf(segments).colorSpace; };

	CHECK(colorSpaceOf(frame(0xC0, "\x01")) == JpegColorSpace::Gray);
	CHECK(colorSpaceOf(frame(0xC0, "\x01\x02\x03")) == JpegColorSpace::YCbCr);
	CHECK(colorSpaceOf(frame(0xC0, "RGB")) == JpegColorSpace::Rgb);
	CHECK(colorSpaceOf(frame(0xC3, "\x01\x02\x03")) == JpegColorSpace::Rgb);
	CHECK(colorSpaceOf(jfif + frame(0xC0, "RGB")) == JpegColorSpace::YCbCr);
	CHECK(colorSpaceOf(jfif + adobe(0) + frame(0xC0, "\x01\x02\x03")) == JpegColorSpace::YCbCr);
	CHECK(colorSpaceOf(adobe(0) + frame(0xC0, "\x01\x02\x03")) == JpegColorSpace::Rgb);
	CHECK(colorSpaceOf(adobe(1) + frame(0xC0, "RGB")) == JpegColorSpace::YCbCr);
	CHECK(colorSpaceOf(frame(0xC0, "\x01\x02\x03\x04")) == JpegColorSpace::Cmyk);
	CHECK(colorSpaceOf(adobe(0) + frame(0xC0, "\x01\x02\x03\x04")) == JpegColorSpace::Cmyk);
	CHECK(colorSpaceOf(adobe(2) + frame(0xC0, "\x01\x02\x03\x04")) == JpegColorSpace::Ycck);
	CHECK(colorSpaceOf(frame(0xC0, "\x01\x02")) == JpegColorSpace::Other);
}

TEST_CASE("Hierarchical JPEG: the size from DHP; the coding process of the first frame; Huffman tables not probed", "[jpeg]")
{
	const QSize wholeSize = FrameSize * 2;
	const QByteArray dhp = frameSegment(0xDE, wholeSize, Yuv420); // laid out as a frame header
	const QByteArray firstFrame = frameSegment(0xC1, FrameSize, Yuv420);

	const JpegTraits traits = traitsOf(dhp + huffmanSegment({ StandardDcTable }) + firstFrame);
	CHECK(traits.hierarchical);
	CHECK(traits.storedSize == wholeSize);
	CHECK_FALSE(traits.baseline);
	CHECK_FALSE(traits.progressive);
	CHECK_FALSE(traits.lossless);
	CHECK(traits.huffmanTables == JpegHuffmanTables::NotProbed);
	CHECK_FALSE(traitsOf(firstFrame).hierarchical);
	CHECK_FALSE(readJpegTraits(jpegFile(segment(0xDE, "abc") + firstFrame))); // DHP too short

	const QByteArray exif = exifSegment(exifTiff(ByteOrder::Little, { { OrientationTag, 6 } }));
	CHECK(readJpegUprightSize(jpegFile(dhp + firstFrame)) == wholeSize);
	CHECK(readJpegUprightSize(jpegFile(exif + dhp + firstFrame)) == wholeSize.transposed());
}

TEST_CASE("JpegUprightSizeReader: where to continue when the data ends before the frame header", "[jpeg]")
{
	const QByteArray exif = exifSegment(exifTiff(ByteOrder::Little, { { OrientationTag, 6 } }));
	const QByteArray app1 = segment(0xE1, QByteArray(1000, 'x'));
	const QByteArray frame = frameSegment(0xC0, FrameSize, Yuv420);
	const QByteArray whole = jpegFile(exif + app1 + frame);
	const qsizetype app1Start = Soi.size() + exif.size(), frameStart = app1Start + app1.size(), frameEnd = frameStart + frame.size();

	// Required: a marker and its length first, then the whole segment
	for (qsizetype cut = app1Start; cut < frameEnd; ++cut)
	{
		CAPTURE(cut);
		JpegUprightSizeReader reader;
		const JpegUprightSizeRead read = reader.read(QByteArrayView{ whole }.first(cut));
		CHECK(read.size.isEmpty());

		const qsizetype segmentStart = cut < frameStart ? app1Start : frameStart;
		CHECK(reader.position() == segmentStart);
		CHECK(read.requiredSize == (cut < segmentStart + 4 ? 4 : cut < frameStart ? app1.size() : frame.size()));

		// The orientation read before the cut applies
		CHECK(reader.read(QByteArrayView{ whole }.sliced(reader.position())).size == FrameSize.transposed());
	}
	CHECK(JpegUprightSizeReader{}.read(QByteArrayView{ whole }.first(frameEnd)).requiredSize == 0);

	SECTION("nothing required from data that cannot continue")
	{
		CHECK(JpegUprightSizeReader{}.read(Soi + QByteArray{ "\x12\x34\x56\x78" }).requiredSize == 0);   // no marker
		CHECK(JpegUprightSizeReader{}.read(Soi + QByteArray{ "\xFF\xE1\x00\x01", 4 }).requiredSize == 0); // a length below 2
		CHECK(JpegUprightSizeReader{}.read(jpegFile({})).requiredSize == 0);                               // the scan without a frame header
		CHECK(JpegUprightSizeReader{}.read(Soi + frameSegment(0xC0, QSize{ FrameSize.width(), 0 }, Yuv420)).requiredSize == 0); // the height a DNL sets
	}
}

TEST_CASE("JpegUprightSizeReader: a header of many small segments read window by window", "[jpeg]")
{
	// 100000 empty COM segments: a header of 400 KB
	const QByteArray comments = QByteArray{ "\xFF\xFE\x00\x02", 4 }.repeated(100000);
	const QByteArray whole = jpegFile(comments + frameSegment(0xC0, FrameSize, Yuv420));

	constexpr qsizetype window = 128 * 1024;
	JpegUprightSizeReader reader;
	JpegUprightSizeRead read;
	int reads = 0;
	do
	{
		REQUIRE(reads < 10);
		const qsizetype position = reader.position();
		read = reader.read(QByteArrayView{ whole }.sliced(position, std::min(window, whole.size() - position)));
		++reads;
	} while (read.requiredSize > 0);
	CHECK(read.size == FrameSize);
	CHECK(reads == 4);
}
