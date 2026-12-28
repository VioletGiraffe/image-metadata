#include "EmbeddedMetadata.h"
#include "ExifValues.h"
#include "Jpeg.h"
#include "PngStructure.h"
#include "TiffPreviews.h"
#include "TiffStructure.h"
#include "Xmp.h"

DISABLE_COMPILER_WARNINGS
#include <QtEndian>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <bit>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <variant>
#include <vector>

namespace ImageMetadata {

namespace {

constexpr QByteArrayView ExifHeader{ "Exif\0\0", 6 };
constexpr uint16_t BitsPerSampleTag = 0x0102, PhotometricInterpretationTag = 0x0106, OrientationTag = 0x0112, SamplesPerPixelTag = 0x0115, InkSetTag = 0x014C,
	ExtraSamplesTag = 0x0152, SampleFormatTag = 0x0153, InterColorProfileTag = 0x8773, XmpTag = 0x02BC;

// A PNG's eXIf or a WebP's EXIF chunk: a TIFF structure, after APP1's header when the writer added one
ExifTags exifTagsFromChunk(QByteArrayView chunk)
{
	return chunk.startsWith(ExifHeader) ? exifTagsFromApp1(chunk) : exifTagsFromTiff(chunk);
}

// Absent for JpegColorSpace::Other
std::optional<Channels> jpegChannels(const JpegTraits& traits)
{
	const int count = static_cast<int>(traits.components.size());
	switch (traits.colorSpace)
	{
	case JpegColorSpace::Gray:
		return Channels{ .count = count, .model = Channels::Model::Gray };
	case JpegColorSpace::YCbCr:
		return Channels{ .count = count, .model = Channels::Model::YCbCr };
	case JpegColorSpace::Rgb:
		return Channels{ .count = count, .model = Channels::Model::Rgb };
	case JpegColorSpace::Cmyk:
		return Channels{ .count = count, .model = Channels::Model::Cmyk };
	case JpegColorSpace::Ycck:
		return Channels{ .count = count, .model = Channels::Model::Ycck };
	case JpegColorSpace::Other:
		break;
	}
	return std::nullopt;
}

EmbeddedMetadata readJpeg(QByteArrayView jpeg)
{
	// The profile is split across APP2 segments, each holding the header, its 1-based sequence number, the segment count, then its part
	constexpr QByteArrayView IccHeader{ "ICC_PROFILE\0", 12 };
	EmbeddedMetadata metadata;
	std::map<int, QByteArrayView> iccParts;
	int iccPartCount = 0;
	forEachJpegSegment(jpeg, [&](uchar marker, QByteArrayView payload) {
		if (marker == 0xE1 && metadata.xmp.isEmpty() && payload.startsWith(JpegXmpHeader)) // APP1
			metadata.xmp = payload.sliced(JpegXmpHeader.size()).toByteArray();
		else if (marker == 0xE1 && metadata.exif.entries.empty())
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

	metadata.jpegTraits = readJpegTraits(jpeg);
	if (const std::optional<JpegTraits>& traits = metadata.jpegTraits)
	{
		if (traits->precision > 0)
			metadata.bitDepth = BitDepth{ .bits = traits->precision };
		metadata.channels = jpegChannels(*traits);
	}
	return metadata;
}

bool isWebP(QByteArrayView file)
{
	return file.size() >= 12 && file.startsWith("RIFF") && file.sliced(8, 4) == "WEBP";
}

// IFD0's integers for tag: absent without the entry, empty when the entry holds no integers
std::optional<std::vector<int64_t>> ifd0Integers(const ExifTags& tags, uint16_t tag)
{
	const auto entry = std::ranges::find_if(tags.entries, [tag](const ExifEntry& candidate) {
		return candidate.directory == ExifDirectory::Ifd0 && candidate.tag == tag;
	});
	if (entry == tags.entries.end())
		return std::nullopt;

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
	const std::vector<int64_t> bits = ifd0Integers(tags, BitsPerSampleTag).value_or(std::vector<int64_t>{ 1 });
	const std::vector<int64_t> formats = ifd0Integers(tags, SampleFormatTag).value_or(std::vector<int64_t>{ 1 });
	if (!equalValues(bits) || !equalValues(formats) || bits.front() < 1 || bits.front() > 64)
		return std::nullopt;

	const int bitCount = static_cast<int>(bits.front());
	if (const std::optional<std::vector<int64_t>> photometric = ifd0Integers(tags, PhotometricInterpretationTag); photometric && photometric->size() == 1
		&& photometric->front() == 3) // palette
	{
		return BitDepth{ .bits = bitCount, .unit = BitDepth::Unit::PaletteIndex };
	}

	const int64_t format = formats.front();
	const bool formatKnown = format >= 1 && format <= 3; // 4 is "undefined"
	return BitDepth{ .bits = bitCount, .format = formatKnown ? std::optional{ static_cast<SampleFormat>(format) } : std::nullopt };
}

// Absent without PhotometricInterpretation, for one Channels does not name, or where the color samples do not match it
std::optional<Channels> tiffChannels(const ExifTags& tags)
{
	const std::vector<int64_t> samples = ifd0Integers(tags, SamplesPerPixelTag).value_or(std::vector<int64_t>{ 1 }); // TIFF's default
	const std::optional<std::vector<int64_t>> photometric = ifd0Integers(tags, PhotometricInterpretationTag);
	const std::vector<int64_t> extraSamples = ifd0Integers(tags, ExtraSamplesTag).value_or(std::vector<int64_t>{});
	if (samples.size() != 1 || !photometric || photometric->size() != 1)
		return std::nullopt;

	const int64_t count = samples.front(), colorCount = count - std::ssize(extraSamples);
	// The color samples Model needs: Lab may be lightness only
	const auto model = [&]() -> std::optional<Channels::Model> {
		switch (photometric->front())
		{
		case 0: // WhiteIsZero
		case 1: // BlackIsZero
			return colorCount == 1 ? std::optional{ Channels::Model::Gray } : std::nullopt;
		case 2:
			return colorCount == 3 ? std::optional{ Channels::Model::Rgb } : std::nullopt;
		case 3:
			return colorCount == 1 ? std::optional{ Channels::Model::Palette } : std::nullopt;
		case 5: // separated: CMYK unless InkSet names other inks
			return colorCount == 4 && ifd0Integers(tags, InkSetTag).value_or(std::vector<int64_t>{ 1 }) == std::vector<int64_t>{ 1 }
				? std::optional{ Channels::Model::Cmyk } : std::nullopt;
		case 6:
			return colorCount == 3 ? std::optional{ Channels::Model::YCbCr } : std::nullopt;
		case 8:  // CIELab
		case 9:  // ICCLab
		case 10: // ITULab
			return colorCount == 1 || colorCount == 3 ? std::optional{ Channels::Model::Lab } : std::nullopt;
		default:
			return std::nullopt;
		}
	}();
	if (!model)
		return std::nullopt;

	// ExtraSamples 1 and 2: associated and unassociated alpha
	const bool alpha = !extraSamples.empty() && (extraSamples.front() == 1 || extraSamples.front() == 2);
	return Channels{ .count = static_cast<int>(count), .model = *model, .alpha = alpha };
}

EmbeddedMetadata readTiff(QByteArrayView tiff)
{
	const std::optional<TiffFullSizeImage> behindPreview = findTiffImageBehindPreview(rangeReaderOf(tiff));
	EmbeddedMetadata metadata{ .exif = behindPreview ? exifTagsFromTiff(tiff, behindPreview->ifdOffset) : exifTagsFromTiff(tiff) };
	const auto ifd0Value = [](const ExifTags& tags, uint16_t tag) {
		const auto entry = std::ranges::find_if(tags.entries, [tag](const ExifEntry& e) { return e.directory == ExifDirectory::Ifd0 && e.tag == tag; });
		return entry != tags.entries.end() ? entry->value : QByteArray{};
	};
	metadata.iccProfile = ifd0Value(metadata.exif, InterColorProfileTag);
	metadata.xmp = ifd0Value(metadata.exif, XmpTag);
	if (metadata.xmp.isEmpty() && behindPreview)
		metadata.xmp = ifd0Value(exifTagsFromTiff(tiff), XmpTag);

	metadata.bitDepth = tiffBitDepth(metadata.exif);
	metadata.channels = tiffChannels(metadata.exif);
	metadata.pageCount = tiffPageCount(tiff);
	// IFD1, and the tags bitDepth and channels hold
	const bool hasBitDepth = metadata.bitDepth.has_value(), hasChannels = metadata.channels.has_value();
	std::erase_if(metadata.exif.entries, [&](const ExifEntry& entry) {
		if (entry.directory == ExifDirectory::Ifd1)
			return true;
		if (entry.directory != ExifDirectory::Ifd0)
			return false;
		return (hasBitDepth && (entry.tag == BitsPerSampleTag || entry.tag == SampleFormatTag))
			|| (hasChannels && (entry.tag == SamplesPerPixelTag || entry.tag == PhotometricInterpretationTag || entry.tag == ExtraSamplesTag));
	});
	return metadata;
}

QByteArray inflated(QByteArrayView zlibStream)
{
	// qUncompress takes the uncompressed size first, big-endian, as a hint only
	QByteArray compressed(4, '\0');
	compressed.append(zlibStream);
	return qUncompress(compressed);
}

// An iCCP or a zTXt chunk's: a keyword, NUL, the compression method, then the data compressed with zlib
QByteArray inflatedAfterKeyword(QByteArrayView chunk)
{
	const qsizetype keywordEnd = chunk.indexOf('\0');
	if (keywordEnd < 1 || keywordEnd + 2 > chunk.size() || chunk[keywordEnd + 1] != 0) // 0: zlib
		return {};
	return inflated(chunk.sliced(keywordEnd + 2));
}

// The XMP packet a text chunk holds, empty for another text. The specification requires an iTXt; Qt's writer also makes the other two.
QByteArray xmpFromPngText(QByteArrayView type, QByteArrayView chunk)
{
	const qsizetype keywordEnd = PngXmpKeyword.size();
	if (chunk.size() <= keywordEnd || !chunk.startsWith(PngXmpKeyword) || chunk[keywordEnd] != '\0')
		return {};
	if (type == "tEXt")
		return chunk.sliced(keywordEnd + 1).toByteArray();
	if (type == "zTXt")
		return inflatedAfterKeyword(chunk);

	// iTXt: the compression flag and method, then the language tag and the translated keyword, each ended by NUL
	const qsizetype languageEnd = chunk.indexOf('\0', keywordEnd + 3);
	const qsizetype textStart = languageEnd >= 0 ? chunk.indexOf('\0', languageEnd + 1) + 1 : 0;
	if (textStart == 0)
		return {};
	const QByteArrayView text = chunk.sliced(textStart);
	return chunk[keywordEnd + 1] != 0 ? inflated(text) : text.toByteArray();
}

// IHDR's color type; absent for a value the specification does not define
std::optional<Channels> pngChannels(uchar colorType)
{
	switch (colorType)
	{
	case 0:
		return Channels{ .count = 1, .model = Channels::Model::Gray };
	case 2:
		return Channels{ .count = 3, .model = Channels::Model::Rgb };
	case 3:
		return Channels{ .count = 1, .model = Channels::Model::Palette };
	case 4:
		return Channels{ .count = 2, .model = Channels::Model::Gray, .alpha = true };
	case 6:
		return Channels{ .count = 4, .model = Channels::Model::Rgb, .alpha = true };
	default:
		return std::nullopt;
	}
}

EmbeddedMetadata readPng(QByteArrayView png)
{
	EmbeddedMetadata metadata;
	bool hasTransparencyChunk = false;
	forEachPngChunk(png, [&](QByteArrayView type, QByteArrayView data) {
		if (type == "IHDR" && data.size() >= 13) // the width, the height, the bit depth, then the color type
		{
			const uchar bits = static_cast<uchar>(data[8]), colorType = static_cast<uchar>(data[9]);
			metadata.channels = pngChannels(colorType);
			const bool palette = metadata.channels && metadata.channels->model == Channels::Model::Palette;
			if (bits != 0)
				metadata.bitDepth = BitDepth{ .bits = bits, .unit = palette ? BitDepth::Unit::PaletteIndex : BitDepth::Unit::Channel };
		}
		else if (type == "tRNS")
			hasTransparencyChunk = true;
		else if (type == "eXIf")
			metadata.exif = exifTagsFromChunk(data);
		else if (type == "iCCP")
			metadata.iccProfile = inflatedAfterKeyword(data);
		else if ((type == "iTXt" || type == "zTXt" || type == "tEXt") && metadata.xmp.isEmpty())
			metadata.xmp = xmpFromPngText(type, data);
	});

	// The specification allows tRNS only for color types without alpha
	if (metadata.channels && hasTransparencyChunk && !metadata.channels->alpha)
		metadata.channels->transparency = true;
	return metadata;
}

// Each chunk is its type, its data's little-endian size, then the data, padded to an even size
template <typename Visitor>
void forEachRiffChunk(QByteArrayView chunks, const Visitor& visit)
{
	for (qsizetype pos = 0; pos + 8 <= chunks.size();)
	{
		const qsizetype size = qFromLittleEndian<uint32_t>(chunks.data() + pos + 4);
		if (size > chunks.size() - pos - 8)
			break;

		visit(chunks.sliced(pos, 4), chunks.sliced(pos + 8, size));
		pos += 8 + size + size % 2;
	}
}

EmbeddedMetadata readWebP(QByteArrayView webp)
{
	EmbeddedMetadata metadata{ .bitDepth = BitDepth{ .bits = 8 } }; // both of WebP's codecs, lossy and lossless, are 8-bit only
	// The first image's codec: lossy VP8 codes YCbCr, lossless VP8L codes RGB
	std::optional<bool> lossless;
	bool alpha = false;
	const auto addImageChunk = [&](QByteArrayView type, QByteArrayView data) {
		if (type == "VP8 " && !lossless)
			lossless = false;
		else if (type == "VP8L" && !lossless)
		{
			lossless = true;
			// The signature byte 0x2F, then 14 bits each of the width and the height, less one, then the alpha flag
			if (data.size() >= 5 && static_cast<uchar>(data[0]) == 0x2F && ((qFromLittleEndian<uint32_t>(data.data() + 1) >> 28) & 1) != 0)
				alpha = true;
		}
		else if (type == "ALPH") // a lossy image's alpha
			alpha = true;
	};

	forEachRiffChunk(webp.sliced(12), [&](QByteArrayView type, QByteArrayView data) {
		if (type == "EXIF")
			metadata.exif = exifTagsFromChunk(data);
		else if (type == "ICCP")
			metadata.iccProfile = data.toByteArray();
		else if (type == "XMP ")
			metadata.xmp = data.toByteArray();
		else if (type == "VP8X" && !data.empty() && (static_cast<uchar>(data[0]) & 0x10) != 0) // the alpha flag
			alpha = true;
		else if (type == "ANMF" && !lossless && data.size() > 16) // an animation frame: its position, size, duration and flags, then its image chunks
			forEachRiffChunk(data.sliced(16), addImageChunk);
		else
			addImageChunk(type, data);
	});

	if (lossless)
		metadata.channels = Channels{ .count = alpha ? 4 : 3, .model = *lossless ? Channels::Model::Rgb : Channels::Model::YCbCr, .alpha = alpha };
	return metadata;
}

// The logical screen descriptor (its packed flags at offset 10), the global color table, then blocks up to the trailer
EmbeddedMetadata readGif(QByteArrayView gif)
{
	// A color table's packed flags: present in bit 7, 2^(n + 1) entries for n in bits 0 to 2
	const auto tableBits = [](char packed) {
		const auto flags = static_cast<uchar>(packed);
		return (flags & 0x80) != 0 ? std::optional<int>{ (flags & 7) + 1 } : std::nullopt;
	};

	EmbeddedMetadata metadata;
	if (gif.size() < 13)
		return metadata;

	std::optional<int> paletteBits = tableBits(gif[10]);
	bool transparency = false;
	// Up to the first image: a Graphic Control Extension before it states its transparency; its local table stands in for a missing global one
	for (qsizetype pos = 13 + (paletteBits ? 3 << *paletteBits : 0); pos < gif.size();)
	{
		const auto block = static_cast<uchar>(gif[pos]);
		if (block == 0x2C) // an image descriptor: the position, the size, then the packed flags
		{
			if (!paletteBits && pos + 10 <= gif.size())
				paletteBits = tableBits(gif[pos + 9]);
			break;
		}
		if (block != 0x21 || pos + 2 > gif.size()) // anything but an extension: the trailer, or data that does not parse
			break;

		// An extension: its label, then sub-blocks, each its size and its data, up to a zero size
		const auto label = static_cast<uchar>(gif[pos + 1]);
		pos += 2;
		for (bool first = true; pos < gif.size() && gif[pos] != 0; first = false)
		{
			const qsizetype size = static_cast<uchar>(gif[pos]);
			if (label == 0xF9 && first && size >= 4 && pos + 1 + size <= gif.size()) // Graphic Control Extension: packed flags, bit 0 transparency
				transparency = (static_cast<uchar>(gif[pos + 1]) & 1) != 0;
			pos += 1 + size;
		}
		++pos; // the zero size
	}

	if (paletteBits)
	{
		metadata.bitDepth = BitDepth{ .bits = *paletteBits, .unit = BitDepth::Unit::PaletteIndex };
		metadata.channels = Channels{ .count = 1, .model = Channels::Model::Palette, .transparency = transparency };
	}
	return metadata;
}

// The 14-byte file header, then the DIB header, its size first. Follows Qt's BMP reader:
// - only the header sizes it reads: 12, 40, 64, 108 and 124, and the bit count and compression pairs it decodes;
// - alpha only where it reads alpha.
EmbeddedMetadata readBmp(QByteArrayView bmp)
{
	EmbeddedMetadata metadata;
	if (bmp.size() < 18)
		return metadata;

	const uint32_t headerSize = qFromLittleEndian<uint32_t>(bmp.data() + 14);
	const bool core = headerSize == 12; // 16-bit width and height, the planes, then the bit count
	if (!core && headerSize != 40 && headerSize != 64 && headerSize != 108 && headerSize != 124)
		return metadata;
	if (bmp.size() < (core ? 26 : 34))
		return metadata;

	const int bitCount = qFromLittleEndian<uint16_t>(bmp.data() + (core ? 24 : 28));
	constexpr uint32_t Uncompressed = 0, Rle8 = 1, Rle4 = 2, BitFields = 3;
	const uint32_t compression = core ? Uncompressed : qFromLittleEndian<uint32_t>(bmp.data() + 30);
	if ((bitCount == 1 || bitCount == 4 || bitCount == 8)
		&& (compression == Uncompressed || (bitCount == 4 && compression == Rle4) || (bitCount == 8 && compression == Rle8)))
	{
		metadata.bitDepth = BitDepth{ .bits = bitCount, .unit = BitDepth::Unit::PaletteIndex };
		metadata.channels = Channels{ .count = 1, .model = Channels::Model::Palette };
		return metadata;
	}

	// The red, green, blue and alpha masks: in the header from version 4 (108 bytes), else the first three right after the header
	const bool masksInHeader = headerSize >= 108;
	const qsizetype masksOffset = masksInHeader ? 54 : 14 + headerSize;
	const auto mask = [&](qsizetype index) { return qFromLittleEndian<uint32_t>(bmp.data() + masksOffset + 4 * index); };
	if (compression == Uncompressed && (bitCount == 16 || bitCount == 24 || bitCount == 32))
	{
		// 16 bits: 5 per color, the top bit unused. 32 bits: the top byte is alpha only where a version 4 header's mask says so.
		const bool alpha = bitCount == 32 && masksInHeader && bmp.size() >= 70 && mask(3) == 0xFF000000;
		metadata.bitDepth = BitDepth{ .bits = bitCount == 16 ? 5 : 8 };
		metadata.channels = Channels{ .count = alpha ? 4 : 3, .model = Channels::Model::Rgb, .alpha = alpha };
	}
	else if (compression == BitFields && (bitCount == 16 || bitCount == 32) && bmp.size() >= masksOffset + (masksInHeader ? 16 : 12))
	{
		std::vector<int> maskBits{ std::popcount(mask(0)), std::popcount(mask(1)), std::popcount(mask(2)) };
		if (masksInHeader && mask(3) != 0)
			maskBits.push_back(std::popcount(mask(3)));
		metadata.channels = Channels{ .count = static_cast<int>(maskBits.size()), .model = Channels::Model::Rgb, .alpha = maskBits.size() == 4 };
		if (std::ranges::adjacent_find(maskBits, std::ranges::not_equal_to{}) == maskBits.end() && maskBits.front() > 0)
			metadata.bitDepth = BitDepth{ .bits = maskBits.front() };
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
	if (isWebP(file))
		return readWebP(file);
	if (file.startsWith("GIF87a") || file.startsWith("GIF89a"))
		return readGif(file);
	if (file.startsWith("BM"))
		return readBmp(file);
	return {};
}

std::optional<QImageIOHandler::Transformations> pngOrWebPOrientation(QByteArrayView file)
{
	QByteArrayView exif;
	const auto takeExif = [&exif](QByteArrayView type, QByteArrayView data) {
		if (type == "eXIf" || type == "EXIF") // a PNG's chunk or a WebP's
			exif = data;
	};
	if (file.startsWith(PngSignature))
		forEachPngChunk(file, takeExif);
	else if (isWebP(file))
		forEachRiffChunk(file.sliced(12), takeExif);
	else
		return std::nullopt;

	const std::vector<int64_t> orientation = ifd0Integers(exifTagsFromChunk(exif), OrientationTag).value_or(std::vector<int64_t>{});
	return transformationsForExifOrientation(orientation.size() == 1 ? static_cast<uint16_t>(orientation.front()) : uint16_t{ 1 });
}

int pngFrameCount(QByteArrayView png)
{
	if (!png.startsWith(PngSignature))
		return 0;

	uint32_t frames = 1;
	forEachPngChunk(png, [&frames](QByteArrayView type, QByteArrayView data) {
		if (type == "acTL" && data.size() >= 8) // the number of frames, then of plays
			frames = qFromBigEndian<uint32_t>(data.data());
	});
	return static_cast<int>(std::min<uint32_t>(frames, std::numeric_limits<int>::max()));
}

} // namespace ImageMetadata
