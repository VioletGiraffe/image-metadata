#include "Exif.h"
#include "Jpeg.h"
#include "TiffStructure.h"
#include "assert/advanced_assert.h"

DISABLE_COMPILER_WARNINGS
#include <QtEndian>
#include <QtGlobal>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace ImageMetadata {

namespace {

constexpr uint16_t MakeTag = 0x010F;
constexpr uint16_t OrientationTag = 0x0112;
constexpr uint16_t XResolutionTag = 0x011A;
constexpr uint16_t YResolutionTag = 0x011B;
constexpr uint16_t ResolutionUnitTag = 0x0128;
constexpr uint16_t ExifIfdTag = 0x8769;
constexpr uint16_t GpsIfdTag = 0x8825;
constexpr uint16_t MakerNoteTag = 0x927C;
constexpr uint16_t ColorSpaceTag = 0xA001;
constexpr uint16_t PixelXDimensionTag = 0xA002;
constexpr uint16_t PixelYDimensionTag = 0xA003;
constexpr uint16_t InteroperabilityIfdTag = 0xA005;
constexpr uint16_t InteroperabilityIndexTag = 0x0001;

constexpr uint16_t ShortType = 3;
constexpr uint16_t LongType = 4;
constexpr uint16_t RationalType = 5;
constexpr uint16_t SignedRationalType = 10;

constexpr QByteArrayView ExifHeader{ "Exif\0\0", 6 };
constexpr QByteArrayView PngSignature{ "\x89PNG\r\n\x1A\n", 8 };
constexpr qsizetype PngIhdrEnd = 8 + 4 + 4 + 13 + 4; // the signature, then IHDR's length, type, data and CRC: always the first chunk

// The sub-IFD a pointer entry of directory leads to; empty when tag is not one of directory's pointers
std::optional<ExifDirectory> pointedDirectory(ExifDirectory directory, uint16_t tag) noexcept
{
	if (directory == ExifDirectory::Ifd0 && tag == ExifIfdTag)
		return ExifDirectory::Exif;
	if (directory == ExifDirectory::Ifd0 && tag == GpsIfdTag)
		return ExifDirectory::Gps;
	if (directory == ExifDirectory::Exif && tag == InteroperabilityIfdTag)
		return ExifDirectory::Interoperability;
	return std::nullopt;
}

template <typename T>
void store(char* dest, T value, bool littleEndian) noexcept
{
	if (littleEndian)
		qToLittleEndian(value, dest);
	else
		qToBigEndian(value, dest);
}

template <typename T>
QByteArray encoded(T value, bool littleEndian)
{
	QByteArray bytes(sizeof(T), Qt::Uninitialized);
	store(bytes.data(), value, littleEndian);
	return bytes;
}

// An entry of a TIFF structure, its value lying within the data
struct LocatedEntry
{
	ExifDirectory directory;
	uint16_t tag;
	uint16_t type;
	uint32_t count;
	qsizetype valueOffset;
	qsizetype valueSize;
};

// The directories of a TIFF structure already read, by ExifDirectory
using ReadDirectories = std::bitset<static_cast<size_t>(ExifDirectory::Ifd1) + 1>;

// Calls visit for each entry of the IFD at ifd, and for the entries of an IFD it points to in the pointer's place. Pointers are not visited.
// Leaves out entries of an unknown type or with a value outside the data; an IFD cut short ends at its last whole entry.
// Does nothing when directory was read before. A damaged or malicious file can hold thousands of pointers to one directory, and following
// each of them would multiply the entries: a 64 KB file could cause billions of calls.
template <typename Visitor>
void visitIfd(const TiffView& tiff, ExifDirectory directory, qsizetype ifd, ReadDirectories& readDirectories, const Visitor& visit)
{
	const auto directoryIndex = static_cast<size_t>(directory);
	if (readDirectories.test(directoryIndex))
		return;
	readDirectories.set(directoryIndex);

	const qsizetype size = tiff.bytes.size();
	if (ifd < 8 || ifd + 2 > size)
		return;

	const int entryCount = tiff.read16(ifd);
	for (int i = 0; i < entryCount; ++i)
	{
		const qsizetype entry = ifd + 2 + qsizetype{ i } * 12;
		if (entry + 12 > size)
			return;

		const uint16_t tag = tiff.read16(entry), type = tiff.read16(entry + 2);
		const uint32_t count = tiff.read32(entry + 4);
		if (const std::optional<ExifDirectory> pointed = pointedDirectory(directory, tag))
		{
			visitIfd(tiff, *pointed, tiff.read32(entry + 8), readDirectories, visit);
			continue;
		}

		const uint64_t valueSize = uint64_t{ count } * static_cast<uint64_t>(typeSize(type));
		const qsizetype valueOffset = valueSize <= 4 ? entry + 8 : tiff.read32(entry + 8);
		if (typeSize(type) == 0 || valueOffset > size || valueSize > static_cast<uint64_t>(size - valueOffset))
			continue;

		visit(LocatedEntry{ directory, tag, type, count, valueOffset, static_cast<qsizetype>(valueSize) });
	}

	if (directory == ExifDirectory::Ifd0)
	{
		if (const std::optional<qsizetype> next = tiff.nextIfdField(ifd))
			visitIfd(tiff, ExifDirectory::Ifd1, tiff.read32(*next), readDirectories, visit);
	}
}

// ifd0: the offset of the IFD to read as IFD0
template <typename Visitor>
void forEachEntry(const TiffView& tiff, qsizetype ifd0, const Visitor& visit)
{
	ReadDirectories readDirectories;
	visitIfd(tiff, ExifDirectory::Ifd0, ifd0, readDirectories, visit);
}

template <typename Visitor>
void forEachEntry(const TiffView& tiff, const Visitor& visit)
{
	forEachEntry(tiff, tiff.read32(4), visit);
}

ExifTags tagsFromIfd0At(const TiffView& tiff, qsizetype ifd0)
{
	// Each value is copied. In a malicious file, every entry can hold the same, largest value.
	// Not the data's own size: a small file may share a value between a few entries.
	const qsizetype maxValuesSize = 2 * tiff.bytes.size();
	qsizetype valuesSize = 0;

	ExifTags tags{ .littleEndian = tiff.littleEndian };
	forEachEntry(tiff, ifd0, [&](const LocatedEntry& entry) {
		if (entry.valueSize > maxValuesSize - valuesSize)
			return;
		valuesSize += entry.valueSize;
		tags.entries.push_back({ entry.directory, entry.tag, entry.type, entry.count, tiff.bytes.sliced(entry.valueOffset, entry.valueSize).toByteArray() });
	});
	return tags;
}

// IFD0's tags about the picture, not about how the file stores it
bool isDescriptiveIfd0Tag(uint16_t tag) noexcept
{
	static constexpr std::array<uint16_t, 18> descriptiveTags{
		0x010E, // ImageDescription
		MakeTag,
		0x0110, // Model
		OrientationTag,
		XResolutionTag,
		YResolutionTag,
		ResolutionUnitTag,
		0x0131, // Software
		0x0132, // DateTime
		0x013B, // Artist
		0x4746, // Rating
		0x4749, // RatingPercent
		0x8298, // Copyright
		0x9C9B, // XPTitle
		0x9C9C, // XPComment
		0x9C9D, // XPAuthor
		0x9C9E, // XPKeywords
		0x9C9F, // XPSubject
	};
	return std::ranges::contains(descriptiveTags, tag);
}

// colorSpace: the Exif IFD's ColorSpace; interoperabilityIndexR03: the Interoperability IFD's index starts with "R03"
bool isAdobeRgbDeclaration(std::optional<uint16_t> colorSpace, bool interoperabilityIndexR03) noexcept
{
	return colorSpace == 2 || (colorSpace == 0xFFFF && interoperabilityIndexR03);
}

// resolutionUnit: ResolutionUnit's value. Empty for a unit that is no length, or a density outside int's range.
QSize dotsPerMeterFrom(double xResolution, double yResolution, uint16_t resolutionUnit) noexcept
{
	const double unitsPerMeter = resolutionUnit == 2 ? 100 / 2.54 : resolutionUnit == 3 ? 100 : 0; // inch, centimeter
	const double x = xResolution * unitsPerMeter, y = yResolution * unitsPerMeter;
	const auto isValid = [](double density) { return density >= 1 && density < std::numeric_limits<int>::max(); };
	return isValid(x) && isValid(y) ? QSize{ qRound(x), qRound(y) } : QSize{};
}

ExifMetadata metadataFromExifTiff(QByteArrayView bytes) noexcept
{
	const std::optional<TiffView> tiff = tiffView(bytes);
	if (!tiff)
		return {};

	ExifMetadata metadata;
	std::optional<uint16_t> colorSpace;
	bool interoperabilityIndexR03 = false;
	double xResolution = 0, yResolution = 0;
	uint16_t resolutionUnit = 2; // TIFF's default: inch
	const auto rationalAt = [&](qsizetype offset) {
		const uint32_t denominator = tiff->read32(offset + 4);
		return denominator != 0 ? static_cast<double>(tiff->read32(offset)) / denominator : 0;
	};
	forEachEntry(*tiff, [&](const LocatedEntry& entry) {
		const bool isShort = entry.type == ShortType && entry.count >= 1;
		const bool isIfd0Rational = entry.directory == ExifDirectory::Ifd0 && entry.type == RationalType && entry.count >= 1;
		if (entry.directory == ExifDirectory::Ifd0 && entry.tag == OrientationTag && isShort)
			metadata.orientation = transformationsForExifOrientation(tiff->read16(entry.valueOffset));
		else if (entry.directory == ExifDirectory::Ifd0 && entry.tag == ResolutionUnitTag && isShort)
			resolutionUnit = tiff->read16(entry.valueOffset);
		else if (isIfd0Rational && entry.tag == XResolutionTag)
			xResolution = rationalAt(entry.valueOffset);
		else if (isIfd0Rational && entry.tag == YResolutionTag)
			yResolution = rationalAt(entry.valueOffset);
		else if (entry.directory == ExifDirectory::Exif && entry.tag == ColorSpaceTag && isShort)
			colorSpace = tiff->read16(entry.valueOffset);
		else if (entry.directory == ExifDirectory::Interoperability && entry.tag == InteroperabilityIndexTag)
			interoperabilityIndexR03 = tiff->bytes.sliced(entry.valueOffset, entry.valueSize).startsWith("R03");
	});
	metadata.adobeRgb = isAdobeRgbDeclaration(colorSpace, interoperabilityIndexR03);
	metadata.dotsPerMeter = dotsPerMeterFrom(xResolution, yResolution, resolutionUnit);
	return metadata;
}

// A JPEG's EXIF edited as jpegExifTiffForOutput() describes
QByteArray patchedExifTiff(QByteArrayView exifTiff, QSize uprightOutputSize)
{
	const std::optional<TiffView> tiff = tiffView(exifTiff);
	if (!tiff)
		return {};

	QByteArray patched = exifTiff.toByteArray();
	char* const patchedTiff = patched.data();
	bool upright = true;
	forEachEntry(*tiff, [&](const LocatedEntry& entry) {
		if (entry.count != 1)
			return;

		if (entry.directory == ExifDirectory::Ifd0 && entry.tag == OrientationTag && entry.type == ShortType)
		{
			upright = tiff->read16(entry.valueOffset) == 1;
			store<uint16_t>(patchedTiff + entry.valueOffset, 1, tiff->littleEndian);
		}
		else if (entry.directory == ExifDirectory::Exif && (entry.tag == PixelXDimensionTag || entry.tag == PixelYDimensionTag))
		{
			const int dimension = entry.tag == PixelXDimensionTag ? uprightOutputSize.width() : uprightOutputSize.height();
			if (entry.type == LongType)
				store(patchedTiff + entry.valueOffset, static_cast<uint32_t>(dimension), tiff->littleEndian);
			else if (entry.type == ShortType && dimension <= 0xFFFF)
				store(patchedTiff + entry.valueOffset, static_cast<uint16_t>(dimension), tiff->littleEndian);
		}
	});

	// IFD1's thumbnail keeps the source's orientation
	if (!upright)
	{
		if (const std::optional<qsizetype> next = tiff->nextIfdField(tiff->read32(4)))
			store<uint32_t>(patchedTiff + *next, 0, tiff->littleEndian);
	}
	return patched;
}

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

// Reverses the byte order of each value; a RATIONAL is two LONGs
void reverseByteOrder(QByteArray& value, uint16_t type)
{
	const int unit = type == RationalType || type == SignedRationalType ? 4 : typeSize(type);
	assert_and_return_r(unit > 0, );
	for (qsizetype i = 0; i + unit <= value.size(); i += unit)
		std::reverse(value.begin() + i, value.begin() + i + unit);
}

} // namespace

ExifMetadata readJpegExif(QByteArrayView jpeg) noexcept
{
	const std::optional<QByteArrayView> payload = findExifApp1(jpeg);
	return payload ? readExifApp1(*payload).value_or(ExifMetadata{}) : ExifMetadata{};
}

std::optional<ExifMetadata> readExifApp1(QByteArrayView payload) noexcept
{
	if (!payload.startsWith(ExifHeader))
		return std::nullopt;
	return metadataFromExifTiff(payload.sliced(ExifHeader.size()));
}

std::optional<QByteArrayView> findExifApp1(QByteArrayView jpeg) noexcept
{
	std::optional<QByteArrayView> exifPayload;
	forEachJpegSegment(jpeg, [&](uchar marker, QByteArrayView payload) {
		if (marker == 0xE1 && payload.startsWith(ExifHeader)) // APP1
			exifPayload = payload;
		return !exifPayload;
	});
	return exifPayload;
}

ExifTags exifTagsFromApp1(QByteArrayView payload)
{
	return payload.startsWith(ExifHeader) ? exifTagsFromTiff(payload.sliced(ExifHeader.size())) : ExifTags{};
}

ExifTags exifTagsFromTiff(QByteArrayView bytes)
{
	const std::optional<TiffView> tiff = tiffView(bytes);
	return tiff ? tagsFromIfd0At(*tiff, tiff->read32(4)) : ExifTags{};
}

ExifTags exifTagsFromTiff(QByteArrayView bytes, uint32_t imageIfd)
{
	const std::optional<TiffView> tiff = tiffView(bytes);
	if (!tiff)
		return {};

	ExifTags tags = tagsFromIfd0At(*tiff, imageIfd);
	std::set<std::pair<ExifDirectory, uint16_t>> stated;
	for (const ExifEntry& entry : tags.entries)
		stated.emplace(entry.directory, entry.tag);
	for (ExifEntry& entry : tagsFromIfd0At(*tiff, tiff->read32(4)).entries)
	{
		const bool describesPicture = entry.directory == ExifDirectory::Ifd0 ? isDescriptiveIfd0Tag(entry.tag) : entry.directory != ExifDirectory::Ifd1;
		if (describesPicture && !stated.contains({ entry.directory, entry.tag }))
			tags.entries.push_back(std::move(entry));
	}
	return tags;
}

bool declaresAdobeRgb(const ExifTags& tags) noexcept
{
	std::optional<uint16_t> colorSpace;
	bool interoperabilityIndexR03 = false;
	for (const ExifEntry& entry : tags.entries)
	{
		if (entry.directory == ExifDirectory::Exif && entry.tag == ColorSpaceTag && entry.type == ShortType && entry.count >= 1)
			colorSpace = tags.littleEndian ? qFromLittleEndian<uint16_t>(entry.value.data()) : qFromBigEndian<uint16_t>(entry.value.data());
		else if (entry.directory == ExifDirectory::Interoperability && entry.tag == InteroperabilityIndexTag)
			interoperabilityIndexR03 = entry.value.startsWith("R03");
	}
	return isAdobeRgbDeclaration(colorSpace, interoperabilityIndexR03);
}

int tiffPageCount(QByteArrayView bytes)
{
	const std::optional<TiffView> tiff = tiffView(bytes);
	if (!tiff)
		return 0;

	constexpr uint16_t NewSubfileTypeTag = 0x00FE, SubfileTypeTag = 0x00FF;
	int pages = 0;
	std::set<qsizetype> visitedIfds; // a chain that loops back ends where it does
	for (qsizetype ifd = tiff->read32(4); ifd != 0 && visitedIfds.insert(ifd).second;)
	{
		const std::optional<qsizetype> nextField = tiff->nextIfdField(ifd);
		if (!nextField)
			break;

		bool reducedResolution = false;
		for (qsizetype entry = ifd + 2; entry < *nextField; entry += 12)
		{
			const uint16_t tag = tiff->read16(entry);
			if (tag != NewSubfileTypeTag && tag != SubfileTypeTag)
				continue;

			const uint32_t value = tiff->read16(entry + 2) == ShortType ? tiff->read16(entry + 8) : tiff->read32(entry + 8);
			// NewSubfileType: bit 0. The older SubfileType: the value 2.
			reducedResolution = tag == NewSubfileTypeTag ? (value & 1) != 0 : value == 2;
		}
		if (!reducedResolution)
			++pages;

		ifd = tiff->read32(*nextField);
	}
	return pages;
}

std::optional<qsizetype> ExifTagsAssembler::takenValueSize(ExifDirectory directory, uint16_t tag, uint16_t type, uint32_t count, int ifd0Index) const
{
	// The MakerNote is never read: a raw's may hold the image data, as a Phase One IIQ's does
	if (pointedDirectory(directory, tag) || typeSize(type) == 0 || (directory == ExifDirectory::Exif && tag == MakerNoteTag) || holds(directory, tag, ifd0Index))
		return std::nullopt;
	return qsizetype{ count } * typeSize(type);
}

void ExifTagsAssembler::add(ExifEntry entry, bool littleEndian, int ifd0Index)
{
	const std::optional<qsizetype> valueSize = takenValueSize(entry.directory, entry.tag, entry.type, entry.count, ifd0Index);
	if (!valueSize)
		return;
	assert_and_return_r(entry.value.size() == *valueSize, );

	if (!_byteOrderKnown)
	{
		_tags.littleEndian = littleEndian;
		_byteOrderKnown = true;
	}
	else if (littleEndian != _tags.littleEndian)
	{
		reverseByteOrder(entry.value, entry.type);
	}
	(entry.directory == ExifDirectory::Ifd0 ? _ifd0Candidates[ifd0Index] : _tags.entries).push_back(std::move(entry));
}

ExifTags ExifTagsAssembler::takeTags()
{
	// A Fujifilm raw's IFD0 comes from its embedded JPEG, after the raw data's IFD
	if (!_ifd0Candidates.empty())
	{
		auto ifd0 = std::ranges::find_if(_ifd0Candidates, [](const auto& ifd) { return std::ranges::contains(ifd.second, MakeTag, &ExifEntry::tag); });
		if (ifd0 == _ifd0Candidates.end())
			ifd0 = _ifd0Candidates.begin();

		std::vector<ExifEntry>& entries = _tags.entries;
		entries.insert(entries.begin(), std::make_move_iterator(ifd0->second.begin()), std::make_move_iterator(ifd0->second.end()));
	}

	ExifTags tags = std::move(_tags);
	*this = {};
	return tags;
}

bool ExifTagsAssembler::holds(ExifDirectory directory, uint16_t tag, int ifd0Index) const
{
	const auto sameTag = [&](const ExifEntry& entry) { return entry.directory == directory && entry.tag == tag; };
	if (directory != ExifDirectory::Ifd0)
		return std::ranges::any_of(_tags.entries, sameTag);

	const auto candidate = _ifd0Candidates.find(ifd0Index);
	return candidate != _ifd0Candidates.end() && std::ranges::any_of(candidate->second, sameTag);
}

void prepareExifTagsForOutput(ExifTags& tags, QSize uprightOutputSize)
{
	std::erase_if(tags.entries, [&](const ExifEntry& entry) {
		switch (entry.directory)
		{
		case ExifDirectory::Ifd0: return !isDescriptiveIfd0Tag(entry.tag);
		case ExifDirectory::Exif: return entry.tag == MakerNoteTag;
		case ExifDirectory::Ifd1: return true;
		default: return false;
		}
	});

	for (ExifEntry& entry : tags.entries)
	{
		if (entry.directory == ExifDirectory::Ifd0 && entry.tag == OrientationTag)
			entry = { ExifDirectory::Ifd0, OrientationTag, ShortType, 1, encoded<uint16_t>(1, tags.littleEndian) };
	}

	if (!std::ranges::any_of(tags.entries, [](const ExifEntry& entry) { return entry.directory == ExifDirectory::Exif; }))
		return;

	const auto setPixelDimension = [&](uint16_t tag, int dimension) {
		ExifEntry entry{ ExifDirectory::Exif, tag, LongType, 1, encoded(static_cast<uint32_t>(dimension), tags.littleEndian) };
		const auto existing = std::ranges::find_if(tags.entries, [&](const ExifEntry& e) { return e.directory == ExifDirectory::Exif && e.tag == tag; });
		if (existing != tags.entries.end())
			*existing = std::move(entry);
		else
			tags.entries.push_back(std::move(entry));
	};
	setPixelDimension(PixelXDimensionTag, uprightOutputSize.width());
	setPixelDimension(PixelYDimensionTag, uprightOutputSize.height());
}

QByteArray exifTiffFromTags(const ExifTags& tags)
{
	// Written in this order, each IFD followed by the values that do not fit its entries.
	// static: MSVC's optimized build crashes when a lambda captures this constexpr local by reference.
	static constexpr std::array writtenDirectories{ ExifDirectory::Ifd0, ExifDirectory::Exif, ExifDirectory::Gps, ExifDirectory::Interoperability };
	std::array<std::vector<ExifEntry>, writtenDirectories.size()> ifds;
	const auto indexOf = [&](ExifDirectory directory) {
		return static_cast<size_t>(std::ranges::find(writtenDirectories, directory) - writtenDirectories.begin());
	};

	for (const ExifEntry& entry : tags.entries)
	{
		if (entry.directory == ExifDirectory::Ifd1)
			continue;

		const bool consistent = typeSize(entry.type) != 0 && entry.value.size() == qsizetype{ entry.count } * typeSize(entry.type);
		assert_r(consistent);
		if (consistent)
			ifds[indexOf(entry.directory)].push_back(entry);
	}

	// Each pointer's value is set once the layout is known
	const auto addPointer = [&](ExifDirectory from, uint16_t tag) {
		ifds[indexOf(from)].push_back({ from, tag, LongType, 1, QByteArray(4, '\0') });
	};
	if (!ifds[indexOf(ExifDirectory::Interoperability)].empty())
		addPointer(ExifDirectory::Exif, InteroperabilityIfdTag);
	if (!ifds[indexOf(ExifDirectory::Exif)].empty())
		addPointer(ExifDirectory::Ifd0, ExifIfdTag);
	if (!ifds[indexOf(ExifDirectory::Gps)].empty())
		addPointer(ExifDirectory::Ifd0, GpsIfdTag);
	if (ifds[indexOf(ExifDirectory::Ifd0)].empty())
		return {};

	// TIFF requires ascending tags; an out-of-line value starts on a word boundary
	const auto outOfLineSize = [](const ExifEntry& entry) { return entry.value.size() > 4 ? (entry.value.size() + 1) & ~qsizetype{ 1 } : 0; };
	std::array<qsizetype, writtenDirectories.size()> ifdOffsets{};
	qsizetype tiffSize = 8;
	for (size_t i = 0; i < ifds.size(); ++i)
	{
		if (ifds[i].empty())
			continue;
		if (ifds[i].size() > std::numeric_limits<uint16_t>::max()) // an IFD's entry count is 16-bit
			return {};

		std::ranges::stable_sort(ifds[i], {}, &ExifEntry::tag);
		ifdOffsets[i] = tiffSize;
		tiffSize += 2 + 12 * std::ssize(ifds[i]) + 4;
		for (const ExifEntry& entry : ifds[i])
			tiffSize += outOfLineSize(entry);
	}
	if (int64_t{ tiffSize } > std::numeric_limits<uint32_t>::max()) // TIFF's offsets are 32-bit
		return {};

	const bool littleEndian = tags.littleEndian;
	for (std::vector<ExifEntry>& ifd : ifds)
	{
		for (ExifEntry& entry : ifd)
		{
			if (const std::optional<ExifDirectory> pointed = pointedDirectory(entry.directory, entry.tag))
				store(entry.value.data(), static_cast<uint32_t>(ifdOffsets[indexOf(*pointed)]), littleEndian);
		}
	}

	QByteArray tiff;
	tiff.reserve(tiffSize);
	tiff += littleEndian ? "II" : "MM";
	tiff += encoded<uint16_t>(42, littleEndian) + encoded<uint32_t>(8, littleEndian);
	for (size_t i = 0; i < ifds.size(); ++i)
	{
		if (ifds[i].empty())
			continue;

		assert_r(tiff.size() == ifdOffsets[i]);
		const qsizetype valuesOffset = ifdOffsets[i] + 2 + 12 * std::ssize(ifds[i]) + 4;
		QByteArray values;
		tiff += encoded(static_cast<uint16_t>(ifds[i].size()), littleEndian);
		for (const ExifEntry& entry : ifds[i])
		{
			tiff += encoded(entry.tag, littleEndian) + encoded(entry.type, littleEndian) + encoded(entry.count, littleEndian);
			if (entry.value.size() <= 4)
			{
				tiff += entry.value + QByteArray(4 - entry.value.size(), '\0');
				continue;
			}

			tiff += encoded(static_cast<uint32_t>(valuesOffset + values.size()), littleEndian);
			values += entry.value;
			if (values.size() % 2 != 0)
				values += '\0';
		}
		tiff += encoded<uint32_t>(0, littleEndian) + values; // no next IFD
	}
	return tiff;
}

QByteArray jpegExifTiffForOutput(QByteArrayView jpeg, QSize uprightOutputSize)
{
	const std::optional<QByteArrayView> payload = findExifApp1(jpeg);
	return payload ? patchedExifTiff(payload->sliced(ExifHeader.size()), uprightOutputSize) : QByteArray{};
}

QByteArray jpegWithExif(QByteArrayView jpeg, QByteArrayView exifTiff)
{
	assert_and_return_r(jpeg.startsWith("\xFF\xD8"), jpeg.toByteArray());
	if (exifTiff.empty() || exifTiff.size() > MaxJpegExifTiffSize)
		return jpeg.toByteArray();

	// JFIF requires its APP0 right after SOI
	qsizetype insertAt = 2;
	if (jpeg.size() >= 6 && static_cast<uchar>(jpeg[2]) == 0xFF && static_cast<uchar>(jpeg[3]) == 0xE0)
	{
		if (const qsizetype app0End = 4 + qsizetype{ qFromBigEndian<uint16_t>(jpeg.data() + 4) }; app0End <= jpeg.size())
			insertAt = app0End;
	}

	const qsizetype payloadSize = ExifHeader.size() + exifTiff.size();
	QByteArray result;
	result.reserve(jpeg.size() + 4 + payloadSize);
	result += jpeg.first(insertAt);
	result += "\xFF\xE1";
	result += encoded(static_cast<uint16_t>(payloadSize + 2), false); // the length counts its own two bytes
	result += ExifHeader;
	result += exifTiff;
	result += jpeg.sliced(insertAt);
	return result;
}

QByteArray pngWithExif(QByteArray png, QByteArrayView exifTiff)
{
	assert_and_return_r(png.startsWith(PngSignature) && png.size() >= PngIhdrEnd, png);
	if (exifTiff.empty() || exifTiff.size() > std::numeric_limits<int32_t>::max())
		return png;

	// The data's length, the type, the data, then the CRC of the type and the data
	QByteArray chunk;
	chunk.reserve(4 + 4 + exifTiff.size() + 4);
	chunk += encoded(static_cast<uint32_t>(exifTiff.size()), false);
	chunk += "eXIf";
	chunk += exifTiff;
	chunk += encoded(pngCrc(QByteArrayView{ chunk }.sliced(4)), false);
	png.insert(PngIhdrEnd, chunk);
	return png;
}

} // namespace ImageMetadata
