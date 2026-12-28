#include "Jpeg.h"
#include "Exif.h"
#include "assert/advanced_assert.h"

#include <algorithm>
#include <array>

namespace ImageMetadata {

namespace {

// SOF0 to SOF15, except DHT, JPG and DAC
bool isFrameHeader(uchar marker) noexcept
{
	return marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
}

// Precedes a hierarchical JPEG's first frame header, laid out as one, with the whole image's size
constexpr uchar DhpMarker = 0xDE;

// The segments before the first scan that libjpeg-turbo reads the color space from, with its minimum lengths
struct ColorSpaceMarkers
{
	bool jfif = false;
	std::optional<uint8_t> adobeTransform;

	void add(uchar marker, QByteArrayView payload) noexcept
	{
		if (marker == 0xE0 && payload.size() >= 14 && payload.startsWith(QByteArrayView{ "JFIF\0", 5 })) // APP0
			jfif = true;
		else if (marker == 0xEE && payload.size() >= 12 && payload.startsWith("Adobe")) // APP14: "Adobe", the version, two flag words, the transform
			adobeTransform = static_cast<uchar>(payload[11]);
	}

	[[nodiscard]] JpegColorSpace colorSpace(const JpegTraits& traits) const noexcept
	{
		const std::vector<JpegComponent>& components = traits.components;
		switch (components.size())
		{
		case 1:
			return JpegColorSpace::Gray;
		case 3:
			if (jfif)
				return JpegColorSpace::YCbCr;
			if (adobeTransform)
				return *adobeTransform == 0 ? JpegColorSpace::Rgb : JpegColorSpace::YCbCr;
			if (traits.lossless || (components[0].id == 'R' && components[1].id == 'G' && components[2].id == 'B'))
				return JpegColorSpace::Rgb;
			return JpegColorSpace::YCbCr;
		case 4:
			return adobeTransform && *adobeTransform != 0 ? JpegColorSpace::Ycck : JpegColorSpace::Cmyk;
		default:
			return JpegColorSpace::Other;
		}
	}
};

// A frame header is the precision, the height, the width, the component count, then per component its id, sampling factors and
// quantization table. Requires 5 bytes.
QSize storedFrameSize(QByteArrayView frame) noexcept
{
	return QSize{ qFromBigEndian<uint16_t>(frame.data() + 3), qFromBigEndian<uint16_t>(frame.data() + 1) };
}

std::optional<JpegTraits> frameTraits(uchar marker, QByteArrayView frame)
{
	if (frame.size() < 6)
		return std::nullopt;
	const int componentCount = static_cast<uchar>(frame[5]);
	if (componentCount == 0 || frame.size() < 6 + 3 * componentCount)
		return std::nullopt;

	// SOFn: n's low two bits are 2 for a progressive frame, 3 for a lossless one; n from 8 up codes arithmetically
	const int n = marker - 0xC0;
	JpegTraits traits{
		.storedSize = storedFrameSize(frame),
		.precision = static_cast<uchar>(frame[0]),
		.baseline = n == 0,
		.progressive = (n & 3) == 2,
		.lossless = (n & 3) == 3,
		.arithmetic = n >= 8,
	};
	for (qsizetype offset = 6; offset < 6 + 3 * componentCount; offset += 3)
	{
		const auto sampling = static_cast<uchar>(frame[offset + 1]);
		const JpegComponent component{ static_cast<uchar>(frame[offset]), static_cast<uint8_t>(sampling >> 4), static_cast<uint8_t>(sampling & 0xF) };
		if (component.horizontalSampling < 1 || component.horizontalSampling > 4 || component.verticalSampling < 1 || component.verticalSampling > 4)
			return std::nullopt;
		traits.components.push_back(component);
	}
	return traits;
}

// The JPEG standard's example tables (Annex K.3), as a DHT segment holds each: the code counts by length 1 to 16, then the symbols.
// Copied from libjpeg-turbo's std_huff_tables.
constexpr uint8_t StandardDcLuminance[]{
	0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
	0x08, 0x09, 0x0A, 0x0B,
};

constexpr uint8_t StandardDcChrominance[]{
	0x00, 0x03, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
	0x08, 0x09, 0x0A, 0x0B,
};

constexpr uint8_t StandardAcLuminance[]{
	0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05, 0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7D, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12,
	0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0,
	0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39,
	0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
	0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98,
	0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5,
	0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA,
	0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA,
};

constexpr uint8_t StandardAcChrominance[]{
	0x00, 0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21,
	0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0,
	0x15, 0x62, 0x72, 0xD1, 0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38,
	0x39, 0x3A, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
	0x69, 0x6A, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96,
	0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3,
	0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9,
	0xEA, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA,
};

// Accumulates the kinds of the tables that DHT segments define
struct HuffmanTablesSeen
{
	bool any = false, optimized = false, custom = false, malformed = false;

	void add(QByteArrayView dht) noexcept;
	[[nodiscard]] JpegHuffmanTables kind() const noexcept;
};

void HuffmanTablesSeen::add(QByteArrayView dht) noexcept
{
	// Each table: its class (0 DC, 1 AC) and id in one byte, then its counts and symbols
	constexpr qsizetype countsSize = 16;
	for (qsizetype pos = 0; pos < dht.size();)
	{
		const int tableClass = static_cast<uchar>(dht[pos]) >> 4;
		if (tableClass > 1 || dht.size() - pos - 1 < countsSize)
		{
			malformed = true;
			return;
		}

		qsizetype symbolCount = 0;
		for (qsizetype i = pos + 1; i <= pos + countsSize; ++i)
			symbolCount += static_cast<uchar>(dht[i]);
		if (dht.size() - pos - 1 - countsSize < symbolCount)
		{
			malformed = true;
			return;
		}

		const QByteArrayView luminance = tableClass == 0 ? QByteArrayView::fromArray(StandardDcLuminance) : QByteArrayView::fromArray(StandardAcLuminance);
		const QByteArrayView chrominance = tableClass == 0 ? QByteArrayView::fromArray(StandardDcChrominance) : QByteArrayView::fromArray(StandardAcChrominance);

		const QByteArrayView table = dht.sliced(pos + 1, countsSize + symbolCount);
		any = true;
		if (table != luminance && table != chrominance)
		{
			if (symbolCount < luminance.size() - countsSize)
				optimized = true;
			else
				custom = true;
		}

		pos += 1 + table.size();
	}
}

JpegHuffmanTables HuffmanTablesSeen::kind() const noexcept
{
	if (malformed)
		return JpegHuffmanTables::NotProbed;
	if (!any)
		return JpegHuffmanTables::None;
	return optimized ? JpegHuffmanTables::Optimized : custom ? JpegHuffmanTables::Custom : JpegHuffmanTables::Standard;
}

} // namespace

JpegChromaSubsampling JpegTraits::chromaSubsampling() const noexcept
{
	if (components.size() == 1)
		return JpegChromaSubsampling::Gray;

	const auto sameSampling = [](const JpegComponent& a, const JpegComponent& b) {
		return a.horizontalSampling == b.horizontalSampling && a.verticalSampling == b.verticalSampling;
	};
	if ((components.size() != 3 && components.size() != 4) || !sameSampling(components[1], components[2])
		|| (components.size() == 4 && !sameSampling(components[3], components[0])))
		return JpegChromaSubsampling::Other;

	const JpegComponent& luma = components[0];
	const JpegComponent& chroma = components[1];
	if (luma.horizontalSampling % chroma.horizontalSampling != 0 || luma.verticalSampling % chroma.verticalSampling != 0)
		return JpegChromaSubsampling::Other;

	struct Ratios
	{
		int horizontal, vertical;
		JpegChromaSubsampling subsampling;
	};
	static constexpr std::array<Ratios, 6> knownRatios{ {
		{ 1, 1, JpegChromaSubsampling::Chroma444 },
		{ 2, 1, JpegChromaSubsampling::Chroma422 },
		{ 2, 2, JpegChromaSubsampling::Chroma420 },
		{ 1, 2, JpegChromaSubsampling::Chroma440 },
		{ 4, 1, JpegChromaSubsampling::Chroma411 },
		{ 1, 4, JpegChromaSubsampling::Chroma441 },
	} };
	const int horizontal = luma.horizontalSampling / chroma.horizontalSampling, vertical = luma.verticalSampling / chroma.verticalSampling;
	const auto known = std::ranges::find_if(knownRatios, [&](const Ratios& ratios) { return ratios.horizontal == horizontal && ratios.vertical == vertical; });
	return known != knownRatios.end() ? known->subsampling : JpegChromaSubsampling::Other;
}

std::optional<JpegTraits> readJpegTraits(QByteArrayView jpeg)
{
	std::optional<JpegTraits> traits;
	uchar frameMarker = 0;
	// DHP, DRI, DHT and the color space markers may precede the frame header
	std::optional<QSize> hierarchicalSize;
	int restartInterval = 0;
	HuffmanTablesSeen huffmanTables;
	ColorSpaceMarkers colorSpaceMarkers;
	const JpegWalk walk = forEachJpegSegment(jpeg, [&](uchar marker, QByteArrayView payload) {
		if (isFrameHeader(marker) && !traits)
		{
			frameMarker = marker;
			traits = frameTraits(marker, payload);
			return traits.has_value();
		}
		if (marker == DhpMarker && !traits)
		{
			if (payload.size() < 5)
				return false;
			hierarchicalSize = storedFrameSize(payload);
		}
		else if (marker == 0xDD && payload.size() >= 2) // DRI
			restartInterval = qFromBigEndian<uint16_t>(payload.data());
		else if (marker == 0xC4) // DHT
			huffmanTables.add(payload);
		else
			colorSpaceMarkers.add(marker, payload);
		return true;
	});
	if (walk.end != JpegWalkEnd::Scan || !traits)
		return std::nullopt;

	traits->colorSpace = colorSpaceMarkers.colorSpace(*traits);
	if (hierarchicalSize)
	{
		traits->hierarchical = true;
		traits->storedSize = *hierarchicalSize;
	}
	traits->restartInterval = restartInterval;
	// Only the 8-bit SOF0 and SOF1 frames of non-hierarchical images are compared:
	// - the standard's tables and their symbol counts are for 8-bit samples: 12-bit ones code more symbols;
	// - progressive and hierarchical images define tables after the first scan;
	// - lossless and arithmetic-coded images have no tables of the standard's kind.
	if ((frameMarker == 0xC0 || frameMarker == 0xC1) && traits->precision == 8 && !traits->hierarchical)
		traits->huffmanTables = huffmanTables.kind();
	return traits;
}

JpegUprightSizeRead JpegUprightSizeReader::read(QByteArrayView data) noexcept
{
	QSize stored;
	const auto visit = [&](uchar marker, QByteArrayView payload) {
		if (marker == 0xE1 && !_orientation) // APP1
		{
			if (const std::optional<ExifMetadata> exif = readExifApp1(payload))
				_orientation = exif->orientation;
		}
		else if (isFrameHeader(marker) || marker == DhpMarker) // DHP, when present, comes first
		{
			if (payload.size() >= 5)
				stored = storedFrameSize(payload);
			return false;
		}
		return true;
	};
	const JpegWalk walk = forEachJpegSegment(data, visit, _position == 0 ? 2 : 0); // the first data starts with SOI
	if (walk.end == JpegWalkEnd::Truncated)
	{
		_position += walk.position;
		return { .requiredSize = walk.requiredSize };
	}
	return { .size = _orientation && _orientation->testFlag(QImageIOHandler::TransformationRotate90) ? stored.transposed() : stored };
}

QSize readJpegUprightSize(QByteArrayView jpeg) noexcept
{
	return JpegUprightSizeReader{}.read(jpeg).size;
}

QByteArray jpegWithApp1(QByteArrayView jpeg, QByteArrayView payload)
{
	assert_and_return_r(jpeg.startsWith("\xFF\xD8") && payload.size() <= MaxJpegSegmentPayloadSize, jpeg.toByteArray());

	// JFIF requires its APP0 right after SOI
	qsizetype insertAt = 2;
	if (jpeg.size() >= 6 && static_cast<uchar>(jpeg[2]) == 0xFF && static_cast<uchar>(jpeg[3]) == 0xE0)
	{
		if (const qsizetype app0End = 4 + qsizetype{ qFromBigEndian<uint16_t>(jpeg.data() + 4) }; app0End <= jpeg.size())
			insertAt = app0End;
	}

	QByteArray length(2, Qt::Uninitialized);
	qToBigEndian(static_cast<uint16_t>(payload.size() + 2), length.data()); // the length counts its own two bytes
	QByteArray result;
	result.reserve(jpeg.size() + 4 + payload.size());
	result += jpeg.first(insertAt);
	result += "\xFF\xE1";
	result += length;
	result += payload;
	result += jpeg.sliced(insertAt);
	return result;
}

} // namespace ImageMetadata
