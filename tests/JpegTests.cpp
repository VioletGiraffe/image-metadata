#include "Jpeg.h"
#include "MetadataTestData.h"

#include "3rdparty/catch2/catch.hpp"

#include <QByteArray>
#include <QFile>
#include <QLatin1String>
#include <QSize>
#include <QString>

#include <cstdint>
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

// One of data/samples.qrc's files
[[nodiscard]] QByteArray sampleFile(const char* name)
{
	QFile file{ QStringLiteral(":/image-metadata/") + QLatin1String{ name } };
	REQUIRE(file.open(QIODevice::ReadOnly));
	return file.readAll();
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
	};
	const Expected expected[]{
		{ "baseline-444.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma444, false, false, 0 },
		{ "baseline-422.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma422, false, false, 0 },
		{ "baseline-420.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma420, false, false, 0 },
		{ "baseline-440.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma440, false, false, 0 },
		{ "baseline-411.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma411, false, false, 0 },
		{ "gray.jpg", { 16, 16 }, 1, JpegChromaSubsampling::Gray, false, false, 0 },
		{ "cmyk.jpg", { 16, 16 }, 4, JpegChromaSubsampling::Chroma420, false, false, 0 },
		{ "progressive-420.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma420, true, false, 0 },
		{ "arithmetic-420.jpg", { 16, 16 }, 3, JpegChromaSubsampling::Chroma420, false, true, 0 },
		{ "restart-420.jpg", { 32, 16 }, 3, JpegChromaSubsampling::Chroma420, false, false, 1 },
	};
	for (const Expected& sample : expected)
	{
		CAPTURE(sample.name);
		const std::optional<JpegTraits> traits = readJpegTraits(sampleFile(sample.name));
		REQUIRE(traits);
		CHECK(traits->storedSize == sample.size);
		CHECK(traits->precision == 8);
		CHECK(traits->components.size() == sample.componentCount);
		CHECK(traits->chromaSubsampling() == sample.subsampling);
		CHECK(traits->progressive == sample.progressive);
		CHECK(traits->arithmetic == sample.arithmetic);
		CHECK_FALSE(traits->lossless);
		CHECK(traits->restartInterval == sample.restartInterval);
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
		bool progressive, lossless, arithmetic;
	};
	const Expected expected[]{
		{ 0xC0, false, false, false },
		{ 0xC1, false, false, false },
		{ 0xC2, true, false, false },
		{ 0xC3, false, true, false },
		{ 0xC9, false, false, true },
		{ 0xCA, true, false, true },
		{ 0xCB, false, true, true },
	};
	for (const auto& [marker, progressive, lossless, arithmetic] : expected)
	{
		const int markerCode = marker;
		CAPTURE(markerCode);
		const JpegTraits traits = traitsOf(frameSegment(marker, FrameSize, Yuv420));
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
