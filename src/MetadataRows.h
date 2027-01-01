#pragma once

#include "CaptureMetadata.h"
#include "EmbeddedMetadata.h"
#include "Exif.h"
#include "ExifValues.h"
#include "Jpeg.h"

DISABLE_COMPILER_WARNINGS
#include <QString>
RESTORE_COMPILER_WARNINGS

#include <cstdint>
#include <string_view>
#include <vector>

// Metadata as display text, in titled groups of rows
namespace ImageMetadata {

struct MetadataRow
{
	QString key;
	QString value;
	QString keyToolTip; // empty when the key needs none
};

struct MetadataGroup
{
	QString title;
	std::vector<MetadataRow> rows;
};

// Camera, Exposure, Capture and Location, in that order; groups without rows are left out
[[nodiscard]] std::vector<MetadataGroup> captureGroups(const CaptureMetadata& capture);
// One group per directory holding entries, titled by its name, such as "IFD0"; the rows by tag
[[nodiscard]] std::vector<MetadataGroup> exifGroups(const ExifTags& tags);
// "JPEG parameters": the coding process, the entropy coding, the chroma subsampling and the restart markers
[[nodiscard]] MetadataGroup jpegParametersGroup(const JpegTraits& traits);

// Such as "8 bits per channel", "32-bit float per channel", "4-bit palette", "14 bits (sensor)" or "15 bits (YCbCr)"
[[nodiscard]] QString bitDepthText(const BitDepth& depth);
// Such as "3 (YCbCr)", "4 (RGB + alpha)" or "1 (palette + transparency)"
[[nodiscard]] QString channelsText(const Channels& channels);

// A camera's or a lens's make and model joined, or the model alone when it starts with the make, as many do
[[nodiscard]] QString makeAndModelText(const QString& make, const QString& model);

// The name name(code) gives, else the number
[[nodiscard]] QString exifCodeText(uint16_t code, std::string_view (*name)(uint16_t) noexcept);

// The value formats, public for the tests
[[nodiscard]] QString exposureTimeText(ExifRational seconds);
[[nodiscard]] QString fNumberText(double fNumber);
[[nodiscard]] QString lensSpecificationText(const LensSpecification& lens);
[[nodiscard]] QString exposureBiasText(ExifRational ev);
[[nodiscard]] QString exifValueText(const ExifValue& value);

} // namespace ImageMetadata
