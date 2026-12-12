#include "Jpeg.h"
#include "Exif.h"

#include <algorithm>
#include <array>

namespace ImageMetadata {

namespace {

// SOF0 to SOF15, except DHT, JPG and DAC
bool isFrameHeader(uchar marker) noexcept
{
	return marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
}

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
	int restartInterval = 0; // DRI may precede the frame header
	const JpegWalk walk = forEachJpegSegment(jpeg, [&](uchar marker, QByteArrayView payload) {
		if (isFrameHeader(marker) && !traits)
		{
			traits = frameTraits(marker, payload);
			return traits.has_value();
		}
		if (marker == 0xDD && payload.size() >= 2) // DRI
			restartInterval = qFromBigEndian<uint16_t>(payload.data());
		return true;
	});
	if (walk.end != JpegWalkEnd::Scan || !traits)
		return std::nullopt;

	traits->restartInterval = restartInterval;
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
		else if (isFrameHeader(marker))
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

} // namespace ImageMetadata
