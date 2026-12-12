#include "MetadataRows.h"
#include "ExifTagNames.h"

DISABLE_COMPILER_WARNINGS
#include <QLocale>
#include <QObject>
#include <QStringList>
RESTORE_COMPILER_WARNINGS

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

namespace ImageMetadata {

namespace {

constexpr size_t MaxListedValues = 8;
constexpr qsizetype MaxHexBytes = 16;

double toDouble(ExifRational rational) noexcept
{
	return static_cast<double>(rational.numerator) / static_cast<double>(rational.denominator);
}

// At most decimals digits after the point, without trailing zeros
QString decimalText(double value, int decimals)
{
	QString text = QString::number(value, 'f', decimals);
	if (text.contains(u'.'))
	{
		while (text.endsWith(u'0'))
			text.chop(1);
		if (text.endsWith(u'.'))
			text.chop(1);
	}
	return text;
}

QString rationalText(ExifRational rational)
{
	return rational.denominator == 1 ? QString::number(rational.numerator) : QStringLiteral("%1/%2").arg(rational.numerator).arg(rational.denominator);
}

// first and second joined, or second alone when it starts with first: many models repeat their make
QString joinedNames(const QString& first, const QString& second)
{
	if (first.isEmpty() || second.startsWith(first, Qt::CaseInsensitive))
		return second;
	return second.isEmpty() ? first : first + u' ' + second;
}

QString captureTimeText(const CaptureTime& captureTime)
{
	QString text = QLocale{}.toString(captureTime.date, QLocale::ShortFormat) + u' '
		+ captureTime.time.toString(captureTime.time.msec() != 0 ? u"HH:mm:ss.zzz" : u"HH:mm:ss");
	if (captureTime.utcOffsetSeconds)
	{
		const int offset = std::abs(*captureTime.utcOffsetSeconds);
		text += QStringLiteral(" UTC%1%2:%3").arg(*captureTime.utcOffsetSeconds < 0 ? u'-' : u'+')
			.arg(offset / 3600, 2, 10, QChar('0')).arg(offset % 3600 / 60, 2, 10, QChar('0'));
	}
	return text;
}

QString coordinatesText(const GpsPosition& gps)
{
	return QObject::tr("%1° %2, %3° %4").arg(decimalText(std::abs(gps.latitude), 6), gps.latitude < 0 ? QObject::tr("S") : QObject::tr("N"),
		decimalText(std::abs(gps.longitude), 6), gps.longitude < 0 ? QObject::tr("W") : QObject::tr("E"));
}

QString focalLengthText(const CaptureMetadata& capture)
{
	if (capture.focalLength && capture.focalLength35mm)
		return QObject::tr("%1 mm (%2 mm in 35 mm format)").arg(decimalText(*capture.focalLength, 2)).arg(*capture.focalLength35mm);
	if (capture.focalLength)
		return QObject::tr("%1 mm").arg(decimalText(*capture.focalLength, 2));
	return QObject::tr("%1 mm in 35 mm format").arg(*capture.focalLength35mm);
}

std::vector<MetadataRow> cameraRows(const CaptureMetadata& capture)
{
	std::vector<MetadataRow> rows;
	const auto add = [&](QString key, QString value) {
		if (!value.isEmpty())
			rows.push_back({ std::move(key), std::move(value) });
	};
	add(QObject::tr("Camera"), joinedNames(capture.make, capture.model));
	const QString specification = capture.lensSpecification ? lensSpecificationText(*capture.lensSpecification) : QString{};
	// A lens without a name is described by its specification
	add(QObject::tr("Lens"), joinedNames(capture.lensMake, capture.lens.isEmpty() ? specification : capture.lens));
	if (!capture.lens.isEmpty())
		add(QObject::tr("Lens specification"), specification);
	add(QObject::tr("Camera serial number"), capture.bodySerial);
	add(QObject::tr("Lens serial number"), capture.lensSerial);
	return rows;
}

std::vector<MetadataRow> exposureRows(const CaptureMetadata& capture)
{
	std::vector<MetadataRow> rows;
	if (capture.exposureTime)
		rows.push_back({ QObject::tr("Shutter speed"), exposureTimeText(*capture.exposureTime) });
	if (capture.fNumber)
		rows.push_back({ QObject::tr("Aperture"), fNumberText(*capture.fNumber) });
	if (capture.iso)
		rows.push_back({ QObject::tr("ISO"), QString::number(*capture.iso) });
	if (capture.focalLength || capture.focalLength35mm)
		rows.push_back({ QObject::tr("Focal length"), focalLengthText(capture) });
	if (capture.exposureBias)
		rows.push_back({ QObject::tr("Exposure compensation"), exposureBiasText(*capture.exposureBias) });
	if (capture.exposureProgram)
		rows.push_back({ QObject::tr("Exposure program"), exifCodeText(*capture.exposureProgram, exposureProgramName) });
	if (capture.meteringMode)
		rows.push_back({ QObject::tr("Metering mode"), exifCodeText(*capture.meteringMode, meteringModeName) });
	if (capture.flash)
		rows.push_back({ QObject::tr("Flash"), QString::fromStdString(flashDescription(*capture.flash)) });
	if (capture.whiteBalance)
		rows.push_back({ QObject::tr("White balance"), exifCodeText(*capture.whiteBalance, whiteBalanceName) });
	return rows;
}

std::vector<MetadataRow> captureRows(const CaptureMetadata& capture)
{
	std::vector<MetadataRow> rows;
	if (capture.captureTime)
		rows.push_back({ QObject::tr("Taken"), captureTimeText(*capture.captureTime) });
	const auto add = [&](QString key, const QString& value) {
		if (!value.isEmpty())
			rows.push_back({ std::move(key), value });
	};
	add(QObject::tr("Description"), capture.description);
	add(QObject::tr("Artist"), capture.artist);
	add(QObject::tr("Copyright"), capture.copyright);
	add(QObject::tr("Software"), capture.software);
	return rows;
}

std::vector<MetadataRow> locationRows(const CaptureMetadata& capture)
{
	if (!capture.gps)
		return {};

	std::vector<MetadataRow> rows{ { QObject::tr("Coordinates"), coordinatesText(*capture.gps) } };
	if (capture.gps->altitude)
		rows.push_back({ QObject::tr("Altitude"), QObject::tr("%1 m").arg(decimalText(*capture.gps->altitude, 1)) });
	return rows;
}

// The entries of directory, by tag
std::vector<MetadataRow> exifRows(const ExifTags& tags, ExifDirectory directory)
{
	std::vector<const ExifEntry*> entries;
	for (const ExifEntry& entry : tags.entries)
	{
		if (entry.directory == directory)
			entries.push_back(&entry);
	}
	std::ranges::stable_sort(entries, {}, &ExifEntry::tag);

	std::vector<MetadataRow> rows;
	for (const ExifEntry* entry : entries)
	{
		const std::string_view name = exifTagName(directory, entry->tag);
		const QString number = QStringLiteral("0x") + QStringLiteral("%1").arg(entry->tag, 4, 16, QChar('0')).toUpper();
		rows.push_back({
			.key = name.empty() ? QObject::tr("Tag %1").arg(number) : QString::fromLatin1(name.data(), static_cast<qsizetype>(name.size())),
			.value = exifValueText(exifEntryValue(*entry, tags.littleEndian)),
			.keyToolTip = QObject::tr("Tag %1 (%2)").arg(number).arg(entry->tag),
		});
	}
	return rows;
}

QString frameCodingProcessText(const JpegTraits& traits)
{
	if (traits.baseline)
		return QObject::tr("Baseline");
	if (traits.progressive)
		return QObject::tr("Progressive");
	if (traits.lossless)
		return QObject::tr("Lossless");
	return QObject::tr("Extended sequential");
}

QString codingProcessText(const JpegTraits& traits)
{
	const QString frameProcess = frameCodingProcessText(traits);
	return traits.hierarchical ? QObject::tr("Hierarchical (%1)").arg(frameProcess) : frameProcess;
}

QString entropyCodingText(const JpegTraits& traits)
{
	if (traits.arithmetic)
		return QObject::tr("Arithmetic");

	switch (traits.huffmanTables)
	{
	case JpegHuffmanTables::None:
		return QObject::tr("Huffman, standard tables (not stored)");
	case JpegHuffmanTables::Standard:
		return QObject::tr("Huffman, standard tables");
	case JpegHuffmanTables::Optimized:
		return QObject::tr("Huffman, optimized tables");
	case JpegHuffmanTables::Custom:
		return QObject::tr("Huffman, custom tables");
	case JpegHuffmanTables::NotProbed:
		break;
	}
	return QObject::tr("Huffman");
}

QString chromaSubsamplingText(const JpegTraits& traits)
{
	switch (traits.chromaSubsampling())
	{
	case JpegChromaSubsampling::Gray:
		return QObject::tr("None (grayscale)");
	case JpegChromaSubsampling::Chroma444:
		return QStringLiteral("4:4:4");
	case JpegChromaSubsampling::Chroma422:
		return QStringLiteral("4:2:2");
	case JpegChromaSubsampling::Chroma420:
		return QStringLiteral("4:2:0");
	case JpegChromaSubsampling::Chroma440:
		return QStringLiteral("4:4:0");
	case JpegChromaSubsampling::Chroma411:
		return QStringLiteral("4:1:1");
	case JpegChromaSubsampling::Chroma441:
		return QStringLiteral("4:4:1");
	case JpegChromaSubsampling::Other:
		break;
	}

	QStringList factors;
	for (const JpegComponent& component : traits.components)
		factors.push_back(QStringLiteral("%1x%2").arg(int{ component.horizontalSampling }).arg(int{ component.verticalSampling }));
	return QObject::tr("Other (%1)").arg(factors.join(QStringLiteral(", ")));
}

void addNonEmptyGroup(std::vector<MetadataGroup>& groups, QString title, std::vector<MetadataRow> rows)
{
	if (!rows.empty())
		groups.push_back({ std::move(title), std::move(rows) });
}

} // namespace

std::vector<MetadataGroup> captureGroups(const CaptureMetadata& capture)
{
	std::vector<MetadataGroup> groups;
	addNonEmptyGroup(groups, QObject::tr("Camera"), cameraRows(capture));
	addNonEmptyGroup(groups, QObject::tr("Exposure"), exposureRows(capture));
	addNonEmptyGroup(groups, QObject::tr("Capture"), captureRows(capture));
	addNonEmptyGroup(groups, QObject::tr("Location"), locationRows(capture));
	return groups;
}

std::vector<MetadataGroup> exifGroups(const ExifTags& tags)
{
	struct Directory
	{
		ExifDirectory directory;
		const char* name;
	};
	static constexpr std::array<Directory, 5> directories{ {
		{ ExifDirectory::Ifd0, "IFD0" },
		{ ExifDirectory::Exif, "Exif" },
		{ ExifDirectory::Gps, "GPS" },
		{ ExifDirectory::Interoperability, "Interoperability" },
		{ ExifDirectory::Ifd1, "IFD1" },
	} };

	std::vector<MetadataGroup> groups;
	for (const Directory& directory : directories)
		addNonEmptyGroup(groups, QString::fromLatin1(directory.name), exifRows(tags, directory.directory));
	return groups;
}

MetadataGroup jpegParametersGroup(const JpegTraits& traits)
{
	const int restartInterval = traits.restartInterval;
	return { QObject::tr("JPEG parameters"), {
		{ QObject::tr("Coding process"), codingProcessText(traits) },
		{ QObject::tr("Entropy coding"), entropyCodingText(traits) },
		{ QObject::tr("Chroma subsampling"), chromaSubsamplingText(traits) },
		{ QObject::tr("Restart markers"), restartInterval > 0 ? QObject::tr("Every %n MCUs", nullptr, restartInterval) : QObject::tr("None") },
	} };
}

QString bitDepthText(const BitDepth& depth)
{
	const int bits = depth.bits;
	if (depth.unit == BitDepth::Unit::PaletteIndex)
		return QObject::tr("%1-bit palette").arg(bits);
	if (depth.unit == BitDepth::Unit::RawYCbCr)
		return QObject::tr("%n bits (YCbCr)", nullptr, bits);

	const bool raw = depth.unit == BitDepth::Unit::RawSample;
	if (!depth.format)
		return raw ? QObject::tr("%n bits (sensor)", nullptr, bits) : QObject::tr("%n bits per channel", nullptr, bits);

	switch (*depth.format)
	{
	case SampleFormat::UnsignedInteger:
		return (raw ? QObject::tr("%1-bit integer (sensor)") : QObject::tr("%1-bit integer per channel")).arg(bits);
	case SampleFormat::SignedInteger:
		return (raw ? QObject::tr("%1-bit signed integer (sensor)") : QObject::tr("%1-bit signed integer per channel")).arg(bits);
	case SampleFormat::Float:
		break;
	}
	return (raw ? QObject::tr("%1-bit float (sensor)") : QObject::tr("%1-bit float per channel")).arg(bits);
}

QString channelsText(const Channels& channels)
{
	const QString model = [&] {
		switch (channels.model)
		{
		case Channels::Model::Gray:
			return QObject::tr("gray");
		case Channels::Model::Rgb:
			return QStringLiteral("RGB");
		case Channels::Model::Palette:
			return QObject::tr("palette");
		case Channels::Model::YCbCr:
			return QStringLiteral("YCbCr");
		case Channels::Model::Cmyk:
			return QStringLiteral("CMYK");
		case Channels::Model::Ycck:
			return QStringLiteral("YCCK");
		case Channels::Model::Lab:
			break;
		}
		return QStringLiteral("Lab");
	}();

	QString description = model;
	if (channels.alpha)
		description = QObject::tr("%1 + alpha").arg(model);
	else if (channels.transparency)
		description = QObject::tr("%1 + transparency").arg(model);
	return QStringLiteral("%1 (%2)").arg(channels.count).arg(description);
}

QString exifCodeText(uint16_t code, std::string_view (*name)(uint16_t) noexcept)
{
	const std::string_view text = name(code);
	return text.empty() ? QString::number(code) : QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

QString exposureTimeText(ExifRational seconds)
{
	// Below a second, as the fraction cameras display when one is near
	const double value = toDouble(seconds);
	if (value > 0 && value < 1)
	{
		const double reciprocal = 1 / value;
		if (const double rounded = std::round(reciprocal); std::abs(reciprocal - rounded) < 0.05 * rounded)
			return QObject::tr("1/%1 s").arg(rounded);
	}
	return QObject::tr("%1 s").arg(QString::number(value, 'g', 4));
}

QString fNumberText(double fNumber)
{
	return QStringLiteral("f/%1").arg(QString::number(fNumber, 'g', 3));
}

QString lensSpecificationText(const LensSpecification& lens)
{
	// A range collapses to one value when both ends read the same
	const auto range = [](const QString& first, const QString& second) { return first == second ? first : first + u'–' + second; };
	const auto fNumber = [](double value) { return QString::number(value, 'g', 3); };

	const QString minFocal = decimalText(lens.minFocalLength, 1), maxFocal = decimalText(lens.maxFocalLength, 1);
	const QString focalRange = QObject::tr("%1 mm").arg(range(minFocal, maxFocal));
	if (lens.fNumberAtMinFocal && lens.fNumberAtMaxFocal)
		return focalRange + QStringLiteral(" f/") + range(fNumber(*lens.fNumberAtMinFocal), fNumber(*lens.fNumberAtMaxFocal));
	if (!lens.fNumberAtMinFocal && !lens.fNumberAtMaxFocal)
		return focalRange;

	// A zoom's one known f-number names its end: alone it would read as constant
	const QString known = fNumberText(lens.fNumberAtMinFocal ? *lens.fNumberAtMinFocal : *lens.fNumberAtMaxFocal);
	if (minFocal == maxFocal)
		return focalRange + u' ' + known;
	return focalRange + u' ' + QObject::tr("%1 at %2 mm").arg(known, lens.fNumberAtMinFocal ? minFocal : maxFocal);
}

QString exposureBiasText(ExifRational ev)
{
	const double value = toDouble(ev);
	return QObject::tr("%1 EV").arg(value > 0 ? u'+' + decimalText(value, 2) : decimalText(value, 2));
}

QString exifValueText(const ExifValue& value)
{
	// The first values, and their count when there are more
	const auto listText = [](const auto& values, const auto& valueText) {
		QStringList texts;
		for (size_t i = 0; i < std::min(values.size(), MaxListedValues); ++i)
			texts.push_back(valueText(values[i]));
		const QString listed = texts.join(QStringLiteral(", "));
		return values.size() > MaxListedValues ? QObject::tr("%1 ... (%n values)", nullptr, static_cast<int>(values.size())).arg(listed) : listed;
	};

	return std::visit([&](const auto& alternative) -> QString {
		using T = std::decay_t<decltype(alternative)>;
		if constexpr (std::is_same_v<T, QString>)
			return alternative;
		else if constexpr (std::is_same_v<T, std::vector<int64_t>>)
			return listText(alternative, [](int64_t integer) { return QString::number(integer); });
		else if constexpr (std::is_same_v<T, std::vector<ExifRational>>)
			return listText(alternative, rationalText);
		else if constexpr (std::is_same_v<T, std::vector<double>>)
			return listText(alternative, [](double number) { return QString::number(number, 'g', 6); });
		else
		{
			static_assert(std::is_same_v<T, QByteArray>);
			return alternative.size() <= MaxHexBytes ? QString::fromLatin1(alternative.toHex(' ').toUpper())
			                                         : QObject::tr("%n bytes", nullptr, static_cast<int>(alternative.size()));
		}
	}, value);
}

} // namespace ImageMetadata
