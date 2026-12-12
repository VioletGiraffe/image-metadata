#include "EmbeddedMetadata.h"
#include "ExifValues.h"
#include "Jpeg.h"

DISABLE_COMPILER_WARNINGS
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iterator>
#include <map>
#include <ranges>
#include <variant>
#include <vector>

namespace ImageMetadata {

namespace {

constexpr QByteArrayView ExifHeader{ "Exif\0\0", 6 };
constexpr QByteArrayView PngSignature{ "\x89PNG\r\n\x1A\n", 8 };
constexpr uint16_t BitsPerSampleTag = 0x0102, PhotometricInterpretationTag = 0x0106, SampleFormatTag = 0x0153, InterColorProfileTag = 0x8773;

// A PNG's eXIf or a WebP's EXIF chunk: a TIFF structure, after APP1's header when the writer added one
ExifTags exifTagsFromChunk(QByteArrayView chunk)
{
	return chunk.startsWith(ExifHeader) ? exifTagsFromApp1(chunk) : exifTagsFromTiff(chunk);
}

EmbeddedMetadata readJpeg(QByteArrayView jpeg)
{
	// The profile is split across APP2 segments, each holding the header, its 1-based sequence number, the segment count, then its part
	constexpr QByteArrayView IccHeader{ "ICC_PROFILE\0", 12 };
	EmbeddedMetadata metadata;
	std::map<int, QByteArrayView> iccParts;
	int iccPartCount = 0;
	forEachJpegSegment(jpeg, [&](uchar marker, QByteArrayView payload) {
		if (marker == 0xE1 && metadata.exif.entries.empty()) // APP1
			metadata.exif = exifTagsFromApp1(payload);
		else if (marker == 0xE2 && payload.size() > IccHeader.size() + 2 && payload.startsWith(IccHeader))
		{
			iccPartCount = static_cast<uchar>(payload[IccHeader.size() + 1]);
			iccParts.try_emplace(static_cast<uchar>(payload[IccHeader.size()]), payload.sliced(IccHeader.size() + 2));
		}
		return true;
	});

	// A profile missing a part is left out
	if (iccPartCount > 0 && std::ssize(iccParts) == iccPartCount && iccParts.begin()->first == 1 && iccParts.rbegin()->first == iccPartCount)
	{
		for (const QByteArrayView part : iccParts | std::views::values)
			metadata.iccProfile.append(part);
	}

	if (const std::optional<JpegTraits> traits = readJpegTraits(jpeg); traits && traits->precision > 0)
		metadata.bitDepth = BitDepth{ .bits = traits->precision };
	return metadata;
}

// IFD0's integers for tag: { fallback } without the entry, empty when the entry holds no integers
std::vector<int64_t> ifd0Integers(const ExifTags& tags, uint16_t tag, int64_t fallback)
{
	const auto entry = std::ranges::find_if(tags.entries, [tag](const ExifEntry& candidate) {
		return candidate.directory == ExifDirectory::Ifd0 && candidate.tag == tag;
	});
	if (entry == tags.entries.end())
		return { fallback };

	ExifValue value = exifEntryValue(*entry, tags.littleEndian);
	std::vector<int64_t>* const integers = std::get_if<std::vector<int64_t>>(&value);
	return integers ? std::move(*integers) : std::vector<int64_t>{};
}

// Absent where BitsPerSample or SampleFormat lists unequal values
std::optional<BitDepth> tiffBitDepth(const ExifTags& tags)
{
	const auto equalValues = [](const std::vector<int64_t>& values) {
		return !values.empty() && std::ranges::adjacent_find(values, std::ranges::not_equal_to{}) == values.end();
	};
	// The fallbacks are TIFF's defaults
	const std::vector<int64_t> bits = ifd0Integers(tags, BitsPerSampleTag, 1), formats = ifd0Integers(tags, SampleFormatTag, 1);
	if (!equalValues(bits) || !equalValues(formats) || bits.front() < 1 || bits.front() > 64)
		return std::nullopt;

	const int bitCount = static_cast<int>(bits.front());
	if (const std::vector<int64_t> photometric = ifd0Integers(tags, PhotometricInterpretationTag, 0); !photometric.empty() && photometric.front() == 3) // palette
		return BitDepth{ .bits = bitCount, .unit = BitDepth::Unit::PaletteIndex };

	const int64_t format = formats.front();
	const bool formatKnown = format >= 1 && format <= 3; // 4 is "undefined"
	return BitDepth{ .bits = bitCount, .format = formatKnown ? std::optional{ static_cast<SampleFormat>(format) } : std::nullopt };
}

EmbeddedMetadata readTiff(QByteArrayView tiff)
{
	EmbeddedMetadata metadata{ .exif = exifTagsFromTiff(tiff) };
	const auto profile = std::ranges::find_if(metadata.exif.entries, [](const ExifEntry& entry) {
		return entry.directory == ExifDirectory::Ifd0 && entry.tag == InterColorProfileTag;
	});
	if (profile != metadata.exif.entries.end())
		metadata.iccProfile = profile->value;

	metadata.bitDepth = tiffBitDepth(metadata.exif);
	if (metadata.bitDepth)
	{
		std::erase_if(metadata.exif.entries, [](const ExifEntry& entry) {
			return entry.directory == ExifDirectory::Ifd0 && (entry.tag == BitsPerSampleTag || entry.tag == SampleFormatTag);
		});
	}
	return metadata;
}

// An iCCP chunk's: a keyword, NUL, the compression method, then the profile compressed with zlib
QByteArray iccProfileFromIccp(QByteArrayView chunk)
{
	const qsizetype keywordEnd = chunk.indexOf('\0');
	if (keywordEnd < 1 || keywordEnd + 2 > chunk.size() || chunk[keywordEnd + 1] != 0) // 0: zlib
		return {};

	// qUncompress takes the uncompressed size first, big-endian, as a hint only
	QByteArray compressed(4, '\0');
	compressed.append(chunk.sliced(keywordEnd + 2));
	return qUncompress(compressed);
}

EmbeddedMetadata readPng(QByteArrayView png)
{
	// After the signature, each chunk is its data's big-endian length, its type, the data, then a CRC
	EmbeddedMetadata metadata;
	for (qsizetype pos = PngSignature.size(); pos + 12 <= png.size();)
	{
		const qsizetype length = qFromBigEndian<uint32_t>(png.data() + pos);
		if (length > png.size() - pos - 12)
			break;

		const QByteArrayView type = png.sliced(pos + 4, 4), data = png.sliced(pos + 8, length);
		if (type == "IHDR" && length >= 13 && data[8] != 0) // the width, the height, the bit depth, then the color type
		{
			constexpr uchar PaletteColorType = 3;
			const bool palette = static_cast<uchar>(data[9]) == PaletteColorType;
			metadata.bitDepth = BitDepth{ .bits = static_cast<uchar>(data[8]), .unit = palette ? BitDepth::Unit::PaletteIndex : BitDepth::Unit::Channel };
		}
		else if (type == "eXIf")
			metadata.exif = exifTagsFromChunk(data);
		else if (type == "iCCP")
			metadata.iccProfile = iccProfileFromIccp(data);
		else if (type == "IEND")
			break;

		pos += 12 + length;
	}
	return metadata;
}

EmbeddedMetadata readWebP(QByteArrayView webp)
{
	// After the RIFF header, each chunk is its type, its data's little-endian size, then the data, padded to an even size
	EmbeddedMetadata metadata{ .bitDepth = BitDepth{ .bits = 8 } }; // both of WebP's codecs, lossy and lossless, are 8-bit only
	for (qsizetype pos = 12; pos + 8 <= webp.size();)
	{
		const qsizetype size = qFromLittleEndian<uint32_t>(webp.data() + pos + 4);
		if (size > webp.size() - pos - 8)
			break;

		const QByteArrayView type = webp.sliced(pos, 4), data = webp.sliced(pos + 8, size);
		if (type == "EXIF")
			metadata.exif = exifTagsFromChunk(data);
		else if (type == "ICCP")
			metadata.iccProfile = data.toByteArray();

		pos += 8 + size + size % 2;
	}
	return metadata;
}

} // namespace

EmbeddedMetadata readEmbeddedMetadata(QByteArrayView file)
{
	if (file.startsWith("\xFF\xD8")) // SOI
		return readJpeg(file);
	if (file.startsWith("II") || file.startsWith("MM"))
		return readTiff(file);
	if (file.startsWith(PngSignature))
		return readPng(file);
	if (file.size() >= 12 && file.startsWith("RIFF") && file.sliced(8, 4) == "WEBP")
		return readWebP(file);
	return {};
}

} // namespace ImageMetadata
